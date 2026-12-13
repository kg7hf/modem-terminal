/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "pcm16.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace modem_app::terminal
{

AudioMeter measure_pcm16(const AudioBlockInfo& block, std::span<const std::byte> bytes) noexcept
{
    constexpr double full_scale = 32768.0;
    const auto dbfs = [](double amplitude) noexcept
    {
        return amplitude == 0.0 ? -std::numeric_limits<double>::infinity() : 20.0 * std::log10(amplitude);
    };
    double peak{};
    double squares{};
    std::uint64_t clipped{};
    const auto low = block.format.byte_order == AudioByteOrder::little_endian ? 0U : 1U;
    const auto high = 1U - low;
    for (std::size_t offset = 0U; offset < bytes.size(); offset += 2U)
    {
        const auto sample = pcm16_sample(bytes[offset + low], bytes[offset + high]);
        const auto magnitude = std::abs(static_cast<double>(sample)) / full_scale;
        peak = std::max(peak, magnitude);
        squares += magnitude * magnitude;
        clipped += sample == -32768 || sample == 32767 ? 1U : 0U;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    return {block.source, block.first_frame + block.frames, static_cast<std::uint64_t>(stamp), dbfs(peak),
            dbfs(std::sqrt(squares / static_cast<double>(bytes.size() / 2U))), clipped};
}

} // namespace modem_app::terminal
