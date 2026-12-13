/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST11: the HttpClient provider's admission, tickets, cancel and lifecycle over
// an injected transport, so pre-send cancellation is deterministic.
#include "http_client_module.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>

namespace
{

using modem_app::terminal::HttpClientState;
using modem_app::terminal::HttpCompletion;
using modem_app::terminal::HttpOutcome;
using modem_app::terminal::HttpPostRequest;
using modem_app::terminal::HttpTicket;
using modem_app::terminal::ModuleStatus;
using modem_modules::check_request_bounds;
using modem_modules::HttpCancelToken;
using modem_modules::HttpClientModule;
using modem_modules::HttpTransport;
using modem_modules::literal_loopback;

constexpr auto settle_limit = std::chrono::seconds{5};

[[nodiscard]] bool eventually(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + settle_limit;
    while (!condition())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

[[nodiscard]] HttpPostRequest post(const char* url = "https://reports.example/log", std::string_view body = "a=1")
{
    HttpPostRequest request{};
    std::snprintf(request.url.data(), request.url.size(), "%s", url);
    std::snprintf(request.content_type.data(), request.content_type.size(), "%s", "application/x-www-form-urlencoded");
    std::memcpy(request.body.data(), body.data(), body.size());
    request.body_size = body.size();
    return request;
}

// Answers at once, or holds every request until released, as a slow server.
class ScriptedTransport final : public HttpTransport
{
public:
    [[nodiscard]] ModuleStatus check_url(const char* url) noexcept override
    {
        return std::string_view{url}.starts_with("https://") ? ModuleStatus::ok : ModuleStatus::invalid;
    }

    [[nodiscard]] HttpCompletion perform(const HttpPostRequest&, const HttpCancelToken& cancel) noexcept override
    {
        std::unique_lock lock{mutex};
        ++performed;
        changed.notify_all();
        // Like the native transports, check the token while waiting.
        while (!changed.wait_for(lock, std::chrono::milliseconds{5}, [&] { return !hold || cancel.cancelled(); }))
        {
        }
        HttpCompletion out{};
        if (cancel.cancelled())
        {
            out.outcome = HttpOutcome::unknown; // the request had been handed to the network
            return out;
        }
        out.outcome = HttpOutcome::http_response;
        out.http_status = 200U;
        return out;
    }

    void release()
    {
        {
            const std::lock_guard lock{mutex};
            hold = false;
        }
        changed.notify_all();
    }

    std::mutex mutex;
    std::condition_variable changed;
    int performed{};
    bool hold{};
};

// Holds the worker just before the transport, so a cancel lands first.
class GatedModule final : public HttpClientModule
{
public:
    using HttpClientModule::HttpClientModule;

    void close_gate() noexcept
    {
        const std::lock_guard lock{mMutex};
        mClosed = true;
    }
    void open_gate() noexcept
    {
        {
            const std::lock_guard lock{mMutex};
            mClosed = false;
        }
        mChanged.notify_all();
    }
    [[nodiscard]] bool wait_at_gate() noexcept
    {
        std::unique_lock lock{mMutex};
        return mChanged.wait_for(lock, settle_limit, [this] { return mWaiting; });
    }

protected:
    void before_transport() noexcept override
    {
        std::unique_lock lock{mMutex};
        mWaiting = true;
        mChanged.notify_all();
        mChanged.wait(lock, [this] { return !mClosed; });
        mWaiting = false;
    }

private:
    std::mutex mMutex;
    std::condition_variable mChanged;
    bool mClosed{};
    bool mWaiting{};
};

[[nodiscard]] HttpCompletion collect(HttpClientModule& module)
{
    std::optional<HttpCompletion> done{};
    REQUIRE(eventually(
        [&]
        {
            const auto polled = module.poll();
            REQUIRE(polled);
            done = *polled;
            return done.has_value();
        }));
    return *done;
}

void retire(HttpClientModule& module)
{
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.drain() != ModuleStatus::busy; }));
    REQUIRE(module.drain() == ModuleStatus::ok);
}

TEST_CASE("Literal loopback means the whole address", "[standalone-terminal][standalone-st11]")
{
    for (const char* host : {"127.0.0.1", "127.255.255.254", "127.0.0.0", "::1", "[::1]"})
    {
        CHECK(literal_loopback(host));
    }
    for (const char* host : {"localhost", "127.0.0.01", "127.0.0.1.example", "127.0.0", "127.0.0.1.", "127.0.0.256", "1127.0.0.1", "127.0.0.1x", "128.0.0.1", "::2", "", "127..0.1"})
    {
        CHECK_FALSE(literal_loopback(host));
    }
    CHECK_FALSE(literal_loopback(nullptr));
}

