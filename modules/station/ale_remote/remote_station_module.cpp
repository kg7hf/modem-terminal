/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The remote ALE station module: the station role for an embedded modem on a
// serial port.
//
// 50K view: this is a loaded module that stands in for the ALE station running on
// the modem. The operator screen talks to it through the same seven calls it uses
// for the local station; the host connects it to a COM port and calls its owner
// step on every tick. It runs no engine and uses no PC Audio or Radio.
//
// Detailed view: the conversation with the modem is modem_remote_client; this file
// is the module shell around it: the factory, the Windows serial port and clock,
// and the three views the registry reaches (station role, owner step, connection).
// The module is created for one connection. Detaching sends Detach, closes the port
// and leaves the modem to its configured loss policy; it does not stop the station
// on the modem. A stop for the host's own reasons has no counterpart here and does
// nothing to the modem.
//
// 5th-grade view: this is the phone handset for the radio box on the other end of
// the cable. Pick it up, say "still here" now and then, and put it down when done.

#include "modules/station/ale_remote/remote_client.hpp"
#include "modules/station/ale_remote/serial_port_win.hpp"
#include "terminal/ale_station.hpp"
#include "terminal/module.hpp"
#include "terminal/station_host.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <new>

namespace
{

namespace remote = modem_app::remote;
using namespace modem_app::terminal;
namespace station = modem_app::station;

class SystemClock final : public remote::ClientClock
{
public:
    [[nodiscard]] std::uint64_t monotonic_us() const noexcept override
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    [[nodiscard]] std::int64_t utc_unix_ms() const noexcept override
    {
        return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    }
};

remote::ClientIdentity make_identity() noexcept
{
    remote::ClientIdentity identity{};
    // A diagnostic name for this connection, not a credential.
    auto ticks = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    for (auto& byte : identity.id)
    {
        byte = static_cast<std::byte>(ticks & 0xFFU);
        ticks = (ticks >> 8U) | (ticks << 56U);
    }
    if (std::ranges::all_of(identity.id, [](std::byte byte) { return byte == std::byte{0}; }))
    {
        identity.id.front() = std::byte{1};
    }
    return identity;
}

class RemoteStation final : public Module, public AleStationProvider, public StationOwner, public RemoteLink
{
public:
    RemoteStation() noexcept : mClient{mPort, mClock, make_identity()} {}

    // --- Module -------------------------------------------------------------------
    RoleViews roles() noexcept override
    {
        RoleViews views{};
        views.ale_station = this;
        views.station_owner = this;
        views.remote_link = this;
        return views;
    }

    ModuleDiagnostic diagnostic() const noexcept override
    {
        ModuleDiagnostic out{};
        const auto status = mClient.connection();
        std::snprintf(out.text.data(), out.text.size(), "%.*s", static_cast<int>(std::min<std::size_t>(status.diagnostic.size(), out.text.size() - 1U)), status.diagnostic.c_str());
        return out;
    }

    ModuleStatus start() noexcept override { return ModuleStatus::ok; }

    ModuleStatus request_stop() noexcept override
    {
        static_cast<void>(mClient.request_detach());
        return mClient.lifecycle().drained ? ModuleStatus::ok : ModuleStatus::busy;
    }

    ModuleStatus drain() noexcept override { return mClient.lifecycle().drained ? ModuleStatus::ok : ModuleStatus::busy; }

    ModuleStatus Release() noexcept override
    {
        if (!mClient.lifecycle().drained)
        {
            return ModuleStatus::busy;
        }
        delete this;
        return ModuleStatus::ok;
    }

    // --- The station role -----------------------------------------------------------
    station::ProviderInfo info() const noexcept override { return mClient.info(); }
    station::SubmitStatus submit(const station::StationRequestView& request) noexcept override { return mClient.submit(request); }
    station::ResultCount poll_results(std::span<station::StationCommandResult> results) noexcept override { return mClient.poll_results(results); }
    station::SnapshotCopy copy_snapshot(station::Revision after, station::Snapshot& snapshot) noexcept override { return mClient.copy_snapshot(after, snapshot); }
    station::EventBatch read_events(station::EventCursor cursor, std::span<station::StationEvent> events) noexcept override { return mClient.read_events(cursor, events); }
    station::DetachStatus request_detach() noexcept override { return mClient.request_detach(); }
    station::ProviderLifecycle lifecycle() const noexcept override { return mClient.lifecycle(); }

    // --- The owner step --------------------------------------------------------------
    void step() noexcept override { mClient.service(); }
    // The host keeps ticking while a connection is live, which it reads from the link's
    // status; idle here means only that no command or result is waiting.
    bool idle() const noexcept override { return mClient.idle(); }
    // The host's own stop has no counterpart on a remote station: the station is
    // left to the modem's loss policy, and the detach is how the connection ends.
    ModuleStatus stop(StationStopCause) noexcept override { return ModuleStatus::ok; }

    // --- The connection ---------------------------------------------------------------
    ModuleStatus connect(std::string_view port) noexcept override
    {
        if (port.empty() || port.size() >= 32U)
        {
            return ModuleStatus::invalid;
        }
        if (mClient.live())
        {
            return ModuleStatus::busy;
        }
        mClient.connect(port);
        return ModuleStatus::ok;
    }

    void disconnect() noexcept override { static_cast<void>(mClient.request_detach()); }

    RemoteLinkStatus status() const noexcept override
    {
        const auto connection = mClient.connection();
        RemoteLinkStatus out{};
        switch (connection.phase)
        {
        case remote::ConnectionPhase::idle:
            out.phase = RemoteLinkPhase::idle;
            break;
        case remote::ConnectionPhase::resetting:
        case remote::ConnectionPhase::handshaking:
        case remote::ConnectionPhase::reading:
            out.phase = RemoteLinkPhase::connecting;
            break;
        case remote::ConnectionPhase::connected:
            out.phase = RemoteLinkPhase::connected;
            break;
        case remote::ConnectionPhase::detaching:
            out.phase = RemoteLinkPhase::ending;
            break;
        case remote::ConnectionPhase::detached:
            out.phase = RemoteLinkPhase::closed;
            break;
        case remote::ConnectionPhase::failed:
            out.phase = RemoteLinkPhase::failed;
            break;
        }
        std::snprintf(out.port.data(), out.port.size(), "%.*s", static_cast<int>(std::min<std::size_t>(connection.port.size(), out.port.size() - 1U)), connection.port.c_str());
        std::snprintf(out.diagnostic.data(), out.diagnostic.size(), "%.*s", static_cast<int>(std::min<std::size_t>(connection.diagnostic.size(), out.diagnostic.size() - 1U)),
                      connection.diagnostic.c_str());
        out.utc_synchronized = connection.utc_synchronized;
        return out;
    }

private:
    remote::WinSerialPort mPort{};
    SystemClock mClock{};
    remote::RemoteClient mClient;
};

} // namespace

// The coordinated factory is the sole export. Creation is inert: no port is opened
// until the host connects. A remote station takes no local services; a context that
// carries them is for a local station, and this module declines it.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U || context.local_station != nullptr)
    {
        return nullptr;
    }
    return new (std::nothrow) RemoteStation{};
}
