/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/http.hpp"
#include "terminal/module.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

namespace modem_modules
{

// What the worker passes a transport for one request. A transport checks
// cancelled() and the deadline while it waits, and reports whether any request
// bytes may have left, so the outcome never claims "not sent" falsely.
class HttpCancelToken
{
public:
    [[nodiscard]] bool cancelled() const noexcept { return mCancelled.load(); }
    void cancel() noexcept { mCancelled.store(true); }
    void reset() noexcept { mCancelled.store(false); }

private:
    std::atomic<bool> mCancelled{};
};

// One native HTTP implementation. Only the worker calls it, never while the
// admission lock is held. perform() returns when the request has ended and
// every native callback for it has finished, so its context can be freed.
class HttpTransport
{
public:
    // Checks the URL with the native library's own parser: https://, or
    // http:// to a literal loopback address; no user information.
    [[nodiscard]] virtual modem_app::terminal::ModuleStatus check_url(const char* url) noexcept = 0;
    [[nodiscard]] virtual modem_app::terminal::HttpCompletion perform(const modem_app::terminal::HttpPostRequest& request, const HttpCancelToken& cancel) noexcept = 0;

protected:
    ~HttpTransport() = default;
};

// The ST11 network provider: one HttpClient, one request at a time including
// its unread completion. Start launches the worker and connects nowhere. Host
// calls only copy under a brief lock; the worker runs every request through the
// transport with the lock released.
class HttpClientModule : public modem_app::terminal::Module, public modem_app::terminal::HttpClient
{
public:
    explicit HttpClientModule(HttpTransport& transport) noexcept;
    HttpClientModule(const HttpClientModule&) = delete;
    HttpClientModule& operator=(const HttpClientModule&) = delete;
    virtual ~HttpClientModule() noexcept;

    [[nodiscard]] modem_app::terminal::RoleViews roles() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleDiagnostic diagnostic() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus start() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus request_stop() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus drain() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus Release() noexcept override;

    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::HttpTicket> submit(const modem_app::terminal::HttpPostRequest& request) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<std::optional<modem_app::terminal::HttpCompletion>> poll() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus cancel(modem_app::terminal::HttpTicket ticket) noexcept override;
    [[nodiscard]] modem_app::terminal::HttpClientSnapshot snapshot() const noexcept override;

protected:
    // Called on the worker just before a request goes to the transport, with
    // no lock held. Production does nothing; a test holds the worker here to
    // cancel a request deterministically before anything is sent.
    virtual void before_transport() noexcept {}

private:
    void run() noexcept;

    HttpTransport& mTransport;
    mutable std::mutex mMutex;
    std::condition_variable mWake;
    std::thread mWorker{};
    // Set by the worker as its last act: drain joins only after this.
    std::atomic<bool> mWorkerQuiesced{};

    // Guarded by mMutex.
    std::optional<modem_app::terminal::HttpPostRequest> mQueued{};
    std::optional<modem_app::terminal::HttpTicket> mOutstanding{};
    std::optional<modem_app::terminal::HttpCompletion> mCompletion{};
    HttpCancelToken mCancel{};
    std::uint64_t mNextTicket{1U};
    std::uint64_t mSubmitted{};
    std::uint64_t mCompleted{};
    std::array<char, modem_app::terminal::http_diagnostic_bytes> mDiagnostic{};
    bool mStarted{};
    bool mStopRequested{};
    bool mDrained{};
};

// Checks the bounds and characters the contract fixes, before the native
// parser sees the URL. Shared by every transport and the tests.
[[nodiscard]] modem_app::terminal::ModuleStatus check_request_bounds(const modem_app::terminal::HttpPostRequest& request) noexcept;

// True for a literal loopback host: 127.0.0.0/8 dotted, or [::1] / ::1.
[[nodiscard]] bool literal_loopback(const char* host) noexcept;

} // namespace modem_modules