TEST_CASE("Requests outside the bounds are refused before admission", "[standalone-terminal][standalone-st11]")
{
    CHECK(check_request_bounds(post()) == ModuleStatus::ok);
    const auto refused = [](auto change)
    {
        auto request = post();
        change(request);
        return check_request_bounds(request) == ModuleStatus::invalid;
    };
    CHECK(refused([](HttpPostRequest& r) { r.url = {}; }));
    CHECK(refused([](HttpPostRequest& r) { r.url.fill('a'); }));                       // no terminator
    CHECK(refused([](HttpPostRequest& r) { std::snprintf(r.url.data(), r.url.size(), "%s", "https://a.example/x#top"); }));
    CHECK(refused([](HttpPostRequest& r) { std::snprintf(r.url.data(), r.url.size(), "%s", "https://a.example/\r\nX: 1"); }));
    CHECK(refused([](HttpPostRequest& r) { std::snprintf(r.content_type.data(), r.content_type.size(), "%s", "text/plain\r\nX-Injected: 1"); }));
    CHECK(refused([](HttpPostRequest& r) { r.content_type = {}; }));
    CHECK(refused([](HttpPostRequest& r) { r.body_size = r.body.size() + 1U; }));
    CHECK(refused([](HttpPostRequest& r) { r.connect_timeout_ms = 0U; }));
    CHECK(refused([](HttpPostRequest& r) { r.connect_timeout_ms = 20000U; r.total_timeout_ms = 10000U; }));
    CHECK(refused([](HttpPostRequest& r) { r.total_timeout_ms = 30001U; }));
    auto full = post();
    full.body_size = full.body.size();
    CHECK(check_request_bounds(full) == ModuleStatus::ok);
}

TEST_CASE("One request at a time, including its unread completion", "[standalone-terminal][standalone-st11]")
{
    ScriptedTransport transport;
    HttpClientModule module{transport};
    CHECK(module.submit(post()).error() == ModuleStatus::unavailable);
    REQUIRE(module.start() == ModuleStatus::ok);
    CHECK(module.snapshot().state == HttpClientState::idle);
    CHECK(transport.performed == 0); // Start connects nowhere

    const auto first = module.submit(post());
    REQUIRE(first);
    CHECK(first->value == 1U);
    CHECK(module.submit(post()).error() == ModuleStatus::busy);
    REQUIRE(eventually([&] { return module.snapshot().state == HttpClientState::completion_ready; }));
    // Finished but unread: still busy, and nothing more was sent.
    CHECK(module.submit(post()).error() == ModuleStatus::busy);
    CHECK(module.cancel(*first) == ModuleStatus::stale);
    const auto done = collect(module);
    CHECK(done.ticket == *first);
    CHECK(done.outcome == HttpOutcome::http_response);
    CHECK(done.http_status == std::uint16_t{200U});
    CHECK_FALSE(module.poll()->has_value()); // consumed once
    CHECK(module.snapshot().state == HttpClientState::idle);

    CHECK(module.submit(post("http://198.51.100.7/log")).error() == ModuleStatus::invalid);
    const auto second = module.submit(post());
    REQUIRE(second);
    CHECK(second->value == 2U);
    CHECK(module.cancel(*first) == ModuleStatus::stale); // an old ticket touches nothing
    CHECK(collect(module).outcome == HttpOutcome::http_response);
    CHECK(transport.performed == 2);
    CHECK(module.snapshot().submitted == 2U);
    CHECK(module.snapshot().completed == 2U);
    retire(module);
}

TEST_CASE("A cancel that lands before the transport sends nothing", "[standalone-terminal][standalone-st11]")
{
    ScriptedTransport transport;
    GatedModule module{transport};
    REQUIRE(module.start() == ModuleStatus::ok);
    module.close_gate();
    const auto ticket = module.submit(post());
    REQUIRE(ticket);
    REQUIRE(module.wait_at_gate());
    CHECK(module.cancel(*ticket) == ModuleStatus::ok);
    module.open_gate();
    const auto done = collect(module);
    CHECK(done.ticket == *ticket);
    CHECK(done.outcome == HttpOutcome::cancelled_before_send);
    CHECK_FALSE(done.http_status);
    CHECK(transport.performed == 0);
    retire(module);
}

TEST_CASE("Stop cancels a pending request and keeps its result for the host", "[standalone-terminal][standalone-st11]")
{
    ScriptedTransport transport;
    transport.hold = true;
    auto* module = new HttpClientModule{transport};
    REQUIRE(module->start() == ModuleStatus::ok);
    const auto ticket = module->submit(post());
    REQUIRE(ticket);
    REQUIRE(eventually([&] { return transport.performed == 1; }));
    REQUIRE(module->request_stop() == ModuleStatus::ok);
    CHECK(module->submit(post()).error() == ModuleStatus::unavailable);
    CHECK(module->Release() == ModuleStatus::busy);
    REQUIRE(eventually([&] { return module->drain() != ModuleStatus::busy; }));
    CHECK(module->drain() == ModuleStatus::ok);
    CHECK(module->snapshot().state == HttpClientState::stopped);
    // The request had reached the transport, so its fate is unknown, and it
    // is still there to read after Stop.
    const auto polled = module->poll();
    REQUIRE(polled);
    REQUIRE(polled->has_value());
    CHECK((*polled)->ticket == *ticket);
    CHECK((*polled)->outcome == HttpOutcome::unknown);
    CHECK(module->Release() == ModuleStatus::ok);
}

} // namespace
