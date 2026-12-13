/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/host_records.hpp"
#include "terminal/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

namespace modem_app::terminal
{

inline constexpr std::size_t audio_max_devices = 64U;
inline constexpr std::size_t audio_max_formats = 64U;
inline constexpr std::size_t audio_max_channels = 8U;
inline constexpr std::size_t audio_max_subscribers = 8U;
inline constexpr std::size_t audio_block_max_bytes = 32768U;

enum class AudioDirection : std::uint8_t
{
    capture,
    playback
};
enum class AudioSourceKind : std::uint8_t
{
    file,
    device
};
enum class AudioEncoding : std::uint8_t
{
    signed_pcm,
    unsigned_pcm,
    ieee_float
};
enum class AudioByteOrder : std::uint8_t
{
    little_endian,
    big_endian
};
enum class AudioBitAlignment : std::uint8_t
{
    least_significant,
    most_significant
};
enum class AudioChannel : std::uint8_t
{
    unspecified,
    mono,
    front_left,
    front_right,
    front_center,
    low_frequency,
    back_left,
    back_right,
    side_left,
    side_right
};

// Interleaved frames, with channel order preserved exactly. Integer PCM is
// two's complement (signed) or offset binary (unsigned). Padding bits are not
// acquired precision. Unused channel entries are unspecified. No mixing,
// channel selection, gain or rate conversion is implied by this description.
struct AudioFormat
{
    std::uint32_t sample_rate_hz{};
    AudioEncoding encoding{AudioEncoding::signed_pcm};
    AudioByteOrder byte_order{AudioByteOrder::little_endian};
    std::uint8_t container_bits{};
    std::uint8_t valid_bits{};
    AudioBitAlignment bit_alignment{AudioBitAlignment::least_significant};
    std::uint8_t channels{};
    std::array<AudioChannel, audio_max_channels> channel_order{};
    friend constexpr bool operator==(const AudioFormat&, const AudioFormat&) noexcept = default;
};

// Owned, NUL-terminated UTF-8 with zero tail; reject oversized identities rather
// than truncate. Display names are never endpoint identities. An unavailable
// identity cannot fall back to a default device with a similar name.
struct AudioDeviceId
{
    std::array<char, 512U> value{};
    friend constexpr bool operator==(const AudioDeviceId&, const AudioDeviceId&) noexcept = default;
};

struct AudioDeviceDescriptor
{
    AudioDeviceId id{};
    std::array<char, 256U> name{};
    AudioDirection direction{};
    bool is_default{};
};

struct AudioListResult
{
    std::size_t count{};
    bool truncated{};
};

struct AudioEndpointSelection
{
    AudioDeviceId device{};
    AudioFormat format{};
    friend constexpr bool operator==(const AudioEndpointSelection&, const AudioEndpointSelection&) noexcept = default;
};

// Host-issued, nonzero identity. A replacement source gets a new source ID;
// source discontinuities change epoch; subscriber-only loss does not. A stale source never addresses its
// replacement, even when the OS reuses the endpoint or native buffer.
struct AudioSourceStamp
{
    SessionStamp session{};
    std::uint64_t source{};
    std::uint64_t epoch{};
    friend constexpr bool operator==(AudioSourceStamp, AudioSourceStamp) noexcept = default;
};

struct AudioBlockInfo
{
    AudioSourceStamp source{};
    AudioFormat format{};
    std::uint64_t first_frame{};
    std::uint32_t frames{};
};

enum class AudioGapReason : std::uint8_t
{
    capture_loss,
    subscriber_overflow,
    source_restart,
    radio_retune
};

struct AudioDiscontinuity
{
    AudioSourceStamp source{};
    std::uint64_t next_frame{};
    std::optional<std::uint64_t> lost_frames{}; // absent when loss is not measurable
    AudioGapReason reason{};
};

struct AudioPending
{
};
struct AudioEnd
{
    AudioSourceStamp source{};
    std::uint64_t end_frame{};
};
using AudioCaptureResult = std::variant<AudioPending, AudioBlockInfo, AudioDiscontinuity, AudioEnd>;

enum class AudioStreamPhase : std::uint8_t
{
    stopped,
    starting,
    running,
    paused,
    eof,
    stopping,
    cleanup_pending,
    faulted
};

struct AudioMeter
{
    AudioSourceStamp source{};
    std::uint64_t end_frame{};
    std::uint64_t measured_at_monotonic_ns{};
    double peak_dbfs{};
    double rms_dbfs{};
    std::uint64_t clipped_samples{};
};

struct AudioInputSnapshot
{
    AudioStreamPhase phase{AudioStreamPhase::stopped};
    AudioSourceStamp source{};
    std::optional<AudioFormat> actual_format{};
    std::uint64_t next_frame{}; // source position, distinct from delivered count across gaps
    std::uint64_t captured_through_frame{}; // native callback watermark, including queued blocks
    std::uint64_t delivered_frames{};
    std::uint64_t overrun_events{};
    std::uint64_t discarded_frames{};
    std::optional<AudioMeter> meter{};
    ModuleStatus fault{ModuleStatus::ok};
};

// Shared file/native source role, borrowed from the existing Module root.
// One serialized owner calls capture. Only AudioBlockInfo fills output, with
// exactly frames * channels * container_bits/8 bytes; no retained borrow.
// Empty live queues return AudioPending, never EOF. Loss is published before
// the next block. The producer cannot wait for a downstream subscriber.
class AudioInput
{
public:
    [[nodiscard]] virtual ModuleResult<AudioCaptureResult> capture(std::span<std::byte> output) noexcept = 0;
    [[nodiscard]] virtual AudioInputSnapshot input_snapshot() const noexcept = 0;

protected:
    ~AudioInput() = default;
};

struct NativeAudioConfiguration
{
    AudioSourceStamp source{};
    std::uint64_t playback_stream{}; // host-issued opened-output identity; nonzero when playback is selected
    std::uint64_t monitor_stream{};  // distinct identity and clock/position, nonzero when monitor is selected
    std::optional<AudioEndpointSelection> capture{};
    std::optional<AudioEndpointSelection> playback{};
    std::optional<AudioEndpointSelection> monitor{};
};

enum class AudioLevelUnit : std::uint8_t
{
    decibels,
    percent
};
struct AudioHardwareLevel
{
    AudioLevelUnit unit{};
    double minimum{};
    double maximum{};
    double step{};
    double current{};
};

struct AudioLevelSetting
{
    AudioLevelUnit unit{};
    double value{};
};

// Native Audio factory publication codes. Ingress is host-owned and does
// not appear among the provider's publications.
enum class AudioSupervisionActivity : std::uint32_t
{
    capture = 1U,
    playback,
    monitor,
};

// Host-issued exclusive grant. stream identifies the opened output lifetime;
// request identifies one playback. Both are nonzero and never reused. A stale
// token cannot submit, finish, cancel or acknowledge a replacement operation.
struct AudioPlaybackToken
{
    SessionStamp session{};
    std::uint64_t stream{};
    std::uint64_t request{};
    friend constexpr bool operator==(AudioPlaybackToken, AudioPlaybackToken) noexcept = default;
};

enum class AudioPlaybackPhase : std::uint8_t
{
    accepting,
    draining,
    played,
    cancelling,
    cancelled,
    cleanup_pending,
    faulted
};

struct AudioPlaybackProgress
{
    AudioPlaybackToken token{};
    AudioPlaybackPhase phase{AudioPlaybackPhase::accepting};
    std::uint64_t submitted_frames{};
    std::uint64_t played_frames{};
    std::uint64_t underrun_events{};
    std::uint64_t payload_underrun_events{}; // inserted silence between submitted payload blocks
    std::optional<AudioMeter> meter{}; // submitted digital PCM, not RF or speaker power
    ModuleStatus fault{ModuleStatus::ok};
};

struct AudioNativeSnapshot
{
    std::uint64_t playback_stream{};
    std::uint64_t monitor_stream{};
    std::optional<AudioEndpointSelection> actual_capture{};
    std::optional<AudioEndpointSelection> actual_playback{};
    std::optional<AudioEndpointSelection> actual_monitor{};
    bool cleanup_pending{};
};

// Native device/configuration/output role, alongside AudioInput and Module.
// Enumerate/query/configure are control-thread operations. Configure is inert;
// Module::start opens the exact endpoints/formats or fails. The host owns the
// mandatory physical-audio claim through checked Stop/drain/Release. A provider
// does not acquire a second claim or decide radio/PTT policy.
class NativeAudio
{
public:
    [[nodiscard]] virtual ModuleResult<AudioListResult> enumerate(AudioDirection direction, std::span<AudioDeviceDescriptor> output) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AudioListResult> formats(AudioDirection direction, const AudioDeviceId& device, std::span<AudioFormat> output) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus supports(AudioDirection direction, const AudioEndpointSelection& selection) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus configure(const NativeAudioConfiguration& configuration) noexcept = 0;
    [[nodiscard]] virtual AudioNativeSnapshot native_snapshot() const noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AudioHardwareLevel> hardware_level(AudioDirection direction) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AudioHardwareLevel> set_hardware_level(AudioDirection direction, AudioLevelUnit unit, double value) noexcept = 0;

    // token.stream selects the configured modem or monitor output. Each has
    // its own frame clock. One physical endpoint admits one operation at a
    // time; monitor yields to the host's modem grant, never mixes with it.
    [[nodiscard]] virtual ModuleStatus begin_playback(AudioPlaybackToken token) noexcept = 0;
    // Copy before return; busy consumes ZERO bytes. Blocks are contiguous,
    // whole interleaved frames in the exact configured output format.
    [[nodiscard]] virtual ModuleStatus submit_playback(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> samples) noexcept = 0;
    // End of submission, not completion. Grant stays held until played or
    // checked abort, plus any station-owned PTT cleanup. No implicit mixing.
    [[nodiscard]] virtual ModuleStatus finish_playback(AudioPlaybackToken token, std::uint64_t end_frame) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<AudioPlaybackProgress> playback_progress(AudioPlaybackToken token) const noexcept = 0;
    [[nodiscard]] virtual ModuleStatus abort_playback(AudioPlaybackToken token) noexcept = 0;

protected:
    ~NativeAudio() = default;
};

} // namespace modem_app::terminal
