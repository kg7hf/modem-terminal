/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The remote station module loaded through the module registry, with no modem
// attached: it checks the shell around the client (factory, views, connection
// control and the retirement through the registry) and a connection to a port that
// does not exist. Nothing here opens a real serial port.
#include "framework/identity.hpp"
#include "framework/module_registry.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <thread>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;
namespace station = modem_app::station;

struct LoadedRemote
{
    ModuleRegistry registry;
    SessionStamp session{detail::issue_identity(), 1U};
    ModuleId module{};

    LoadedRemote()
    {
        const auto loaded = registry.load(TERMINAL_ALE_REMOTE_LIBRARY);
        REQUIRE(loaded.has_value());
        module = *loaded;
        REQUIRE(registry.create(module, session, ModuleRole::ale_station) == ModuleStatus::ok);
        REQUIRE(registry.start(module) == ModuleStatus::ok);
    }
};

} // namespace

TEST_CASE("The remote station module is created inert and reports itself unconnected", "[remote-serial][module]")
{
    LoadedRemote remote;
    const auto link = remote.registry.remote_status(remote.module, remote.session);
    REQUIRE(link.has_value());
    CHECK(link->phase == RemoteLinkPhase::idle);
    const auto info = remote.registry.station_info(remote.module, remote.session);
    REQUIRE(info.has_value());
    CHECK(info->location == station::StationLocation::remote);
    CHECK(info->binding == 0U);
    CHECK(info->connection == station::Readiness::unavailable);
    // Nothing is available before a connection: a command is not admitted.
    station::StationRequestView request{};
    request.correlation = 1U;
    request.binding = 1U;
    request.operation = station::Operation::stop_ale;
    const auto submitted = remote.registry.submit_station(remote.module, remote.session, request);
    REQUIRE(submitted.has_value());
    CHECK(*submitted == station::SubmitStatus::unavailable);
}

TEST_CASE("Connecting to a port that does not exist fails with a clear reason and sends nothing", "[remote-serial][module]")
{
    LoadedRemote remote;
    CHECK(remote.registry.connect_remote(remote.module, remote.session, "") == ModuleStatus::invalid);
    REQUIRE(remote.registry.connect_remote(remote.module, remote.session, "COM_NO_SUCH_PORT") == ModuleStatus::ok);
    const auto link = remote.registry.remote_status(remote.module, remote.session);
    REQUIRE(link.has_value());
    CHECK(link->phase == RemoteLinkPhase::failed);
    CHECK(std::string_view{link->port.data()} == "COM_NO_SUCH_PORT");
    CHECK(std::string_view{link->diagnostic.data()}.find("The port does not exist") != std::string_view::npos);
    // The connection ended, so it can be made again: a new attempt, not the old one revived.
    REQUIRE(remote.registry.connect_remote(remote.module, remote.session, "COM_NO_SUCH_PORT_2") == ModuleStatus::ok);
    const auto again = remote.registry.remote_status(remote.module, remote.session);
    REQUIRE(again.has_value());
    CHECK(again->phase == RemoteLinkPhase::failed);
    CHECK(std::string_view{again->port.data()} == "COM_NO_SUCH_PORT_2");
}

