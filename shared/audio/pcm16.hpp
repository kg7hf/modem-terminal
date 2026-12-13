/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"

namespace modem_app::terminal
{

[[nodiscard]] constexpr std::int32_t pcm16_sample(std::byte low, std::byte high) noexcept
{
    const auto raw = std::to_integer<std::uint32_t>(low) | (std::to_integer<std::uint32_t>(high) << 8U);
    return static_cast<std::int32_t>(raw) - (raw >= 0x8000U ? 65536 : 0);
}

// The source owner calls this only on one validated complete PCM16 block.
[[nodiscard]] AudioMeter measure_pcm16(const AudioBlockInfo& block, std::span<const std::byte> bytes) noexcept;

} // namespace modem_app::terminal
