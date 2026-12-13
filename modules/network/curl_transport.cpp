/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Linux and macOS HTTP transport: libcurl's multi interface, one easy
// handle per POST, driven by the provider's worker. Every libcurl callback
// runs on that worker inside curl_multi_perform, so nothing outlives perform().
#include "curl_transport.hpp"

#include <curl/curl.h>
#include <dlfcn.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <initializer_list>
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

// How long one curl_multi_poll may wait before cancel and the deadline are checked.
constexpr int poll_step_ms = 20;

template <std::size_t N> void set_text(std::array<char, N>& out, const char* text) noexcept
{
    out = {};
    static_cast<void>(std::snprintf(out.data(), out.size(), "%s", text));
}

[[nodiscard]] HttpCompletion ended(HttpOutcome outcome, const char* why) noexcept
{
    HttpCompletion out{};
    out.outcome = outcome;
    set_text(out.diagnostic, why);
    return out;
}

// An object inside this module, whose address names the module to dladdr.
constexpr char module_anchor = 0;

// libcurl's threaded resolver may keep a thread after its work, even past
// curl_global_cleanup, so this module must never be unmapped once libcurl has
// run. Before any libcurl call it takes one extra reference to itself with
// RTLD_NODELETE and never releases it: intentional process-lifetime
// initialization. Requests, workers and provider objects still close and
// release normally; only this code and libcurl's global state stay until exit.
[[nodiscard]] bool pin_module() noexcept
{
    Dl_info info{};
    if (dladdr(&module_anchor, &info) == 0 || info.dli_fname == nullptr)
    {
        return false;
    }
    return dlopen(info.dli_fname, RTLD_NOW | RTLD_NODELETE) != nullptr; // never dlclose'd
}

// Once per process: pin the module, then curl_global_init. curl_global_cleanup
// is deliberately not paired with it, because the module never unloads.
[[nodiscard]] bool library_ready() noexcept
{
    static std::once_flag once;
    static bool ready = false;
    std::call_once(once, [] { ready = pin_module() && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK; });
    return ready;
}

// HTTPS and a non-blocking resolver are required, not assumed.
[[nodiscard]] bool capable() noexcept
{
    const auto* version = curl_version_info(CURLVERSION_NOW);
    return version != nullptr && (version->features & CURL_VERSION_SSL) != 0 && (version->features & CURL_VERSION_ASYNCHDNS) != 0;
}

// libcurl's own URL parser decides scheme, host and user; this only reads them.
class ParsedUrl
{
public:
    ParsedUrl() noexcept : mHandle{curl_url()} {}
    ~ParsedUrl() noexcept
    {
        if (mHandle != nullptr)
        {
            curl_url_cleanup(mHandle);
        }
    }
    ParsedUrl(const ParsedUrl&) = delete;
    ParsedUrl& operator=(const ParsedUrl&) = delete;

    [[nodiscard]] ModuleStatus parse(const char* url, bool& secure) noexcept
    {
        if (mHandle == nullptr || curl_url_set(mHandle, CURLUPART_URL, url, 0U) != CURLUE_OK)
        {
            return ModuleStatus::invalid;
        }
        if (present(CURLUPART_USER) || present(CURLUPART_PASSWORD) || present(CURLUPART_FRAGMENT))
        {
            return ModuleStatus::invalid;
        }
        char* scheme = nullptr;
        char* host = nullptr;
        ModuleStatus status = ModuleStatus::invalid;
        if (curl_url_get(mHandle, CURLUPART_SCHEME, &scheme, 0U) == CURLUE_OK && curl_url_get(mHandle, CURLUPART_HOST, &host, 0U) == CURLUE_OK)
        {
            if (std::strcmp(scheme, "https") == 0)
            {
                secure = true;
                status = ModuleStatus::ok;
            }
            else if (std::strcmp(scheme, "http") == 0 && literal_loopback(host))
            {
                secure = false;
                status = ModuleStatus::ok;
            }
        }
        curl_free(scheme);
        curl_free(host);
        return status;
    }

private:
    [[nodiscard]] bool present(CURLUPart part) noexcept
    {
        char* value = nullptr;
        const bool found = curl_url_get(mHandle, part, &value, 0U) == CURLUE_OK && value != nullptr && value[0] != '\0';
        curl_free(value);
        return found;
    }

    CURLU* mHandle;
};

// Only these results prove no request reached a server: the name did not
// resolve, the connection was refused, or TLS failed before any request.
[[nodiscard]] bool refused_before_request(CURLcode result) noexcept
{
    switch (result)
    {
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_CONNECT:
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE:
        return true;
    default:
        return false;
    }
}

// The response body is not kept: only the status code is reported.
size_t discard_body(char*, size_t size, size_t count, void*) noexcept
{
    return size * count;
}

class Transfer
{
public:
    Transfer() noexcept : multi{curl_multi_init()}, easy{curl_easy_init()} {}
    ~Transfer() noexcept
    {
        if (multi != nullptr && easy != nullptr && added)
        {
            curl_multi_remove_handle(multi, easy);
        }
        if (easy != nullptr)
        {
            curl_easy_cleanup(easy);
        }
        if (multi != nullptr)
        {
            curl_multi_cleanup(multi);
        }
        curl_slist_free_all(headers);
    }
    Transfer(const Transfer&) = delete;
    Transfer& operator=(const Transfer&) = delete;

