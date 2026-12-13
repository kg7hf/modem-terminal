/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "software_gain.hpp"

#include "pcm16.hpp"

namespace modem_app::terminal
{
namespace
{

constexpr std::size_t pcm16_bytes = 2U;

[[nodiscard]] constexpr bool signed_pcm16(const AudioFormat& format) noexcept
{
    return format.encoding == AudioEncoding::signed_pcm && format.container_bits == 16U && format.valid_bits == 16U && format.channels != 0U;
}

// sample * level / unity, rounded half away from zero. |sample| <= 32768 and
// level <= 10000, so the product fits in 32 bits and the result never exceeds
// the input's magnitude: attenuation cannot overflow or saturate.
[[nodiscard]] constexpr std::int32_t scaled(std::int32_t sample, std::uint32_t level) noexcept
{
    const auto factor = static_cast<std::int32_t>(level);
    const auto unity = static_cast<std::int32_t>(software_level_unity);
    const auto product = sample * factor;
    const auto half = unity / 2;
    return product >= 0 ? (product + half) / unity : (product - half) / unity;
}

static_assert(scaled(32767, software_level_unity) == 32767);
static_assert(scaled(-32768, software_level_unity) == -32768);
static_assert(scaled(1, 5000U) == 1 && scaled(-1, 5000U) == -1); // half rounds away from zero
static_assert(scaled(-32768, 5000U) == -16384);
static_assert(scaled(12345, software_level_mute) == 0);

} // namespace

ModuleStatus SoftwareGain::set_level(std::uint32_t level) noexcept
{
    if (level > software_level_unity)
    {
        return ModuleStatus::invalid;
    }
    mLevel = level;
    return ModuleStatus::ok;
}

ModuleStatus SoftwareGain::apply(const AudioFormat& format, std::span<std::byte> bytes) const noexcept
{
    if (!signed_pcm16(format) || bytes.size() % (pcm16_bytes * format.channels) != 0U)
    {
        return ModuleStatus::invalid;
    }
    if (unity())
    {
        return ModuleStatus::ok;
    }
    const std::size_t low = format.byte_order == AudioByteOrder::little_endian ? 0U : 1U;
    const std::size_t high = 1U - low;
    for (std::size_t offset = 0U; offset < bytes.size(); offset += pcm16_bytes)
    {
        const auto value = scaled(pcm16_sample(bytes[offset + low], bytes[offset + high]), mLevel);
        const auto pattern = static_cast<std::uint32_t>(value) & 0xFFFFU;
        bytes[offset + low] = static_cast<std::byte>(pattern & 0xFFU);
        bytes[offset + high] = static_cast<std::byte>(pattern >> 8U);
    }
    return ModuleStatus::ok;
}

ModuleStatus SoftwareGainStage::adjust(const AudioBlockInfo& block, std::span<std::byte> bytes) noexcept
{
    if (mLastSource == block.source && mLastFirstFrame == block.first_frame && mMeter)
    {
        return ModuleStatus::ok; // Already adjusted: a retry must not scale twice.
    }
    if (const auto applied = mGain.apply(block.format, bytes); applied != ModuleStatus::ok)
    {
        return applied;
    }
    mLastSource = block.source;
    mLastFirstFrame = block.first_frame;
    mMeter = measure_pcm16(block, bytes);
    ++mAdjustedBlocks;
    return ModuleStatus::ok;
}

void SoftwareGainStage::reset() noexcept
{
    mLastSource.reset();
    mLastFirstFrame = 0U;
    mMeter.reset();
}

} // namespace modem_app::terminal
