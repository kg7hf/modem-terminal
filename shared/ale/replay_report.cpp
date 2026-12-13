/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/replay_report.hpp"

#include "modem/m141/words/ale_address.hpp"
#include "platform/file_io.hpp"

#include <algorithm>
#include <string>

namespace modem_app
{

void AleReplayReport::reset(AleReceiveEpoch epoch, std::uint64_t dropped_before_start) noexcept
{
    mSummary = {.epoch = epoch};
    mInitialDrops = dropped_before_start;
    mFirstOrigin = {};
    mFirstDestination = {};
}

void AleReplayReport::observe(const AleReceiveObservation& observation) noexcept
{
    if (observation.epoch != mSummary.epoch || observation.source != AleSourceKind::replay || observation.origin != AleObservationOrigin::decoded)
    {
        return;
    }

    ++mSummary.observations;
    mSummary.comparison_match.reset();
    if (observation.kind == AleObservationKind::call && ++mSummary.calls == 1U)
    {
        mFirstOrigin = observation.origin_address;
        mFirstDestination = observation.destination_address;
    }
}

void AleReplayReport::update(const AleReplaySnapshot& playback, std::uint64_t cumulative_drops) noexcept
{
    mSummary.phase = playback.phase;
    mSummary.processed_samples = playback.processed_samples;
    mSummary.total_samples = playback.total_samples;
    mSummary.sample_rate_hz = playback.sample_rate_hz;
    mSummary.dropped_observations = cumulative_drops >= mInitialDrops ? cumulative_drops - mInitialDrops : cumulative_drops;
    mSummary.error = playback.error.code;
    if (mSummary.phase != AleReplayPhase::eof || mSummary.error != StatusCode::ok || mSummary.dropped_observations != 0U)
    {
        mSummary.comparison_match.reset();
    }
}

static bool valid_expected_address(std::string_view text) noexcept
{
    return !text.empty() && text.size() <= ale_max_address_characters && std::ranges::all_of(text, ::modem::m141::ale_is_basic38);
}

// 50K view: Compare one complete replay against a known individual call.
// Detailed view: A failed, unfinished or lossy replay cannot be a match.
// Compare copied identities only after all observations for the current
// session have been delivered to this collector.
// 5th-grade view: Finish reading the recording before checking who called whom.
Result<bool> AleReplayReport::compare(AleExpectedCall expected) noexcept
{
    mSummary.comparison_match.reset();
    if (!valid_expected_address(expected.origin) || !valid_expected_address(expected.destination))
    {
        return Status{StatusCode::invalid_argument, "Expected call needs valid ALE origin and destination addresses"};
    }

    if (mSummary.epoch.session == 0U || mSummary.phase != AleReplayPhase::eof || mSummary.error != StatusCode::ok || mSummary.dropped_observations != 0U || mSummary.total_samples == 0U ||
        mSummary.total_samples != mSummary.processed_samples)
    {
        return Status{StatusCode::unavailable, "Comparison needs a complete replay with zero dropped observations"};
    }

    const std::string_view origin{mFirstOrigin.begin(), std::ranges::find(mFirstOrigin, '\0')};
    const std::string_view destination{mFirstDestination.begin(), std::ranges::find(mFirstDestination, '\0')};
    mSummary.comparison_match = mSummary.calls == 1U && origin == expected.origin && destination == expected.destination;
    return *mSummary.comparison_match;
}

static std::string_view phase_name(AleReplayPhase phase) noexcept
{
    switch (phase)
    {
    case AleReplayPhase::no_file:
        return "no-file";
    case AleReplayPhase::ready:
        return "ready";
    case AleReplayPhase::running:
        return "running";
    case AleReplayPhase::paused:
        return "paused";
    case AleReplayPhase::eof:
        return "eof";
    case AleReplayPhase::faulted:
        return "failed";
    case AleReplayPhase::cancelled:
        return "cancelled";
    }
    return "unknown";
}

Status write_ale_replay_report(const std::filesystem::path& path, const AleReplaySummary& summary) noexcept
{
    if (summary.epoch.session == 0U)
    {
        return {StatusCode::unavailable, "No ALE replay has run"};
    }

    std::string text{"modem-ale-replay-report=1\n"};
    text += "source=replay\nterminal_revision=" MODEM_TERMINAL_GIT_REVISION "\ncore_revision=" MODEM_CORE_PACKAGE_REVISION "\nphase=";
    text += phase_name(summary.phase);
    text += "\nsession=" + std::to_string(summary.epoch.session);
    text += "\nconfiguration_generation=" + std::to_string(summary.epoch.generation);
    text += "\nsample_rate_hz=" + std::to_string(summary.sample_rate_hz);
    text += "\nprocessed_samples=" + std::to_string(summary.processed_samples);
    text += "\ntotal_samples=" + std::to_string(summary.total_samples);
    text += "\nobservations=" + std::to_string(summary.observations);
    text += "\ncalls=" + std::to_string(summary.calls);
    text += "\ndropped_observations=" + std::to_string(summary.dropped_observations);
    text += "\nerror_code=" + std::to_string(static_cast<unsigned int>(summary.error));
    text += "\ncomparison=";
    text += summary.comparison_match ? (*summary.comparison_match ? "match\n" : "mismatch\n") : "unavailable\n";
    return write_text_file_atomic(path, text);
}

} // namespace modem_app
