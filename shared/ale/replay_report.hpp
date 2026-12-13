/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/replay_input.hpp"

#include <filesystem>
#include <optional>
#include <string_view>

namespace modem_app
{

struct AleExpectedCall
{
    std::string_view origin{};
    std::string_view destination{};
};

struct AleReplaySummary
{
    AleReceiveEpoch epoch{};
    AleReplayPhase phase{};
    std::uint64_t processed_samples{};
    std::uint64_t total_samples{};
    std::uint32_t sample_rate_hz{};
    std::uint64_t observations{};
    std::uint64_t calls{};
    std::uint64_t dropped_observations{};
    std::optional<bool> comparison_match{};
    StatusCode error{StatusCode::ok};
};

// The replay owner collects one session before the UI can evict history rows.
// It retains the identity of the first call only. No PCM, raw words or orderwire
// are held. All methods are owner-only; each returned summary is a copy.
class AleReplayReport
{
public:
    void reset(AleReceiveEpoch epoch, std::uint64_t dropped_before_start) noexcept;
    void observe(const AleReceiveObservation& observation) noexcept;
    void update(const AleReplaySnapshot& playback, std::uint64_t cumulative_drops) noexcept;
    [[nodiscard]] Result<bool> compare(AleExpectedCall expected) noexcept;
    [[nodiscard]] AleReplaySummary snapshot() const noexcept { return mSummary; }

private:
    AleReplaySummary mSummary{};
    std::uint64_t mInitialDrops{};
    AleAddressText mFirstOrigin{};
    AleAddressText mFirstDestination{};
};

// Writes only copied status, counts and comparison result to the chosen path.
// Does not export identity, paths, raw samples, words or message contents.
[[nodiscard]] Status write_ale_replay_report(const std::filesystem::path& path, const AleReplaySummary& summary) noexcept;

} // namespace modem_app
