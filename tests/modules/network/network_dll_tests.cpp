/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST11: the actual network library, loaded through its factory, against a
// local loopback HTTP server that lives only in this test. Nothing here reaches
// any public address.
#include "module_registry.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
using Socket = SOCKET;
constexpr Socket no_socket = INVALID_SOCKET;
void close_socket(Socket s) noexcept { static_cast<void>(closesocket(s)); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
constexpr Socket no_socket = -1;
void close_socket(Socket s) noexcept { static_cast<void>(::close(s)); }
#endif

namespace
{

using modem_app::terminal::HttpClientFinal;
using modem_app::terminal::HttpClientState;
using modem_app::terminal::HttpCompletion;
using modem_app::terminal::HttpOutcome;
using modem_app::terminal::HttpPostRequest;
using modem_app::terminal::ModuleId;
using modem_app::terminal::ModuleRegistry;
using modem_app::terminal::ModuleResult;
using modem_app::terminal::ModuleRole;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::Resources;
using modem_app::terminal::SessionStamp;

constexpr auto settle_limit = std::chrono::seconds{10};

[[nodiscard]] bool eventually(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + settle_limit;
    while (!condition())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return true;
}

// One-connection-at-a-time HTTP/1.1 listener on 127.0.0.1. It records the
// request it received and answers with a chosen status, or holds the
// connection open without answering until released.
class LoopbackServer
{
public:
    LoopbackServer()
    {
#if defined(_WIN32)
        WSADATA data{};
        REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
#endif
        mListener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        REQUIRE(mListener != no_socket);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        REQUIRE(::bind(mListener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
        REQUIRE(::listen(mListener, 4) == 0);
        socklen_t size = sizeof(address);
        REQUIRE(::getsockname(mListener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
        mPort = ntohs(address.sin_port);
        mThread = std::thread{[this] { serve(); }};
    }

    ~LoopbackServer()
    {
        {
            const std::lock_guard lock{mMutex};
            mStopping = true;
            mHold = false;
        }
        mChanged.notify_all();
        // The serving thread never blocks in accept(): it waits for the
        // listener in bounded slices and sees the stop between them. Closing a
        // listener from another thread does not wake accept() on Linux.
        mThread.join();
        close_socket(mListener);
#if defined(_WIN32)
        WSACleanup();
#endif
    }
    LoopbackServer(const LoopbackServer&) = delete;
    LoopbackServer& operator=(const LoopbackServer&) = delete;

    [[nodiscard]] std::string url(const char* path = "/log") const { return "http://127.0.0.1:" + std::to_string(mPort) + path; }

    void answer(int status)
    {
        const std::lock_guard lock{mMutex};
        mStatus = status;
    }
    void hold()
    {
        const std::lock_guard lock{mMutex};
        mHold = true;
    }
    // Lets the oldest held request be answered; the server keeps holding later ones.
    void release()
    {
        {
            const std::lock_guard lock{mMutex};
            ++mReleased;
        }
        mChanged.notify_all();
    }
    [[nodiscard]] std::string received()
    {
        const std::lock_guard lock{mMutex};
        return mReceived;
    }
    [[nodiscard]] int requests()
    {
        const std::lock_guard lock{mMutex};
        return mRequests;
    }

private:
    void serve()
    {
        for (;;)
        {
            if (!incoming())
            {
                return;
            }
            const Socket client = ::accept(mListener, nullptr, nullptr);
            if (client == no_socket)
            {
                return;
            }
            std::string request;
            std::array<char, 4096U> chunk{};
            // Read the head, then exactly Content-Length body bytes.
            std::size_t wanted = std::string::npos;
            for (;;)
            {
                const auto got = ::recv(client, chunk.data(), static_cast<int>(chunk.size()), 0);
                if (got <= 0)
                {
                    break;
                }
                request.append(chunk.data(), static_cast<std::size_t>(got));
                const auto head = request.find("\r\n\r\n");
                if (head != std::string::npos && wanted == std::string::npos)
                {
                    const auto length_at = request.find("Content-Length: ");
                    const auto length = length_at == std::string::npos ? 0U : std::stoul(request.substr(length_at + 16U));
                    wanted = head + 4U + length;
                }
                if (wanted != std::string::npos && request.size() >= wanted)
                {
                    break;
                }
            }
            std::unique_lock lock{mMutex};
            mReceived = request;
            const int index = ++mRequests;
            mChanged.wait(lock, [&] { return !mHold || mReleased >= index || mStopping; });
            const int status = mStatus;
            const bool stopping = mStopping;
            lock.unlock();
            if (!stopping)
            {
                const std::string reply = "HTTP/1.1 " + std::to_string(status) + " Test\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
                static_cast<void>(::send(client, reply.data(), static_cast<int>(reply.size()), 0));
            }
            close_socket(client);
        }
    }

    // Waits until a connection is ready to accept, false once stopping. Each
    // wait is bounded so the stop is seen within one slice.
    [[nodiscard]] bool incoming()
    {
        for (;;)
        {
            {
                const std::lock_guard lock{mMutex};
                if (mStopping)
                {
                    return false;
                }
            }
            fd_set ready;
            FD_ZERO(&ready);
            FD_SET(mListener, &ready);
            timeval slice{0, 50000};
#if defined(_WIN32)
            const int found = ::select(0, &ready, nullptr, nullptr, &slice);
#else
            const int found = ::select(mListener + 1, &ready, nullptr, nullptr, &slice);
#endif
            if (found < 0)
            {
                return false;
            }
            if (found > 0)
            {
                return true;
            }
        }
    }

    Socket mListener{no_socket};
    unsigned short mPort{};
    std::thread mThread{};
    std::mutex mMutex;
    std::condition_variable mChanged;
    std::string mReceived;
    int mRequests{};
    int mReleased{};
    int mStatus{200};
    bool mHold{};
    bool mStopping{};
};

[[nodiscard]] HttpPostRequest post(const std::string& url, std::string_view body = "nick=TEST&shout=hello+there&send=")
{
    HttpPostRequest request{};
    std::snprintf(request.url.data(), request.url.size(), "%s", url.c_str());
    std::snprintf(request.content_type.data(), request.content_type.size(), "%s", "application/x-www-form-urlencoded");
    std::memcpy(request.body.data(), body.data(), body.size());
    request.body_size = body.size();
    request.connect_timeout_ms = 2000U;
    request.total_timeout_ms = 4000U;
    return request;
}

// The network library as the host loads it: through the registry, created for
// the HTTP client role, and reached only through the registry's calls.
struct Loaded
{
    explicit Loaded(ModuleRegistry& owner) : registry{owner}
    {
        const auto loaded = registry.load(TERMINAL_NETWORK_MODULE);
        REQUIRE(loaded);
        module = *loaded;
        REQUIRE(registry.create(module, session, ModuleRole::http_client) == ModuleStatus::ok);
        REQUIRE(registry.start(module) == ModuleStatus::ok);
    }
    ~Loaded()
    {
        if (!closed)
        {
            static_cast<void>(close());
        }
    }
    Loaded(const Loaded&) = delete;
    Loaded& operator=(const Loaded&) = delete;

    [[nodiscard]] HttpCompletion collect()
    {
        std::optional<HttpCompletion> done{};
        REQUIRE(eventually(
            [&]
            {
                const auto polled = registry.poll_http(module, session);
                REQUIRE(polled);
                done = *polled;
                return done.has_value();
            }));
        return *done;
    }

    // Stop, drain and release through the registry; busy while the provider
    // is still finishing, then its final state.
    [[nodiscard]] HttpClientFinal close()
    {
        ModuleResult<HttpClientFinal> final_state = std::unexpected(ModuleStatus::busy);
        REQUIRE(eventually(
            [&]
            {
                final_state = registry.close_http(module, session);
                return final_state.has_value() || final_state.error() != ModuleStatus::busy;
            }));
        REQUIRE(final_state);
        closed = true;
        return *final_state;
    }

    ModuleRegistry& registry;
    ModuleId module{};
    SessionStamp session{1U, 1U};
    bool closed{};
};

TEST_CASE("The registry loads the network library for its role only", "[standalone-terminal][standalone-st11]")
{
    LoopbackServer server;
    ModuleRegistry registry;
    const auto loaded = registry.load(TERMINAL_NETWORK_MODULE);
    REQUIRE(loaded);
    // A root that offers an HTTP client must be created for that role.
    CHECK(registry.create(*loaded, SessionStamp{1U, 1U}) == ModuleStatus::unsupported);
    REQUIRE(registry.close(*loaded) == ModuleStatus::ok);
    const auto again = registry.load(TERMINAL_NETWORK_MODULE);
    REQUIRE(again);
    CHECK(registry.create(*again, SessionStamp{1U, 1U}, ModuleRole::http_client, Resources::radio) == ModuleStatus::invalid);
    REQUIRE(registry.close(*again) == ModuleStatus::ok);
    CHECK(server.requests() == 0); // loading and creating connect nowhere
}

TEST_CASE("The loaded network library posts once and reports the response", "[standalone-terminal][standalone-st11]")
{
    LoopbackServer server;
    ModuleRegistry registry;
    {
        Loaded loaded{registry};
        CHECK(server.requests() == 0); // Start connects nowhere

        server.answer(200);
        const auto ticket = registry.submit_http(loaded.module, loaded.session, post(server.url()));
        REQUIRE(ticket);
        const auto done = loaded.collect();
        CHECK(done.ticket == *ticket);
        CHECK(done.outcome == HttpOutcome::http_response);
        CHECK(done.http_status == std::uint16_t{200U});
        const auto request = server.received();
        CHECK(request.starts_with("POST /log HTTP/1.1\r\n"));
        CHECK(request.find("Content-Type: application/x-www-form-urlencoded\r\n") != std::string::npos);
        CHECK(request.ends_with("\r\n\r\nnick=TEST&shout=hello+there&send="));

        // A refusal is still a response, and nothing is repeated.
        server.answer(403);
        REQUIRE(registry.submit_http(loaded.module, loaded.session, post(server.url())));
        const auto refused = loaded.collect();
        CHECK(refused.outcome == HttpOutcome::http_response);
        CHECK(refused.http_status == std::uint16_t{403U});
        CHECK(server.requests() == 2);

        // Refused before admission: nothing is sent.
        CHECK(registry.submit_http(loaded.module, loaded.session, post("http://198.51.100.7/log")).error() == ModuleStatus::invalid);
        CHECK(registry.submit_http(loaded.module, loaded.session, post("https://user:secret@reports.example/log")).error() == ModuleStatus::invalid);
        CHECK(registry.submit_http(loaded.module, loaded.session, post("ftp://127.0.0.1/log")).error() == ModuleStatus::invalid);
        CHECK(registry.submit_http(loaded.module, SessionStamp{9U, 1U}, post(server.url())).error() == ModuleStatus::stale);
        CHECK(server.requests() == 2);

        const auto final_state = loaded.close();
        CHECK(final_state.snapshot.state == HttpClientState::stopped);
        CHECK(final_state.snapshot.submitted == 2U);
        CHECK(final_state.snapshot.completed == 2U);
        CHECK_FALSE(final_state.completion);
    }
}

TEST_CASE("Nothing listening means the request was not sent", "[standalone-terminal][standalone-st11]")
{
    std::string closed;
    {
        LoopbackServer server;
        closed = server.url();
    } // the port is free again
    ModuleRegistry registry;
    Loaded loaded{registry};
    REQUIRE(registry.submit_http(loaded.module, loaded.session, post(closed)));
    const auto done = loaded.collect();
    CHECK(done.outcome == HttpOutcome::not_sent);
    CHECK_FALSE(done.http_status);
    const auto snapshot = registry.http_snapshot(loaded.module, loaded.session);
    REQUIRE(snapshot);
    CHECK(snapshot->diagnostic[0] != '\0');
}

TEST_CASE("A request the server holds ends unknown on cancel, timeout or Stop", "[standalone-terminal][standalone-st11]")
{
    LoopbackServer server;
    server.hold();
    ModuleRegistry registry;
    {
        Loaded loaded{registry};
        // Cancelled after the server received it: the outcome is unknown.
        const auto ticket = registry.submit_http(loaded.module, loaded.session, post(server.url()));
        REQUIRE(ticket);
        REQUIRE(eventually([&] { return server.requests() == 1; }));
        CHECK(registry.cancel_http(loaded.module, loaded.session, *ticket) == ModuleStatus::ok);
        const auto cancelled = loaded.collect();
        CHECK(cancelled.outcome == HttpOutcome::unknown);
        CHECK_FALSE(cancelled.http_status);
        server.release();

        // No answer within the total timeout: unknown, and never retried.
        auto slow = post(server.url());
        slow.connect_timeout_ms = 500U;
        slow.total_timeout_ms = 800U;
        REQUIRE(registry.submit_http(loaded.module, loaded.session, slow));
        REQUIRE(eventually([&] { return server.requests() == 2; }));
        const auto timed_out = loaded.collect();
        CHECK(timed_out.outcome == HttpOutcome::unknown);
        server.release();

        // Closed while the server holds it: the registry keeps the result the
        // host never polled and hands it back with the final state.
        const auto pending = registry.submit_http(loaded.module, loaded.session, post(server.url()));
        REQUIRE(pending);
        REQUIRE(eventually([&] { return server.requests() == 3; }));
        const auto final_state = loaded.close();
        REQUIRE(final_state.completion);
        CHECK(final_state.completion->ticket == *pending);
        CHECK(final_state.completion->outcome == HttpOutcome::unknown);
        CHECK(final_state.snapshot.state == HttpClientState::stopped);
        CHECK(registry.submit_http(loaded.module, loaded.session, post(server.url())).error() == ModuleStatus::stale);
        server.release();
    }
    CHECK(server.requests() == 3);
}

} // namespace
