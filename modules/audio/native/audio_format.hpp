/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"
#include "terminal/audio.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace modem_modules
{

using ::modem_app::terminal::AudioDirection;

// The backend's physical stream slots: one capture, and two independent
// output streams - the modem playback and the optional listening monitor,
// each with its own clock and position. A monitor that names the SAME
// endpoint as the modem output does not get a second slot: the owner routes
// one underlying stream, so the system mixer never combines two producers.
enum class NativeAudioEndpoint : std::uint8_t
{
    capture,
    playback,
    monitor
};

[[nodiscard]] constexpr AudioDirection endpoint_direction(NativeAudioEndpoint endpoint) noexcept
{
    return endpoint == NativeAudioEndpoint::capture ? AudioDirection::capture : AudioDirection::playback;
}

// ST07B native backend helpers over the FROZEN portable audio contract
// (include/terminal/audio.hpp). The frozen AudioFormat is the only format
// DTO; nothing here converts, scales or resamples: a format is what the
// device actually runs or the request is refused.

// Structural validity per the contract: integer containers 8/16/24/32 with
// valid bits within the container; float containers 32/64 with valid bits
// equal to the container; nonzero rate; 1..8 channels. Whether a DEVICE
// supports a well-formed format is a separate, truthful answer.
[[nodiscard]] constexpr bool well_formed(const modem_app::terminal::AudioFormat& format) noexcept
{
    using modem_app::terminal::AudioEncoding;

    if (format.sample_rate_hz == 0U || format.channels == 0U || format.channels > modem_app::terminal::audio_max_channels)
    {
        return false;
    }

    if (format.encoding == AudioEncoding::ieee_float)
    {
        return (format.container_bits == 32U || format.container_bits == 64U) && format.valid_bits == format.container_bits;
    }

    const bool container_ok = format.container_bits == 8U || format.container_bits == 16U || format.container_bits == 24U || format.container_bits == 32U;
    return container_ok && format.valid_bits != 0U && format.valid_bits <= format.container_bits;
}

[[nodiscard]] constexpr std::size_t bytes_per_frame(const modem_app::terminal::AudioFormat& format) noexcept
{
    return static_cast<std::size_t>(format.container_bits / 8U) * format.channels;
}

// The canonical channel order this backend publishes: mono, or front
// left/right. Other layouts are not relabeled; they are unsupported here.
[[nodiscard]] constexpr std::array<modem_app::terminal::AudioChannel, modem_app::terminal::audio_max_channels> canonical_channel_order(std::uint8_t channels) noexcept
{
    using modem_app::terminal::AudioChannel;
    std::array<AudioChannel, modem_app::terminal::audio_max_channels> order{};

    if (channels == 1U)
    {
        order[0] = AudioChannel::mono;
    }
    else if (channels == 2U)
    {
        order[0] = AudioChannel::front_left;
        order[1] = AudioChannel::front_right;
    }

    return order;
}

// A canonical little-endian signed/float format this backend can express.
[[nodiscard]] constexpr modem_app::terminal::AudioFormat canonical_format(std::uint32_t sample_rate_hz, modem_app::terminal::AudioEncoding encoding, std::uint8_t container_bits, std::uint8_t valid,
                                                                          std::uint8_t channels) noexcept
{
    modem_app::terminal::AudioFormat format{};
    format.sample_rate_hz = sample_rate_hz;
    format.encoding = encoding;
    format.byte_order = modem_app::terminal::AudioByteOrder::little_endian;
    format.container_bits = container_bits;
    format.valid_bits = valid;
    // Valid bits shorter than the container are left-justified, as the
    // Windows extensible wave format defines them.
    format.bit_alignment = valid < container_bits ? modem_app::terminal::AudioBitAlignment::most_significant : modem_app::terminal::AudioBitAlignment::least_significant;
    format.channels = channels;
    format.channel_order = canonical_channel_order(channels);
    return format;
}

// The shapes this backend family can express at all: little-endian signed
// PCM 16/16, 24-in-32 (left-justified), 32/32, or IEEE float 32/32, in the
// canonical channel order. Anything else is truthfully unsupported - never
// relabeled, never approximated.
[[nodiscard]] constexpr bool backend_expressible(const modem_app::terminal::AudioFormat& format) noexcept
{
    using modem_app::terminal::AudioEncoding;

    if (!well_formed(format) || format.byte_order != modem_app::terminal::AudioByteOrder::little_endian || format.channels > 2U || format.channel_order != canonical_channel_order(format.channels))
    {
        return false;
    }

    if (format.encoding == AudioEncoding::ieee_float)
    {
        return format.container_bits == 32U;
    }

    if (format.encoding != AudioEncoding::signed_pcm)
    {
        return false;
    }

    const bool pcm16 = format.container_bits == 16U && format.valid_bits == 16U;
    const bool pcm24 = format.container_bits == 32U && format.valid_bits == 24U && format.bit_alignment == modem_app::terminal::AudioBitAlignment::most_significant;
    const bool pcm32 = format.container_bits == 32U && format.valid_bits == 32U;
    return pcm16 || pcm24 || pcm32;
}

inline constexpr std::size_t audio_device_name_capacity = 64U;

// Device selection for open and capability tests, internal to the backend.
// The system default is an EXPLICIT choice; an unmatched name or stale index
// is refused, never silently replaced by the default. When expected_name is
// nonempty the device at native_index must still report exactly that name.
struct NativeAudioDeviceSelector
{
    bool use_default{true};
    std::uint32_t native_index{};
    std::array<char, audio_device_name_capacity> expected_name{};
};

// What the device is actually running after a successful open: the exact
// format plus the buffering granularity the backend actually obtained. The
// caller's request is never merged into this; it reports observed state.
struct NativeAudioActualState
{
    modem_app::terminal::AudioFormat format{};
    std::uint16_t frames_per_block{};
    // True only when this direction's level is a real device control the
    // backend can read and write. Driver-advertised volume support is not
    // proof of physical analog gain; it is reported as what it is.
    bool driver_level_control{};
};

// A measured meter: the largest absolute sample seen in the most recent
// block, normalized to the container's full scale, plus clipped samples at
// exactly full scale or beyond. Measurement only - the samples themselves
// are never modified.
struct NativeAudioMeter
{
    float peak_full_scale{};
    float rms_full_scale{};
    std::uint64_t clipped_samples{};
    std::uint64_t measured_blocks{};
    std::uint64_t end_frame{};
};

// Truthful counters for the exact path. Software scaling has no counter
// because the exact path has no software scaling.
struct NativeAudioStreamCounters
{
    std::uint64_t captured_blocks{};
    std::uint64_t played_blocks{};
    // Buffers the device returned after playing: the played-completion basis.
    std::uint64_t completed_playback_blocks{};
    std::uint32_t capture_overruns{};
    std::uint32_t output_underruns{};
    std::uint32_t device_errors{};
};

// Capture consumer. Called on the backend's worker thread once per block with
// the RAW interleaved bytes exactly as the device produced them, plus the
// running frame position. It must not block; a slow consumer costs counted
// overruns, never stalls or silent drops inside the backend.
class NativeAudioRawSink
{
public:
    // The software worker observed a nonempty device completion. Called
    // before the PCM ring handoff, whose lock can itself stall ingress.
    virtual void on_capture_completed(std::uint64_t /*completed_buffers*/) noexcept {}
    virtual void on_captured(std::span<const std::byte> interleaved, std::uint64_t first_frame, std::uint32_t frames) noexcept = 0;

protected:
    NativeAudioRawSink() = default;
    NativeAudioRawSink(const NativeAudioRawSink&) = default;
    NativeAudioRawSink& operator=(const NativeAudioRawSink&) = default;
    ~NativeAudioRawSink() = default;
};

// Playback producer. Fills RAW interleaved bytes in the device format; frames
// actually written are reported truthfully, and a short fill is a counted
// underrun padded with digital silence - never rescaled or stretched.
class NativeAudioRawSource
{
public:
    virtual void on_playback_completed() noexcept {}
    [[nodiscard]] virtual std::uint32_t fill_playback(std::span<std::byte> interleaved, std::uint64_t first_frame, std::uint32_t frames) noexcept = 0;

protected:
    NativeAudioRawSource() = default;
    NativeAudioRawSource(const NativeAudioRawSource&) = default;
    NativeAudioRawSource& operator=(const NativeAudioRawSource&) = default;
    ~NativeAudioRawSource() = default;
};

} // namespace modem_modules
