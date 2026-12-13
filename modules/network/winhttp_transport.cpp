/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Windows HTTP transport: WinHTTP in asynchronous mode, driven by the
// provider's worker. The callback context is owned by the worker's stack frame
// and only records what WinHTTP reports; the worker makes every WinHTTP call,
// closes the handles itself and waits for the session's unload event, which
// WinHTTP signals after the last callback has returned, before the context or
// the body go out of scope, so no callback can touch freed memory.
#include "winhttp_transport.hpp"

#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>

namespace modem_modules
{
namespace
{

namespace terminal = modem_app::terminal;
using terminal::HttpCompletion;
using terminal::HttpOutcome;
using terminal::HttpPostRequest;
using terminal::ModuleStatus;

// How often the worker checks cancel and its deadline while it waits.
constexpr auto wait_step = std::chrono::milliseconds{20};

struct CallbackContext
{
    std::mutex mutex;
    std::condition_variable changed;
    bool send_complete{};
    bool headers_available{};
    bool error{};
    DWORD error_code{};
};

void CALLBACK status_callback(HINTERNET, DWORD_PTR context, DWORD status, LPVOID information, DWORD) noexcept
{
    // The documented callback signature carries the context as an integer.
    auto* owner = reinterpret_cast<CallbackContext*>(context);
    if (owner == nullptr)
    {
        return;
    }
    // Everything, including the notify, happens under the context's lock, so
    // the worker never reads a half-written result.
    const std::lock_guard lock{owner->mutex};
    {
        switch (status)
        {
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
            owner->send_complete = true;
            break;
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
            owner->headers_available = true;
            break;
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            owner->error = true;
            if (information != nullptr)
            {
                owner->error_code = static_cast<const WINHTTP_ASYNC_RESULT*>(information)->dwError;
            }
            break;
        default:
            break;
        }
    }
    owner->changed.notify_all();
}

// Only these errors prove no request reached a server: the name did not
// resolve, the connection was refused, or TLS failed before any request.
[[nodiscard]] bool refused_before_request(DWORD error) noexcept
{
    switch (error)
    {
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
    case ERROR_WINHTTP_CANNOT_CONNECT:
    case ERROR_WINHTTP_SECURE_FAILURE:
    case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
    case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
    case ERROR_WINHTTP_SECURE_INVALID_CA:
    case ERROR_WINHTTP_SECURE_CERT_REV_FAILED:
    case ERROR_WINHTTP_SECURE_INVALID_CERT:
    case ERROR_WINHTTP_SECURE_CERT_REVOKED:
        return true;
    default:
        return false;
    }
}

template <std::size_t N> void set_text(std::array<char, N>& out, const char* text) noexcept
{
    out = {};
    static_cast<void>(std::snprintf(out.data(), out.size(), "%s", text));
}

[[nodiscard]] std::wstring widen(const char* text) noexcept
{
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, nullptr, 0);
    if (needed <= 0)
    {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, out.data(), needed) <= 0)
    {
        return {};
    }
    out.resize(static_cast<std::size_t>(needed - 1));
    return out;
}

struct CrackedUrl
{
    bool secure{};
    std::wstring host;
    INTERNET_PORT port{};
    std::wstring path;
};

// WinHTTP's own parser decides scheme, host, port and path; the checks here
// only read what it returned.
[[nodiscard]] ModuleStatus crack(const char* url, CrackedUrl& out) noexcept
{
    const auto wide = widen(url);
    if (wide.empty())
    {
        return ModuleStatus::invalid;
    }
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUserNameLength = static_cast<DWORD>(-1);
    parts.dwPasswordLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (WinHttpCrackUrl(wide.c_str(), 0U, 0U, &parts) == FALSE || parts.dwHostNameLength == 0U || parts.dwUserNameLength != 0U ||
        parts.dwPasswordLength != 0U)
    {
        return ModuleStatus::invalid;
    }
    out.host.assign(parts.lpszHostName, parts.dwHostNameLength);
    out.port = parts.nPort;
    out.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    out.path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (out.path.empty())
    {
        out.path = L"/";
    }
    if (parts.nScheme == INTERNET_SCHEME_HTTPS)
    {
        out.secure = true;
        return ModuleStatus::ok;
    }
    if (parts.nScheme != INTERNET_SCHEME_HTTP)
    {
        return ModuleStatus::invalid;
    }
    // Plain HTTP only to a literal loopback address, for local proof.
    std::string host;
    for (const wchar_t c : out.host)
    {
        if (c > 0x7F)
        {
            return ModuleStatus::invalid;
        }
        host.push_back(static_cast<char>(c));
    }
    return literal_loopback(host.c_str()) ? ModuleStatus::ok : ModuleStatus::invalid;
}

