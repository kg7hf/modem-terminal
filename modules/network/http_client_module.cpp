/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "http_client_module.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace modem_modules
{
namespace
{

namespace terminal = modem_app::terminal;
using terminal::HttpClientState;
using terminal::HttpCompletion;
using terminal::HttpOutcome;
using terminal::HttpPostRequest;
using terminal::HttpTicket;
using terminal::ModuleResult;
using terminal::ModuleStatus;

[[nodiscard]] std::size_t terminated_length(const char* text, std::size_t capacity) noexcept
{
    const auto* end = std::find(text, text + capacity, '\0');
    return end == text + capacity ? capacity : static_cast<std::size_t>(end - text);
}

// Printable ASCII only: no control character can end a header line.
[[nodiscard]] bool printable(std::string_view text) noexcept
{
    return std::ranges::all_of(text, [](char value) noexcept { return value >= 0x20 && value <= 0x7E; });
}

template <std::size_t N> void copy_text(std::array<char, N>& out, const char* text) noexcept
{
    out = {};
    static_cast<void>(std::snprintf(out.data(), out.size(), "%s", text == nullptr ? "" : text));
}

// One dotted-decimal octet: 1 to 3 digits, 0 to 255, no sign, space or
// leading zero (some parsers read "010" as octal).
[[nodiscard]] bool octet(std::string_view text, unsigned& value) noexcept
{
    if (text.empty() || text.size() > 3U || (text.size() > 1U && text[0] == '0') ||
        !std::ranges::all_of(text, [](char c) noexcept { return c >= '0' && c <= '9'; }))
    {
        return false;
    }
    value = 0U;
    for (const char c : text)
    {
        value = value * 10U + static_cast<unsigned>(c - '0');
    }
    return value <= 255U;
}

} // namespace

bool literal_loopback(const char* host) noexcept
{
    if (host == nullptr)
    {
        return false;
    }
    const std::string_view text{host};
    if (text == "::1" || text == "[::1]")
    {
        return true;
    }
    // A whole IPv4 address of exactly four octets whose first is 127.
    std::array<unsigned, 4U> parts{};
    std::size_t start = 0U;
    for (std::size_t index = 0U; index < parts.size(); ++index)
    {
        const auto dot = text.find('.', start);
        const bool last = index + 1U == parts.size();
        if (last != (dot == std::string_view::npos))
        {
            return false;
        }
        const auto piece = text.substr(start, last ? std::string_view::npos : dot - start);
        if (!octet(piece, parts[index]))
        {
            return false;
        }
        start = dot + 1U;
    }
    return parts[0] == 127U;
}

ModuleStatus check_request_bounds(const HttpPostRequest& request) noexcept
{
    const auto url_length = terminated_length(request.url.data(), request.url.size());
    const auto type_length = terminated_length(request.content_type.data(), request.content_type.size());
    if (url_length == 0U || url_length == request.url.size() || type_length == 0U || type_length == request.content_type.size() ||
        request.body_size > request.body.size())
    {
        return ModuleStatus::invalid;
    }
    const std::string_view url{request.url.data(), url_length};
    if (!printable(url) || !printable({request.content_type.data(), type_length}) || url.find('#') != std::string_view::npos)
    {
        return ModuleStatus::invalid;
    }
    if (request.connect_timeout_ms == 0U || request.total_timeout_ms == 0U || request.connect_timeout_ms > request.total_timeout_ms ||
        request.total_timeout_ms > terminal::http_maximum_total_timeout_ms)
    {
        return ModuleStatus::invalid;
    }
    return ModuleStatus::ok;
}

HttpClientModule::HttpClientModule(HttpTransport& transport) noexcept : mTransport{transport} {}

HttpClientModule::~HttpClientModule() noexcept
{
    // Release deletes only a drained instance whose worker was joined. Any
    // other path still cancels and stops the worker before the members go.
    if (mWorker.joinable())
    {
        {
            const std::lock_guard lock{mMutex};
            mStopRequested = true;
            mCancel.cancel();
        }
        mWake.notify_all();
        mWorker.join();
    }
}

terminal::RoleViews HttpClientModule::roles() noexcept
{
    terminal::RoleViews views{};
    views.http_client = this;
    return views;
}

terminal::ModuleDiagnostic HttpClientModule::diagnostic() const noexcept
{
    const std::lock_guard lock{mMutex};
    // The module diagnostic holds fewer characters than the request's: copy
    // what fits and cut the rest deliberately. The zeroed tail terminates it.
    terminal::ModuleDiagnostic out{};
    const auto length = std::min(terminated_length(mDiagnostic.data(), mDiagnostic.size()), out.text.size() - 1U);
    std::copy_n(mDiagnostic.data(), length, out.text.data());
    return out;
}

ModuleStatus HttpClientModule::start() noexcept
{
    const std::lock_guard lock{mMutex};
    if (mStarted || mStopRequested || mDrained)
    {
        return ModuleStatus::invalid;
    }
    // Start only launches the worker: nothing connects until a submit.
    mStarted = true;
    mWorker = std::thread{[this] { run(); }};
    return ModuleStatus::ok;
}

ModuleStatus HttpClientModule::request_stop() noexcept
{
    {
        const std::lock_guard lock{mMutex};
        mStopRequested = true;
        // A request in progress is cancelled; its completion still arrives
        // and stays for the host to poll.
        mCancel.cancel();
        if (!mStarted)
        {
            mWorkerQuiesced.store(true);
        }
    }
    mWake.notify_all();
    return ModuleStatus::ok;
}

ModuleStatus HttpClientModule::drain() noexcept
{
    {
        const std::lock_guard lock{mMutex};
        if (!mStopRequested)
        {
            return ModuleStatus::invalid;
        }
        if (mDrained)
        {
            return ModuleStatus::ok;
        }
    }
    // The transport returns only after its native callbacks have finished, so
    // a quiescent worker means no code of this library can still run.
    if (!mWorkerQuiesced.load())
    {
        return ModuleStatus::busy;
    }
    if (mWorker.joinable())
    {
        mWorker.join();
    }
    const std::lock_guard lock{mMutex};
    mDrained = true;
    return ModuleStatus::ok;
}

ModuleStatus HttpClientModule::Release() noexcept
{
    {
        const std::lock_guard lock{mMutex};
        if (!mDrained)
        {
            return ModuleStatus::busy;
        }
    }
    delete this;
    return ModuleStatus::ok;
}

ModuleResult<HttpTicket> HttpClientModule::submit(const HttpPostRequest& request) noexcept
{
    if (const auto bounded = check_request_bounds(request); bounded != ModuleStatus::ok)
    {
        return std::unexpected{bounded};
    }
    {
        const std::lock_guard lock{mMutex};
        if (!mStarted || mStopRequested)
        {
            return std::unexpected{ModuleStatus::unavailable};
        }
        // One request at a time, and its result must be read first.
        if (mOutstanding)
        {
            return std::unexpected{ModuleStatus::busy};
        }
    }
    // The native parser is pure: it reads only the copied text.
    if (const auto checked = mTransport.check_url(request.url.data()); checked != ModuleStatus::ok)
    {
        return std::unexpected{checked};
    }
    HttpTicket ticket{};
    {
        const std::lock_guard lock{mMutex};
        if (!mStarted || mStopRequested)
        {
            return std::unexpected{ModuleStatus::unavailable};
        }
        if (mOutstanding)
        {
            return std::unexpected{ModuleStatus::busy};
        }
        ticket = HttpTicket{mNextTicket++};
        mOutstanding = ticket;
        mQueued = request;
        mCancel.reset();
        ++mSubmitted;
    }
    mWake.notify_all();
    return ticket;
}

ModuleResult<std::optional<HttpCompletion>> HttpClientModule::poll() noexcept
{
    const std::lock_guard lock{mMutex};
    std::optional<HttpCompletion> out = mCompletion;
    if (out)
    {
        // The completion is the last part of the outstanding request.
        mCompletion.reset();
        mOutstanding.reset();
    }
    return out;
}

ModuleStatus HttpClientModule::cancel(HttpTicket ticket) noexcept
{
    const std::lock_guard lock{mMutex};
    if (!mOutstanding || *mOutstanding != ticket || mCompletion)
    {
        return ModuleStatus::stale; // Finished or never this one: nothing to stop.
    }
    mCancel.cancel();
    return ModuleStatus::ok;
}

terminal::HttpClientSnapshot HttpClientModule::snapshot() const noexcept
{
    const std::lock_guard lock{mMutex};
    terminal::HttpClientSnapshot out{};
    out.outstanding = mOutstanding;
    out.diagnostic = mDiagnostic;
    out.submitted = mSubmitted;
    out.completed = mCompleted;
    out.admitting = mStarted && !mStopRequested;
    if (mWorkerQuiesced.load())
    {
        out.state = HttpClientState::stopped;
    }
    else if (mStopRequested)
    {
        out.state = HttpClientState::stopping;
    }
    else if (mCompletion)
    {
        out.state = HttpClientState::completion_ready;
    }
    else if (mOutstanding)
    {
        out.state = HttpClientState::pending;
    }
    return out;
}

void HttpClientModule::run() noexcept
{
    std::unique_lock lock{mMutex};
    for (;;)
    {
        mWake.wait(lock, [this] { return mStopRequested || mQueued.has_value(); });
        if (mQueued)
        {
            const auto request = *mQueued;
            const auto ticket = *mOutstanding;
            mQueued.reset();
            lock.unlock();
            before_transport();
            HttpCompletion completion{};
            if (mCancel.cancelled())
            {
                // Cancel or Stop won before anything was handed to the network.
                completion.outcome = HttpOutcome::cancelled_before_send;
                copy_text(completion.diagnostic, "Cancelled before sending");
            }
            else
            {
                completion = mTransport.perform(request, mCancel);
            }
            completion.ticket = ticket;
            lock.lock();
            mDiagnostic = completion.outcome == HttpOutcome::http_response ? std::array<char, terminal::http_diagnostic_bytes>{} : completion.diagnostic;
            mCompletion = completion;
            ++mCompleted;
            continue;
        }
        if (mStopRequested)
        {
            mWorkerQuiesced.store(true);
            return;
        }
    }
}

} // namespace modem_modules
