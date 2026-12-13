/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace modem_modules::wav
{

// Pure WAV header construction for the Recording provider: raw samples,
// rate, valid bits and channels are PRESERVED exactly - nothing here converts
// or resamples - and every unimplemented combination is refused clearly.
//
// Classic fmt (tag 1 integer PCM / tag 3 IEEE float) carries full-container
// little-endian samples in one or two channels. Anything with padding bits
// (valid < container, which WAV defines as MSB-justified) or more than two
// channels uses WAVE_FORMAT_EXTENSIBLE with the valid-bits field and a
// direct channel mask. Non-PCM and extensible files carry the spec's fact
// chunk. Sizes are 32-bit in RIFF: a recording reaching that limit faults
// rather than wrapping.

inline constexpr std::size_t header_capacity = 80U;

struct HeaderLayout
{
    std::array<std::byte, header_capacity> bytes{};
    std::size_t size{};
    // Finalize patches these offsets with the observed totals.
    std::size_t riff_size_offset{};
    std::size_t fact_frames_offset{}; // zero when no fact chunk exists
    std::size_t data_size_offset{};
};

// The truthful channel mask for a format, or no value when the declared
// order cannot be said exactly in WAV terms. All-unspecified channels get
// mask 0, which WAV defines as unpositioned - truthful, never a guess. A
// fully specified order maps each channel to its speaker bit with no
// duplicates. A mixed or unmappable order is refused; samples are NEVER
// reordered to fit a mask.
[[nodiscard]] constexpr std::optional<std::uint32_t> channel_mask(const modem_app::terminal::AudioFormat& format) noexcept
{
    using modem_app::terminal::AudioChannel;

    bool all_unspecified = true;

    for (std::uint8_t channel = 0U; channel < format.channels; ++channel)
    {
        if (format.channel_order[channel] != AudioChannel::unspecified)
        {
            all_unspecified = false;
        }
    }

    if (all_unspecified)
    {
        return 0U; // WAV's "no speaker assignment", stated truthfully
    }

    // WAV's mask DENOTES the data order: channels appear in ascending
    // speaker-bit order. A specified layout must therefore be strictly
    // ascending; anything else would need reordering, which never happens.
    std::uint32_t mask = 0U;
    std::uint32_t previous = 0U;

    for (std::uint8_t channel = 0U; channel < format.channels; ++channel)
    {
        std::uint32_t bit = 0U;

        switch (format.channel_order[channel])
        {
        case AudioChannel::mono:
        case AudioChannel::front_center:
            bit = 0x4U;
            break;
        case AudioChannel::front_left:
            bit = 0x1U;
            break;
        case AudioChannel::front_right:
            bit = 0x2U;
            break;
        case AudioChannel::low_frequency:
            bit = 0x8U;
            break;
        case AudioChannel::back_left:
            bit = 0x10U;
            break;
        case AudioChannel::back_right:
            bit = 0x20U;
            break;
        case AudioChannel::side_left:
            bit = 0x200U;
            break;
        case AudioChannel::side_right:
            bit = 0x400U;
            break;
        case AudioChannel::unspecified:
            bit = 0U; // mixed specified/unspecified cannot be said truthfully
            break;
        }

        if (bit == 0U || (mask & bit) != 0U || bit <= previous)
        {
            return std::nullopt; // unmappable, mixed, duplicate or nonascending
        }

        mask |= bit;
        previous = bit;
    }

    return mask;
}

// Classic fmt carries exactly its own convention and nothing else: one
// mono/center channel, or front left then front right. Everything different
// - including explicitly unpositioned channels - speaks through extensible.
[[nodiscard]] constexpr bool classic_convention(const modem_app::terminal::AudioFormat& format) noexcept
{
    using modem_app::terminal::AudioChannel;

    if (format.channels == 1U)
    {
        return format.channel_order[0] == AudioChannel::mono || format.channel_order[0] == AudioChannel::front_center;
    }

    if (format.channels == 2U)
    {
        return format.channel_order[0] == AudioChannel::front_left && format.channel_order[1] == AudioChannel::front_right;
    }

    return false;
}

// The representations this writer implements EXACTLY. Everything else is a
// clear refusal, never an approximation: little-endian only (WAV is LE),
// signed integer PCM 16/16, 24/24, 32/32 and MSB-justified 24-in-32, IEEE
// float 32 and 64, one to eight channels in an order WAV can state.
[[nodiscard]] constexpr bool writable(const modem_app::terminal::AudioFormat& format) noexcept
{
    using modem_app::terminal::AudioBitAlignment;
    using modem_app::terminal::AudioByteOrder;
    using modem_app::terminal::AudioEncoding;

    if (format.sample_rate_hz == 0U || format.channels == 0U || format.channels > modem_app::terminal::audio_max_channels || format.byte_order != AudioByteOrder::little_endian ||
        !channel_mask(format).has_value())
    {
        return false;
    }

    if (format.encoding == AudioEncoding::ieee_float)
    {
        return (format.container_bits == 32U || format.container_bits == 64U) && format.valid_bits == format.container_bits;
    }

    if (format.encoding != AudioEncoding::signed_pcm)
    {
        return false; // unsigned/offset-binary PCM is not implemented
    }

    const bool full = (format.container_bits == 16U || format.container_bits == 24U || format.container_bits == 32U) && format.valid_bits == format.container_bits;
    // WAV defines padded samples as MSB-justified; an LSB-justified request
    // cannot be preserved and is refused.
    const bool padded = format.container_bits == 32U && format.valid_bits == 24U && format.bit_alignment == AudioBitAlignment::most_significant;
    return full || padded;
}

[[nodiscard]] constexpr std::size_t bytes_per_frame(const modem_app::terminal::AudioFormat& format) noexcept
{
    return static_cast<std::size_t>(format.container_bits / 8U) * format.channels;
}

// Extensible is required whenever classic fmt cannot say it exactly: padded
// samples, and any declared assignment outside the classic mono/stereo
// convention - an unpositioned layout gets the truthful extensible mask 0
// rather than classic's implied convention.
[[nodiscard]] constexpr bool needs_extensible(const modem_app::terminal::AudioFormat& format) noexcept
{
    return format.valid_bits != format.container_bits || !classic_convention(format);
}

// Builds the complete header for a file whose data size is not yet known
// (both totals start at zero; finalize patches them). The layout is fully
// deterministic from the format alone.
[[nodiscard]] inline HeaderLayout build_header(const modem_app::terminal::AudioFormat& format) noexcept
{
    using modem_app::terminal::AudioEncoding;

    HeaderLayout layout{};
    std::size_t at = 0U;

    const auto put_bytes = [&](const char* text, std::size_t count) noexcept
    {
        for (std::size_t index = 0U; index < count; ++index)
        {
            layout.bytes[at++] = static_cast<std::byte>(text[index]);
        }
    };
    const auto put_u16 = [&](std::uint16_t value) noexcept
    {
        layout.bytes[at++] = static_cast<std::byte>(value & 0xFFU);
        layout.bytes[at++] = static_cast<std::byte>(value >> 8U);
    };
    const auto put_u32 = [&](std::uint32_t value) noexcept
    {
        for (unsigned byte = 0U; byte < 4U; ++byte)
        {
            layout.bytes[at++] = static_cast<std::byte>((value >> (byte * 8U)) & 0xFFU);
        }
    };

    const bool extensible = needs_extensible(format);
    const bool integer = format.encoding == AudioEncoding::signed_pcm;
    const bool fact = extensible || !integer; // non-PCM and extensible carry fact
    const std::uint16_t fmt_size = extensible ? 40U : 16U;
    const auto frame_bytes = static_cast<std::uint32_t>(bytes_per_frame(format));

    put_bytes("RIFF", 4U);
    layout.riff_size_offset = at;
    put_u32(0U);
    put_bytes("WAVE", 4U);

    put_bytes("fmt ", 4U);
    put_u32(fmt_size);
    put_u16(extensible ? 0xFFFEU : (integer ? 0x0001U : 0x0003U));
    put_u16(format.channels);
    put_u32(format.sample_rate_hz);
    put_u32(format.sample_rate_hz * frame_bytes);
    put_u16(static_cast<std::uint16_t>(frame_bytes));
    put_u16(format.container_bits);

    if (extensible)
    {
        put_u16(22U);                               // cbSize
        put_u16(format.valid_bits);                 // MSB-justified valid bits
        put_u32(channel_mask(format).value_or(0U)); // the declared order, never a synthesized guess
        // KSDATAFORMAT_SUBTYPE_PCM / _IEEE_FLOAT
        put_u32(integer ? 0x00000001U : 0x00000003U);
        put_u16(0x0000U);
        put_u16(0x0010U);
        put_bytes("\x80\x00\x00\xaa\x00\x38\x9b\x71", 8U);
    }

    if (fact)
    {
        put_bytes("fact", 4U);
        put_u32(4U);
        layout.fact_frames_offset = at;
        put_u32(0U);
    }

    put_bytes("data", 4U);
    layout.data_size_offset = at;
    put_u32(0U);

    layout.size = at;
    return layout;
}

// RIFF chunks are even-aligned: an odd data length carries one zero pad byte
// AFTER the data, excluded from the data chunk size but included in the RIFF
// size and the file length.
[[nodiscard]] constexpr std::uint64_t data_pad_bytes(std::uint64_t data_bytes) noexcept
{
    return data_bytes & 1U;
}

// The RIFF chunk size for a finalized file: everything after "RIFF" + size,
// including the data chunk's pad byte when the data length is odd.
[[nodiscard]] constexpr std::uint32_t riff_size(std::size_t header_size, std::uint64_t data_bytes) noexcept
{
    return static_cast<std::uint32_t>(header_size - 8U + data_bytes + data_pad_bytes(data_bytes));
}

// RIFF sizes are 32-bit: the largest data payload a header of this size can
// declare without wrapping, leaving room for the possible pad byte.
[[nodiscard]] constexpr std::uint64_t data_byte_limit(std::size_t header_size) noexcept
{
    return 0xFFFFFFFFU - (header_size - 8U) - 1U;
}

} // namespace modem_modules::wav