    CURLM* multi;
    CURL* easy;
    curl_slist* headers{};
    bool added{};
};

} // namespace

ModuleStatus CurlTransport::check_url(const char* url) noexcept
{
    if (!library_ready() || !capable())
    {
        return ModuleStatus::unavailable;
    }
    bool secure = false;
    ParsedUrl parsed;
    return parsed.parse(url, secure);
}

HttpCompletion CurlTransport::perform(const HttpPostRequest& request, const HttpCancelToken& cancel) noexcept
{
    if (!library_ready() || !capable())
    {
        return ended(HttpOutcome::not_sent, "libcurl without SSL or asynchronous DNS");
    }
    bool secure = false;
    {
        ParsedUrl parsed;
        if (parsed.parse(request.url.data(), secure) != ModuleStatus::ok)
        {
            return ended(HttpOutcome::not_sent, "URL refused");
        }
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{request.total_timeout_ms};

    Transfer transfer;
    if (transfer.multi == nullptr || transfer.easy == nullptr)
    {
        return ended(HttpOutcome::not_sent, "libcurl handles could not be created");
    }
    // Each append is checked before it replaces the list, so a failure can
    // neither drop the list built so far nor send without a content type.
    const std::string content_type = std::string{"Content-Type: "} + request.content_type.data();
    for (const char* header : {content_type.c_str(), "Expect:"}) // no "100-continue" round trip
    {
        curl_slist* extended = curl_slist_append(transfer.headers, header);
        if (extended == nullptr)
        {
            return ended(HttpOutcome::not_sent, "HTTP headers could not be built");
        }
        transfer.headers = extended;
    }

    CURL* easy = transfer.easy;
    // Exactly one attempt: no redirects, no .netrc or other ambient credentials.
    // TLS peer and host verification keep libcurl's defaults, which are on.
    bool configured = curl_easy_setopt(easy, CURLOPT_URL, request.url.data()) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_POST, 1L) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_POSTFIELDS, reinterpret_cast<const char*>(request.body.data())) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.body_size)) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_HTTPHEADER, transfer.headers) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_NETRC, static_cast<long>(CURL_NETRC_IGNORED)) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(request.connect_timeout_ms)) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, static_cast<long>(request.total_timeout_ms)) == CURLE_OK &&
                      curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, discard_body) == CURLE_OK;
#if LIBCURL_VERSION_NUM >= 0x075500
    configured = configured && curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https") == CURLE_OK;
#else
    configured = configured && curl_easy_setopt(easy, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS)) == CURLE_OK;
#endif
    if (!secure)
    {
        // A loopback test server is never reached through a proxy.
        configured = configured && curl_easy_setopt(easy, CURLOPT_NOPROXY, "*") == CURLE_OK;
    }
    if (!configured)
    {
        return ended(HttpOutcome::not_sent, "HTTP request could not be prepared");
    }
    // The last moment a cancel can still mean nothing was sent. From the next
    // call on, a request without a response may have reached the server.
    if (cancel.cancelled())
    {
        return ended(HttpOutcome::cancelled_before_send, "Cancelled before sending");
    }
    if (curl_multi_add_handle(transfer.multi, easy) != CURLM_OK)
    {
        return ended(HttpOutcome::not_sent, "HTTP request could not be prepared");
    }
    transfer.added = true;

    for (;;)
    {
        int running = 0;
        if (curl_multi_perform(transfer.multi, &running) != CURLM_OK)
        {
            return ended(HttpOutcome::unknown, "libcurl transfer failed");
        }
        // A final status line is a response even while its body still flows;
        // the body is not kept, so there is nothing more to wait for. An
        // interim 1xx is not final.
        long code = 0L;
        static_cast<void>(curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &code));
        if (code >= 200L && code <= 999L)
        {
            HttpCompletion out{};
            out.outcome = HttpOutcome::http_response;
            out.http_status = static_cast<std::uint16_t>(code);
            return out;
        }
        if (running == 0)
        {
            int left = 0;
            const CURLMsg* message = curl_multi_info_read(transfer.multi, &left);
            const CURLcode result = message != nullptr && message->msg == CURLMSG_DONE ? message->data.result : CURLE_RECV_ERROR;
            std::array<char, 96U> why{};
            static_cast<void>(std::snprintf(why.data(), why.size(), "HTTP request failed (libcurl %d)", static_cast<int>(result)));
            return ended(refused_before_request(result) ? HttpOutcome::not_sent : HttpOutcome::unknown, why.data());
        }
        if (cancel.cancelled())
        {
            return ended(HttpOutcome::unknown, "Cancelled after sending may have begun");
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return ended(HttpOutcome::unknown, "Timed out after sending may have begun");
        }
        if (curl_multi_poll(transfer.multi, nullptr, 0U, poll_step_ms, nullptr) != CURLM_OK)
        {
            return ended(HttpOutcome::unknown, "libcurl wait failed");
        }
    }
}

} // namespace modem_modules
