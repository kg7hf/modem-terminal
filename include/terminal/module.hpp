/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/received_frame.hpp"
#include "terminal/audio.hpp"
#include "terminal/host_records.hpp"
#include "terminal/http.hpp"
#include "terminal/module_build.hpp"
#include "terminal/recording.hpp"
#include "terminal/logging.hpp"
#include "terminal/status.hpp"
#include "terminal/supervision.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#if defined(_WIN32)
#define MODEM_TERMINAL_MODULE_EXPORT __declspec(dllexport)
#else
#define MODEM_TERMINAL_MODULE_EXPORT __attribute__((visibility("default")))
#endif

namespace modem_app
{
struct AleProtocolObservation;
}

namespace modem_app::terminal
{

inline constexpr std::size_t replay_block_max_frames = 4096U;
inline constexpr std::uint32_t file_audio_rate_hz = 48000U;
inline constexpr std::size_t file_audio_path_max_bytes = 511U;

// The existing file reader's exact source representation, before any
// consumer-specific interpretation.
inline constexpr AudioFormat replay_pcm16_format{
    .sample_rate_hz = file_audio_rate_hz,
    .container_bits = 16U,
    .valid_bits = 16U,
    .channels = 1U,
    .channel_order = {AudioChannel::mono}
};

class FileAudio
{
public:
    [[nodiscard]] virtual ModuleStatus configure_file(std::string_view absolute_utf8_path, AudioSourceStamp source) noexcept = 0;
    [[nodiscard]] virtual std::optional<std::uint64_t> total_frames() const noexcept = 0;

protected:
    ~FileAudio() = default;
};

struct AleRxProfile
{
    std::string_view own_address;
    std::string_view input_identity;
    std::string_view channel_identity;
    std::optional<std::uint64_t> declared_frequency_hz{};
    AudioSourceKind source_kind{AudioSourceKind::file};
    AudioSourceStamp source{};
};

enum class AleRxObservationKind : std::uint8_t
{
    sounding,
    call,
    partial_frame,
    discontinuity
};

// Where an observation's UTC came from. A station event's own UTC is the radio's;
// the PC's receipt time is a PC-side policy for a live first delivery and is never
// the time of the RF. A record written before the basis was kept leaves it unspecified.
enum class AleRxUtcBasis : std::uint8_t
{
    unspecified,
    event_utc,
    pc_receipt
};

struct AleRxObservation
{
    SessionStamp session{};
    AleRxObservationKind kind{};
    AudioSourceKind source_kind{AudioSourceKind::file};
    std::uint64_t sequence{};
    std::uint64_t segment{};
    std::uint64_t sample_index{};
    std::array<char, 16U> own_address{};
    std::array<char, 16U> origin_address{};
    std::array<char, 16U> destination_address{};
    std::array<char, 256U> input_identity{};
    std::array<char, 64U> channel_identity{};
    std::optional<std::uint64_t> declared_frequency_hz{};
    // Retained receive context, never inferred from a later tune or the replay declaration.
    std::optional<std::uint64_t> confirmed_frequency_hz{};
    std::uint64_t capture_tag{};
    // Live observation publication time; replay never substitutes playback time for reception UTC.
    std::optional<std::int64_t> observed_utc_unix_milliseconds{};
    AleRxUtcBasis utc_basis{AleRxUtcBasis::unspecified};
    std::optional<AleReceivedFrameDetails> frame{};
};

enum class AleRxPhase : std::uint8_t
{
    streaming,
    eof,
    faulted
};

struct AleRxProgress
{
    AleRxPhase phase{AleRxPhase::streaming};
    ModuleStatus fault{ModuleStatus::ok};
    std::uint64_t processed_frames{};
    std::uint64_t dropped_observations{};
};

struct AleStationRxContext
{
    std::uint64_t generation{}; // Nonzero, increasing for this loaded live root.
    std::uint64_t next_frame{};
    std::array<char, 64U> channel_identity{};
    std::uint64_t confirmed_frequency_hz{};
};
struct AleStationRxActivity
{
    std::uint64_t generation{};
    std::uint64_t through_frame{};
    std::optional<std::uint64_t> last_word_end{};
};

inline constexpr std::uint32_t ale_unadjusted_input_level = 10000U;

class AleReceive
{
public:
    [[nodiscard]] virtual ModuleStatus apply_profile(const AleRxProfile& profile) noexcept = 0;
    // Level is the gain already applied to these exact PCM bytes, in 0..10000.
    // It scopes the local noise estimate; it does not rescale PCM in the provider.
    // Busy leaves ownership of both bytes and level with the caller.
    [[nodiscard]] virtual ModuleStatus submit(const AudioBlockInfo& block, std::span<const std::byte> pcm,
                                              std::uint32_t input_level = ale_unadjusted_input_level) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus gap(const AudioDiscontinuity& gap) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus finish(std::uint64_t end_frame) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<std::optional<AleRxObservation>> poll() noexcept = 0;
    [[nodiscard]] virtual AleRxProgress progress() const noexcept = 0;
    // A successful live fence queues the barrier and immediately makes old
    // generations ineligible for protocol control. Busy changes no state.
    [[nodiscard]] virtual ModuleStatus fence_channel(const AleStationRxContext& context) noexcept = 0;
    // Output is assigned only on ok. No frame is empty; control queue loss is
    // a visible fault. The provider never lends the caller a frame.
    [[nodiscard]] virtual ModuleStatus poll_protocol(::modem_app::AleProtocolObservation& observation) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AleStationRxActivity> station_activity() const noexcept = 0;

protected:
    ~AleReceive() = default;
};

// Which radio the provider drives. One provider serves every brand: the model
// picks the protocol owner when the endpoint is bound.
enum class RadioModel : std::uint8_t
{
    icom_ic9100,
    yaesu_ft817
};

// How the modem audio reaches the radio, where the radio has more than one
// path. The FT-817's DATA jack is used in its DIG mode, its microphone jack in
// USB mode; the IC-9100 provider ignores it.
enum class RadioAudioPath : std::uint8_t
{
    data_jack,
    microphone_jack
};

struct RadioEndpoint
{
    std::array<char, 32U> device{};
    std::uint32_t baud{19200U};
    bool use_tuner{};
    RadioModel model{RadioModel::icom_ic9100};
    RadioAudioPath audio_path{RadioAudioPath::data_jack};
};

struct ConfirmedTune
{
    std::uint64_t frequency_hz{};
};

enum class RadioLinkState : std::uint8_t
{
    disconnected,
    connecting,
    receive_confirmed,
    preparing_transmit, // PTT may already be asserted; modem audio must wait.
    transmit_confirmed,  // Ready for modem audio.
    unknown
};
enum class RadioOperation : std::uint8_t
{
    tune_usb, key, unkey, prepare_ale_scan, end_ale_scan
};
struct RadioRequest
{
    RadioOperation operation{};
    // Tune destination; expected channel for key; optional park for
    // prepare_ale_scan (zero disables parking). Zero for unkey/end_ale_scan.
    std::uint64_t frequency_hz{};
    std::uint32_t preparation_budget_ms{}; // Key only. Zero means no caller deadline.
};
struct RadioCapabilities
{
    bool split_scan{};
};

struct RadioTicket
{
    std::uint64_t value{};
    friend constexpr bool operator==(RadioTicket, RadioTicket) noexcept = default;
};
struct RadioCompletion
{
    RadioTicket ticket{};
    RadioOperation operation{};
    ModuleStatus status{ModuleStatus::failed};
    std::optional<ConfirmedTune> confirmed{};
};
struct RadioSnapshot
{
    RadioLinkState state{RadioLinkState::disconnected};
    std::optional<ConfirmedTune> confirmed{};
    std::optional<RadioTicket> in_flight{};
    bool transmit_limit_expired{};
    ModuleStatus fault{ModuleStatus::ok};
    RadioCapabilities capabilities{};
};
class Radio
{
public:
    [[nodiscard]] virtual ModuleStatus configure(const RadioEndpoint& endpoint) noexcept = 0;
    // The sole serial worker issues operations. Pending or uncollected work
    // makes submit busy. A successful poll copies and retires one result.
    [[nodiscard]] virtual ModuleResult<RadioTicket> submit(const RadioRequest& request) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<std::optional<RadioCompletion>> poll_operation() noexcept = 0;
    [[nodiscard]] virtual RadioSnapshot snapshot() const noexcept = 0;
    // Cancels only the matching pending key, including a keyed settling
    // interval. The terminal result reports checked release or a fault.
    [[nodiscard]] virtual ModuleStatus cancel_key(RadioTicket ticket) noexcept = 0;

protected:
    ~Radio() = default;
};

// The complete ALE station role; see terminal/ale_station.hpp.
class AleStationProvider;

// What the host lends to a local station module and how it drives that module;
// see terminal/station_host.hpp.
struct LocalStationServices;
class StationOwner;
// How a remote station provider is connected; see terminal/station_host.hpp.
class RemoteLink;

struct RoleViews
{
    FileAudio* audio{};
    AleReceive* ale_receive{};
    Radio* radio{};
    AudioInput* audio_input{};
    NativeAudio* native_audio{};
    Recording* recording{};
    Logging* logging{};
    // Borrowed from the root while it lives; zero when the provider offers no
    // HTTP client. The registry checks it against the role it was created for.
    HttpClient* http_client{};
    // Borrowed from the root while it lives; zero when the provider is not a
    // complete ALE station. This is a separate role from ale_receive.
    AleStationProvider* ale_station{};
    // Borrowed from the root while it lives; zero unless the provider is a local
    // station the host drives with a periodic step. Only a station has it.
    StationOwner* station_owner{};
    // Borrowed from the root while it lives; zero unless the provider runs the station
    // on another device and is connected by the host.
    RemoteLink* remote_link{};
};

struct ModuleDiagnostic
{
    std::array<char, 96U> text{};
    std::optional<std::uint64_t> discarded_observations{};
};

class Module
{
public:
    [[nodiscard]] virtual RoleViews roles() noexcept = 0;
    [[nodiscard]] virtual ModuleDiagnostic diagnostic() const noexcept = 0;
    [[nodiscard]] virtual ModuleStatus start() noexcept = 0;
    [[nodiscard]] virtual ModuleStatus request_stop() noexcept = 0;
    [[nodiscard]] virtual ModuleStatus drain() noexcept = 0;
    [[nodiscard]] virtual ModuleStatus Release() noexcept = 0;

protected:
    ~Module() = default;
};

// Provider defines MODEM_TERMINAL_MODULE_FACTORY with C linkage and this signature.
#define MODEM_TERMINAL_STRINGIFY_FACTORY_INNER(symbol) #symbol
#define MODEM_TERMINAL_STRINGIFY_FACTORY(symbol) MODEM_TERMINAL_STRINGIFY_FACTORY_INNER(symbol)
inline constexpr char module_factory_symbol[] = MODEM_TERMINAL_STRINGIFY_FACTORY(MODEM_TERMINAL_MODULE_FACTORY);
#undef MODEM_TERMINAL_STRINGIFY_FACTORY
#undef MODEM_TERMINAL_STRINGIFY_FACTORY_INNER
struct ModuleActivityPublication
{
    std::uint32_t activity_code{}; // Interpretation belongs to this module role.
    ActivityIdentity identity{};
    SupervisionPublication publication{};
};

struct ModuleCreateContext
{
    SessionStamp session{};
    // Optional host-owned bindings valid through checked module retirement.
    // A provider copies the handles it uses and never borrows this context.
    std::span<const ModuleActivityPublication> supervision{};
    // The services a local station is created with, or zero for every other
    // module. The host owns them and keeps them alive until the module's
    // checked Release returns; the module copies the pointers it uses.
    const LocalStationServices* local_station{};
};

using ModuleFactory = Module* (*)(const ModuleCreateContext&) noexcept;

} // namespace modem_app::terminal
