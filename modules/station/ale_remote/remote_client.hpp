/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The PC side of one connection to an embedded ALE modem.
//
// 50K view: this class holds the whole conversation with the modem over a serial
// byte stream and shows it as the station provider calls the ALE screen already
// uses: submit a command, poll its results, copy the state, read the events,
// detach. It has no COM port, no clock and no Qt of its own: the port and the
// clock are handed in, so the conversation can be driven in a test with a stand-in
// modem.
//
// Detailed view: the sequence is the one in docs/AI/design/modem.terminal.
// remote-ale-wire.md, sections 2 and 3. The port is reset (DTR low, purge, DTR
// high), the modem says TransportReady, the PC answers Hello with that epoch, and
// only then is anything else sent. From then on a heartbeat goes out at least once
// a second, the state and the events are read, and the PC's UTC is given to the
// modem. A command the screen submits is copied, numbered, sent once and never
// sent again; if the connection ends before its result arrives, its result is an
// unknown outcome. Connecting sends no station command on its own.
//
// One owner calls service() repeatedly and makes every other call; nothing here
// is thread safe. Each service turn calls write at most once; the transport
// determines how long that call takes (the Windows write timeout is 100 ms).
//
// 5th-grade view: this is the operator at the PC end of a phone line to the radio
// box. It dials, checks the box is the right kind, keeps saying "still here",
// passes your requests along once each and writes down the answers.

#include "shared/remote_modem/ale1_wire.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace modem_app::remote
{

// The ordered serial stream to the modem. Reads return currently available bytes.
// Writes may wait within the adapter timeout; reset may wait for line settling.
class SerialTransport
{
public:
    struct Transfer
    {
        std::size_t count{}; // Bytes read or accepted.
        bool ok{true};       // False: the transport has failed and is unusable.
    };

    // Opens the port exclusively. False leaves error() describing why.
    [[nodiscard]] virtual bool open(std::string_view port) noexcept = 0;
    // Drives DTR low, waits for that to finish, purges both directions and drives
    // DTR high (section 2, transport-reset handshake). False on failure.
    [[nodiscard]] virtual bool reset() noexcept = 0;
    // Bytes that have arrived, at most out.size(); zero when none.
    [[nodiscard]] virtual Transfer read(std::span<std::byte> out) noexcept = 0;
    // An accepted prefix of `data`; the caller keeps the rest.
    [[nodiscard]] virtual Transfer write(std::span<const std::byte> data) noexcept = 0;
    virtual void close() noexcept = 0;
    [[nodiscard]] virtual std::string_view error() const noexcept = 0;

protected:
    ~SerialTransport() = default;
};

// Time, in two kinds the protocol keeps apart. Monotonic time never steps; UTC
// is the PC's wall clock and may.
class ClientClock
{
public:
    [[nodiscard]] virtual std::uint64_t monotonic_us() const noexcept = 0;
    [[nodiscard]] virtual std::int64_t utc_unix_ms() const noexcept = 0;

protected:
    ~ClientClock() = default;
};

struct ClientIdentity
{
    std::array<std::byte, 8> id{};
    std::string name{"Modem Terminal"};
};

enum class ConnectionPhase : std::uint8_t
{
    idle,        // Nothing has been started.
    resetting,   // The port is open and the reset handshake is running.
    handshaking, // Waiting for TransportReady and the Hello answer.
    reading,     // Hello succeeded; the first state and settings are being read.
    connected,   // The modem's state is known and commands are admitted.
    detaching,   // Detach has been asked; the connection is ending.
    detached,    // Closed on request.
    failed       // The connection ended without a request; see the diagnostic.
};

struct ConnectionStatus
{
    ConnectionPhase phase{ConnectionPhase::idle};
    std::string port{};
    std::string diagnostic{};
    unsigned attempts{};
    bool utc_synchronized{}; // The modem holds the PC's UTC from the last exchange.
};

class RemoteClient final
{
public:
    RemoteClient(SerialTransport& transport, ClientClock& clock, ClientIdentity identity);
    ~RemoteClient() noexcept;
    RemoteClient(const RemoteClient&) = delete;
    RemoteClient& operator=(const RemoteClient&) = delete;

    // Opens the port and starts the handshake. Nothing is sent to the station.
    void connect(std::string_view port);
    // One turn of the owner: bytes in, frames handled, timers, bytes out.
    void service() noexcept;
    // True when no command is queued or waiting for its result and no result is
    // waiting to be taken.
    [[nodiscard]] bool idle() const noexcept;
    // True while the connection is being made, is up or is ending: the owner must
    // keep calling service() so the heartbeat and the reads go on.
    [[nodiscard]] bool live() const noexcept;
    [[nodiscard]] ConnectionStatus connection() const;

    // The station provider calls (terminal/ale_station.hpp), without the module
    // wrapper.
    [[nodiscard]] st::ProviderInfo info() const noexcept;
    [[nodiscard]] st::SubmitStatus submit(const st::StationRequestView& request) noexcept;
    [[nodiscard]] st::ResultCount poll_results(std::span<st::StationCommandResult> results) noexcept;
    [[nodiscard]] st::SnapshotCopy copy_snapshot(st::Revision after, st::Snapshot& snapshot) noexcept;
    // Reads only the current device and boot. A successful Hello for another
    // device or boot resets this cache and rejects an old cursor; a same-boot
    // reconnect retains each event's original live/history classification.
    [[nodiscard]] st::EventBatch read_events(st::EventCursor cursor, std::span<st::StationEvent> events) noexcept;
    [[nodiscard]] st::DetachStatus request_detach() noexcept;
    [[nodiscard]] st::ProviderLifecycle lifecycle() const noexcept;

private:
    struct State;
    std::unique_ptr<State> mState;
};

} // namespace modem_app::remote