// The three handles close innermost first. The callback context and the body
// outlive this object, and it returns only when no callback can still run:
// the session's unload event, which WinHTTP signals after the session's last
// callback has completed, is the fence. A request is never set up without it,
// so there is no unfenced callback to retire.
class Handles
{
public:
    Handles() noexcept : unload{CreateEventW(nullptr, TRUE, FALSE, nullptr)} {}
    Handles(const Handles&) = delete;
    Handles& operator=(const Handles&) = delete;
    ~Handles() noexcept
    {
        if (request != nullptr)
        {
            static_cast<void>(WinHttpCloseHandle(request));
        }
        if (connection != nullptr)
        {
            static_cast<void>(WinHttpCloseHandle(connection));
        }
        if (session != nullptr)
        {
            static_cast<void>(WinHttpCloseHandle(session));
            if (unload_armed)
            {
                static_cast<void>(WaitForSingleObject(unload, INFINITE));
            }
        }
        if (unload != nullptr)
        {
            static_cast<void>(CloseHandle(unload));
        }
    }

    // Asks WinHTTP to signal the unload event once the session's callbacks
    // are all finished. Call once, right after the session opens; without
    // it no request may be set up.
    [[nodiscard]] bool arm_unload_fence() noexcept
    {
        unload_armed = unload != nullptr &&
                       WinHttpSetOption(session, WINHTTP_OPTION_UNLOAD_NOTIFY_EVENT, &unload, sizeof(unload)) != FALSE;
        return unload_armed;
    }

    HINTERNET session{};
    HINTERNET connection{};
    HINTERNET request{};

private:
    HANDLE unload{};
    bool unload_armed{};
};

[[nodiscard]] HttpCompletion ended(HttpOutcome outcome, const char* why) noexcept
{
    HttpCompletion out{};
    out.outcome = outcome;
    set_text(out.diagnostic, why);
    return out;
}

} // namespace

ModuleStatus WinHttpTransport::check_url(const char* url) noexcept
{
    CrackedUrl parts;
    return crack(url, parts);
}

