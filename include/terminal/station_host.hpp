/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// What the host lends to a local ALE station module, and how the host drives it.
//
// 50K view: a local station runs the ALE station on this PC with the PC's
// Radio and Audio. The module is a loaded DLL and cannot reach the host's
// objects, so the host passes it a small set of narrow services when it
// creates the module and calls its owner step on every tick of the control
// owner. Nothing here is a registry, a locator or a thread.
//
// Detailed view: every service is an abstract class the host implements and
// the module only calls. The value types are those the Radio and Audio roles
// already use. A service whose device is not bound answers unavailable; that is
// a state of the device, not a fault of the module, so the module loads and
// takes settings with no device open. All calls and the owner step run on the
// host's one serialized control owner. A service call from inside a station
// call or step may do bounded work on its device and nothing else: it never
// loads, creates, closes, starts or replaces a module, never calls a station
// role call and never runs another step. The services are borrowed from
// creation until the module's checked Release returns.
//
// 5th-grade view: the host hands the station a phone, a microphone and a
// clock, and rings it every so often to say "your turn". The station never
// goes into the host's office.

#include "shared/station/ale_contract.hpp"
#include "terminal/module.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace modem_app::terminal
{

// Where the host's radio stands, as the station needs it. It carries the
// host session's own phases besides the radio's link state: no provider,
// stopping and cleanup pending are facts of the host's radio owner that the
// station's start conditions depend on.
enum class StationRadioPhase : std::uint8_t
{
    no_provider,
    disconnected,
    connecting,
    receive_confirmed,
    preparing_transmit,
    transmit_confirmed,
    unknown,
    stopping,
    cleanup_pending
};

struct StationRadioState
{
    StationRadioPhase phase{StationRadioPhase::no_provider};
    // Only the radio's own read-back sets this; any fault clears it.
    std::optional<std::uint64_t> confirmed_hz{};
    // An admitted radio operation the provider has not finished.
    bool in_flight{};
    // The provider's watchdog unkeyed at the transmit time limit.
    bool transmit_limit_expired{};
    bool split_scan{};
    // The last failure's text, empty when the last transaction succeeded.
    std::array<char, 96U> diagnostic{};
};

// The Radio role's operations on the radio the host holds, without configure.
class StationRadioService
{
public:
    [[nodiscard]] virtual StationRadioState state() const noexcept = 0;
    [[nodiscard]] virtual ModuleResult<RadioTicket> submit(const RadioRequest& request) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<std::optional<RadioCompletion>> poll_operation() noexcept = 0;
    [[nodiscard]] virtual ModuleStatus cancel_key(RadioTicket ticket) noexcept = 0;

protected:
    ~StationRadioService() = default;
};

// The playback and snapshot operations of the host's native Audio.
class StationAudioService
{
public:
    // What the host's Audio holds now; with no Audio bound these are the empty
    // snapshots. The references are borrowed for the current serialized call or
    // step only: copy what must be kept, and the host does not change them while
    // a read is in progress.
    [[nodiscard]] virtual const AudioNativeSnapshot& endpoints() const noexcept = 0;
    [[nodiscard]] virtual const AudioInputSnapshot& input() const noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AudioPlaybackToken> begin_playback(std::uint64_t stream) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus submit_playback(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus finish_playback(AudioPlaybackToken token, std::uint64_t end_frame) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AudioPlaybackProgress> playback_progress(AudioPlaybackToken token) const noexcept = 0;
    [[nodiscard]] virtual ModuleStatus abort_playback(AudioPlaybackToken token) noexcept = 0;

protected:
    ~StationAudioService() = default;
};

// Where the host's ALE receive stands, as the operator asked for it. It is
// separate from the fences the station puts around a retune or its own
// transmission: those pause reception for a moment and do not change what was asked.
enum class StationReceivePhase : std::uint8_t
{
    stopped,
    starting,
    receiving,
    stopping,
    faulted
};

struct StationReceiveState
{
    // What the operator last asked for. It stays as asked through a retune, a
    // transmission, a capture gap and a restart of the audio input.
    bool requested{};
    // True once the host has acted on the latest request: it started or retired the
    // route, or found it must wait for an input, or failed. Until then the state is
    // the one before the request.
    bool settled{};
    StationReceivePhase phase{StationReceivePhase::stopped};
    // The reason of the last failure, empty when there is none.
    std::array<char, 96U> fault{};
};

// The host's ALE receive route: the decoded protocol frames and the fences the
// station puts around a retune or its own transmission, and the operator's
// request to receive at all.
class StationReceiveService
{
public:
    // Records that receive should run or stop. It returns at once and does no work:
    // the host's control owner starts or retires the route outside any station call
    // and reports the result through enable_state().
    virtual void request_enable(bool enabled) noexcept = 0;
    // Withdraws a request the host has not acted on, so the route is left as it is. It
    // does nothing once the host has acted: that state is the route's own.
    virtual void revoke_request() noexcept = 0;
    [[nodiscard]] virtual StationReceiveState enable_state() const noexcept = 0;
    [[nodiscard]] virtual ModuleStatus suspend() noexcept = 0;
    [[nodiscard]] virtual ModuleStatus admit(const AleStationRxContext& context) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus poll_protocol(::modem_app::AleProtocolObservation& observation) noexcept = 0;
    // The next thing the receiver heard, as the operator screen shows it: ok with the
    // observation written, empty when there is none yet, and any other status for a
    // receiver failure. The module reads these and publishes them as station events;
    // nothing else consumes them.
    [[nodiscard]] virtual ModuleStatus poll_observation(AleRxObservation& observation) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AleStationRxActivity> activity() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t source_gaps() const noexcept = 0;
    [[nodiscard]] virtual bool suspended() const noexcept = 0;
    // True while the route holds a live subscription to the Audio input.
    [[nodiscard]] virtual bool subscription_live() const noexcept = 0;

protected:
    ~StationReceiveService() = default;
};

// The identity source and the clock of the host process, so that identities
// stay unique across every module and the station reads the one monotonic
// time the rest of the host uses. UTC is separate metadata and not here.
class StationHostCore
{
public:
    // Nonzero, never issued twice in the host process.
    [[nodiscard]] virtual std::uint64_t issue_identity() noexcept = 0;
    // The identity of this installation: the same on every run of the host
    // program on this PC, so a station's events stay attributable to one device
    // across restarts. It is not a secret and not a hardware address.
    [[nodiscard]] virtual std::array<std::uint8_t, 16U> installation_id() const noexcept = 0;
    // A fresh boot identity for each station instance created: nonzero, unique
    // across runs of the host program and across reloads inside one run. With the
    // installation identity and the event sequence it identifies an event for
    // history and de-duplication. A counter that restarts with the process, or a
    // value reused when a station is created again, is not enough.
    [[nodiscard]] virtual std::uint64_t issue_boot_identity() noexcept = 0;
    // The host's monotonic time. The module wraps it as the AleReceiveClock the
    // station engine reads, so no second time model exists.
    [[nodiscard]] virtual std::chrono::steady_clock::time_point monotonic_now() const noexcept = 0;

protected:
    ~StationHostCore() = default;
};

// The outcome of one settings-store job.
struct StationSettingsJob
{
    enum class Kind : std::uint8_t
    {
        load,
        commit
    };
    Kind kind{Kind::load};
    ModuleStatus status{ModuleStatus::failed};
    // For a load that found a record, and for a commit: the record involved.
    std::optional<station::SettingsRecord> record{};
};

// The host's file adapter for the station settings. A job is admitted without
// waiting and finishes on the host's own time; the module collects it with
// poll. No call performs file I/O in the caller.
//
// Ownership: a successful request_commit has copied the record before it
// returns, so the caller's record need not live on; a refused request keeps
// nothing. One job is outstanding at a time. A second admission answers busy
// until poll has handed over the finished job, which frees the result credit.
// An empty poll means nothing has finished; a job whose status is not ok means
// it finished unsuccessfully and changed nothing.
class StationSettingsStore
{
public:
    [[nodiscard]] virtual ModuleStatus request_load() noexcept = 0;
    [[nodiscard]] virtual ModuleStatus request_commit(const station::SettingsRecord& record) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<std::optional<StationSettingsJob>> poll() noexcept = 0;

protected:
    ~StationSettingsStore() = default;
};

// The bundle a local station module is created with. Any member may be null:
// a null device service means that device is unavailable, never an error. The
// module is refused without the core.
struct LocalStationServices
{
    StationRadioService* radio{};
    StationAudioService* audio{};
    StationReceiveService* receive{};
    StationHostCore* core{};
    StationSettingsStore* store{};
};

// How the host drives a local station. Called on the control owner at every
// periodic tick from creation until the module's checked Release, whether or not
// anything is pending: timeouts, dwell and cleanup need service when no
// command or frame arrives. A step reads at most station_step_protocol_frames
// decoded frames; cleanup and deadlines advance whatever that bound.
inline constexpr std::size_t station_step_protocol_frames = 8U;

// Why the host stops a station. The cause sets how an exchange that was open
// is recorded: an operator's stop ends it as stopped by the operator, a host
// fault (a lost device, a disposal, a supervisor failure) ends it as a failure.
// A device or supervisor failure is never relabelled as an operator's stop.
enum class StationStopCause : std::uint8_t
{
    operator_stop,
    host_fault
};

class StationOwner
{
public:
    virtual void step() noexcept = 0;
    // False while any admitted command, scan, exchange, transmission, cleanup or
    // result the host has not taken remains.
    [[nodiscard]] virtual bool idle() const noexcept = 0;
    // Retires everything the station is doing, with checked cleanup, for the
    // stated cause. Ok means the cleanup is finished; busy means it is not, and
    // the host's steps keep finishing it; any other status is a hard failure that
    // is kept until a repeated stop asks again. It is a host-local call for the
    // PC's own control owner: it is not one of the station role's seven calls and
    // has no counterpart on a remote station.
    [[nodiscard]] virtual ModuleStatus stop(StationStopCause cause) noexcept = 0;

protected:
    ~StationOwner() = default;
};

// Where a remote station's connection stands, as the host shows it.
enum class RemoteLinkPhase : std::uint8_t
{
    idle,       // Created, not connected.
    connecting, // The port is open and the handshake or first reads are running.
    connected,  // The modem's state is known and commands are admitted.
    ending,     // A detach is under way.
    closed,     // Closed on request.
    failed      // The connection ended on its own; see the diagnostic.
};

struct RemoteLinkStatus
{
    RemoteLinkPhase phase{RemoteLinkPhase::idle};
    std::array<char, 32U> port{};
    std::array<char, 160U> diagnostic{};
    bool utc_synchronized{}; // The modem holds the PC's UTC from the last exchange.
};

// What a station provider that runs on another device gives the host besides the
// station role: where to connect, and how the connection stands. It is the host's
// control owner that calls it; connect returns at once and the steps do the work.
// Connecting sends no station command, changes no setting and starts nothing on
// the modem.
class RemoteLink
{
public:
    // Opens the named serial port and begins the handshake. Busy while a connection
    // is live. After one has ended, closed or failed, it may be called again: that is a
    // new session and a new binding, never the revival of the old one, and a command
    // built for the old binding is stale.
    [[nodiscard]] virtual ModuleStatus connect(std::string_view port) noexcept = 0;
    // Ends the connection with a Detach and closes the port; the modem keeps to its
    // configured loss policy and is not stopped. Harmless when there is no connection.
    virtual void disconnect() noexcept = 0;
    [[nodiscard]] virtual RemoteLinkStatus status() const noexcept = 0;

protected:
    ~RemoteLink() = default;
};

} // namespace modem_app::terminal