TEST_CASE("The module retires through the registry, with its disposition said honestly", "[remote-serial][module]")
{
    LoadedRemote remote;
    REQUIRE(remote.registry.connect_remote(remote.module, remote.session, "COM_NO_SUCH_PORT") == ModuleStatus::ok);
    std::optional<station::ProviderLifecycle> final_state;
    for (int attempt = 0; attempt < 50 && !final_state; ++attempt)
    {
        static_cast<void>(remote.registry.step_station(remote.module, remote.session));
        const auto closed = remote.registry.close_station(remote.module, remote.session);
        if (closed)
        {
            final_state = *closed;
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
    }
    REQUIRE(final_state.has_value());
    CHECK(final_state->drained);
    // No session was ever established, so nothing of the modem's is left running by the PC.
    CHECK(final_state->disposition == station::StationDisposition::stopped);
}

// Hidden: run it by name with TERMINAL_REMOTE_PORT set to the COM port of a modem. It
// connects, lets the session settle, reads the state and detaches. It sends only the
// session's own traffic (Hello, heartbeat, UTC, snapshot, events, Detach) and no
// station command, so it changes nothing on the modem beyond ending a session.
TEST_CASE("A real modem on a COM port answers the connection and reports its state", "[.][remote-serial][hardware]")
{
    const char* port = std::getenv("TERMINAL_REMOTE_PORT");
    REQUIRE(port != nullptr);
    LoadedRemote remote;
    REQUIRE(remote.registry.connect_remote(remote.module, remote.session, port) == ModuleStatus::ok);
    RemoteLinkStatus link{};
    for (int turn = 0; turn < 600 && link.phase != RemoteLinkPhase::connected && link.phase != RemoteLinkPhase::failed; ++turn)
    {
        static_cast<void>(remote.registry.step_station(remote.module, remote.session));
        link = remote.registry.remote_status(remote.module, remote.session).value_or(link);
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    INFO(std::string_view{link.diagnostic.data()});
    REQUIRE(link.phase == RemoteLinkPhase::connected);
    // Let a few heartbeats, the UTC exchange and the first reads run.
    for (int turn = 0; turn < 300; ++turn)
    {
        static_cast<void>(remote.registry.step_station(remote.module, remote.session));
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    link = remote.registry.remote_status(remote.module, remote.session).value_or(link);
    CHECK(link.phase == RemoteLinkPhase::connected);
    CHECK(link.utc_synchronized);
    const auto info = remote.registry.station_info(remote.module, remote.session);
    REQUIRE(info.has_value());
    std::printf("device id bytes %zu, firmware '%s', station '%s', capabilities %zu, event kinds 0x%x\n", info->device_id.size(), std::string{info->firmware.view()}.c_str(),
                std::string{info->station_revision.view()}.c_str(), info->capabilities.size(), static_cast<unsigned>(info->event_kinds));
    station::Snapshot snapshot;
    const auto copy = remote.registry.copy_station_snapshot(remote.module, remote.session, 0U, snapshot);
    REQUIRE(copy.has_value());
    CHECK(copy->status == station::SnapshotStatus::current);
    std::printf("snapshot: receive %u scan %u inhibit %u policy active %u saved %u, %zu actions, diagnostic '%s', clock utc revision %llu\n", static_cast<unsigned>(snapshot.receive),
                static_cast<unsigned>(snapshot.scan), static_cast<unsigned>(snapshot.inhibit), static_cast<unsigned>(snapshot.active_loss_policy), static_cast<unsigned>(snapshot.saved_loss_policy),
                snapshot.actions.size(), std::string{snapshot.diagnostic.view()}.c_str(), static_cast<unsigned long long>(snapshot.clock.utc_revision));
    std::array<station::StationEvent, 8> events;
    const auto batch = remote.registry.read_station_events(remote.module, remote.session, {}, events);
    REQUIRE(batch.has_value());
    std::printf("events: %zu read, lost before first %llu\n", batch->written, static_cast<unsigned long long>(batch->lost_before_first));
    // End the session.
    std::optional<station::ProviderLifecycle> final_state;
    for (int attempt = 0; attempt < 200 && !final_state; ++attempt)
    {
        static_cast<void>(remote.registry.step_station(remote.module, remote.session));
        const auto closed = remote.registry.close_station(remote.module, remote.session);
        if (closed)
        {
            final_state = *closed;
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
    }
    REQUIRE(final_state.has_value());
    std::printf("detached: drained %d disposition %u\n", final_state->drained ? 1 : 0, static_cast<unsigned>(final_state->disposition));
}

} // namespace modem_test
