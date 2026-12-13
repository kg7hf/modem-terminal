/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"
#include "terminal/status.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace modem_app::terminal
{

// The operator's software level, as a linear integer: 0 mutes, 10000 passes the
// samples through unchanged, and anything between scales them down. There is
// no boost, so a level can never add clipping. It changes only the copy a
// consumer owns; the sound card's own level is never touched.
inline constexpr std::uint32_t software_level_mute = 0U;
inline constexpr std::uint32_t software_level_unity = 10000U;

class SoftwareGain
{
public:
    // Refuses a level above unity and keeps the current one.
    [[nodiscard]] ModuleStatus set_level(std::uint32_t level) noexcept;
    [[nodiscard]] std::uint32_t level() const noexcept { return mLevel; }
    [[nodiscard]] bool unity() const noexcept { return mLevel == software_level_unity; }

    // Scales signed 16-bit PCM in place, every interleaved channel alike:
    // sample * level / 10000, rounded half away from zero, in integers only so
    // every platform produces the same bytes. At unity the bytes are not
    // touched. Refuses any other format, or a byte count that is not whole
    // samples, without changing anything.
    [[nodiscard]] ModuleStatus apply(const AudioFormat& format, std::span<std::byte> bytes) const noexcept;

private:
    std::uint32_t mLevel{software_level_unity};
};

// The level applied to a consumer's private copy, one taken block at a time,
// with the meter of what that consumer actually receives. A block is adjusted
// once: adjusting the same block again (same source and first frame), as a
// retried submit would, changes nothing.
class SoftwareGainStage
{
public:
    [[nodiscard]] ModuleStatus set_level(std::uint32_t level) noexcept { return mGain.set_level(level); }
    [[nodiscard]] std::uint32_t level() const noexcept { return mGain.level(); }
    [[nodiscard]] ModuleStatus adjust(const AudioBlockInfo& block, std::span<std::byte> bytes) noexcept;
    // The adjusted level of the last block, after the gain; empty before the first.
    [[nodiscard]] const std::optional<AudioMeter>& meter() const noexcept { return mMeter; }
    [[nodiscard]] std::uint64_t adjusted_blocks() const noexcept { return mAdjustedBlocks; }
    // Forgets the last block and its meter; the level is kept.
    void reset() noexcept;

private:
    SoftwareGain mGain{};
    std::optional<AudioSourceStamp> mLastSource{};
    std::uint64_t mLastFirstFrame{};
    std::optional<AudioMeter> mMeter{};
    std::uint64_t mAdjustedBlocks{};
};

} // namespace modem_app::terminal