HttpCompletion WinHttpTransport::perform(const HttpPostRequest& request, const HttpCancelToken& cancel) noexcept
{
    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started + std::chrono::milliseconds{request.total_timeout_ms};

    CrackedUrl parts;
    if (crack(request.url.data(), parts) != ModuleStatus::ok)
    {
        return ended(HttpOutcome::not_sent, "URL refused");
    }
    const auto content_type = widen(request.content_type.data());
    const std::wstring headers = L"Content-Type: " + content_type + L"\r\n";

    // WinHTTP may read the body until the request handle has finished closing,
    // so this copy is declared before, and outlives, the handles.
    auto body = request.body;
    CallbackContext context;
    Handles handles;
    // A loopback test server is never reached through a proxy.
    const DWORD access = parts.secure ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY;
    handles.session = WinHttpOpen(L"modem-terminal", access, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (handles.session == nullptr)
    {
        return ended(HttpOutcome::not_sent, "HTTP session could not be opened");
    }
    if (!handles.arm_unload_fence())
    {
        // Nothing has connected or registered a callback yet.
        return ended(HttpOutcome::not_sent, "HTTP callback fence could not be set");
    }
    const int connect_ms = static_cast<int>(request.connect_timeout_ms);
    const int total_ms = static_cast<int>(request.total_timeout_ms);
    static_cast<void>(WinHttpSetTimeouts(handles.session, connect_ms, connect_ms, total_ms, total_ms));
    handles.connection = WinHttpConnect(handles.session, parts.host.c_str(), parts.port, 0U);
    if (handles.connection == nullptr)
    {
        return ended(HttpOutcome::not_sent, "HTTP connection could not be prepared");
    }
    handles.request = WinHttpOpenRequest(handles.connection, L"POST", parts.path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         parts.secure ? WINHTTP_FLAG_SECURE : 0U);
    if (handles.request == nullptr)
    {
        return ended(HttpOutcome::not_sent, "HTTP request could not be prepared");
    }

    // Exactly one attempt: no redirect, no automatic authentication or ambient
    // credentials, no cookies, a fresh connection. TLS verification stays on.
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_KEEP_ALIVE;
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    auto* owner = &context;
    if (WinHttpSetOption(handles.request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) == FALSE ||
        WinHttpSetOption(handles.request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)) == FALSE ||
        WinHttpSetOption(handles.request, WINHTTP_OPTION_AUTOLOGON_POLICY, &logon, sizeof(logon)) == FALSE ||
        WinHttpSetOption(handles.request, WINHTTP_OPTION_CONTEXT_VALUE, &owner, sizeof(owner)) == FALSE)
    {
        return ended(HttpOutcome::not_sent, "HTTP request options could not be set");
    }
    if (WinHttpSetStatusCallback(handles.request, status_callback, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0U) == WINHTTP_INVALID_STATUS_CALLBACK)
    {
        return ended(HttpOutcome::not_sent, "HTTP callback could not be set");
    }

    // The last moment a cancel can still mean nothing was sent.
    if (cancel.cancelled())
    {
        return ended(HttpOutcome::cancelled_before_send, "Cancelled before sending");
    }
    // From the send call on, a request without a response may have reached
    // the server: cancel and timeouts are unknown, never "not sent".
    const auto body_size = static_cast<DWORD>(request.body_size);
    if (WinHttpSendRequest(handles.request, headers.c_str(), static_cast<DWORD>(-1), body.data(), body_size, body_size,
                           reinterpret_cast<DWORD_PTR>(&context)) == FALSE)
    {
        // A send that fails at once may still have begun: only a proven
        // pre-request refusal counts as not sent.
        const DWORD error = GetLastError();
        std::array<char, 96U> why{};
        static_cast<void>(std::snprintf(why.data(), why.size(), "HTTP request could not be started (WinHTTP %lu)", static_cast<unsigned long>(error)));
        return ended(refused_before_request(error) ? HttpOutcome::not_sent : HttpOutcome::unknown, why.data());
    }

    bool receiving = false;
    std::unique_lock lock{context.mutex};
    for (;;)
    {
        context.changed.wait_for(lock, wait_step, [&] { return context.error || context.headers_available || (context.send_complete && !receiving); });
        if (context.error)
        {
            std::array<char, 96U> why{};
            static_cast<void>(std::snprintf(why.data(), why.size(), "HTTP request failed (WinHTTP %lu)", static_cast<unsigned long>(context.error_code)));
            return ended(refused_before_request(context.error_code) ? HttpOutcome::not_sent : HttpOutcome::unknown, why.data());
        }
        if (context.headers_available)
        {
            lock.unlock();
            DWORD code = 0U;
            DWORD size = sizeof(code);
            const BOOL queried = WinHttpQueryHeaders(handles.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size,
                                                     WINHTTP_NO_HEADER_INDEX);
            if (queried == FALSE || code > 999U)
            {
                return ended(HttpOutcome::unknown, "HTTP response had no readable status");
            }
            HttpCompletion out{};
            out.outcome = HttpOutcome::http_response;
            out.http_status = static_cast<std::uint16_t>(code);
            return out;
        }
        if (context.send_complete && !receiving)
        {
            receiving = true;
            lock.unlock();
            const BOOL asked = WinHttpReceiveResponse(handles.request, nullptr);
            lock.lock();
            if (asked == FALSE)
            {
                return ended(HttpOutcome::unknown, "HTTP response could not be awaited");
            }
            continue;
        }
        if (cancel.cancelled())
        {
            return ended(HttpOutcome::unknown, "Cancelled after sending may have begun");
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return ended(HttpOutcome::unknown, "Timed out after sending may have begun");
        }
    }
}

} // namespace modem_modules
