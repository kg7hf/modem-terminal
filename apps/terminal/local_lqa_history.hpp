/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/module.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace modem_app::terminal
{

// ============================================================================
// Local LQA history: what OUR receiver measured about each heard peer on each
// confirmed frequency, from already decoded observations. This is a bounded
// in-memory model only - no files, threads, Qt, radio, audio or network, and
// no new protocol or RF algorithm. Everything in it is LOCAL RX truth: the
// modem's own vote figure in its native range, never a peer's reported RX,
// never an SNR/SINAD we did not measure, never a calibrated BER percentage,
// and never an automatic channel ranking or call decision.
// ============================================================================

inline constexpr std::size_t local_lqa_history_capacity = 128U;

// A heard peer on a CONFIRMED observation frequency. Replay and guessed
// frequencies never form a key, so the history is live reception only.
struct LocalLqaKey
{
    std::array<char, 16U> peer{};
    std::uint64_t frequency_hz{};
    friend bool operator==(const LocalLqaKey&, const LocalLqaKey&) = default;
};

// The latest LOCAL measurement for one key, plus how many distinct receptions
// were recorded. The vote figure stays in the producer's native range
// (mean non-unanimous votes of 48 per accepted word, over word_count words).
struct LocalLqaEntry
{
    LocalLqaKey key{};
    std::size_t mean_vote_disagreements{};
    std::size_t word_count{};
    std::uint64_t reception_count{};
    // The observation PUBLICATION time (UTC), not a first-RF-sample claim.
    std::int64_t last_observed_utc_ms{};
    // Where that time came from; replaced together with it, never on its own.
    AleRxUtcBasis last_utc_basis{AleRxUtcBasis::unspecified};
    // The dedup identity of the latest recorded observation: a repeated poll
    // delivery of the same observation never inflates reception_count.
    SessionStamp last_session{};
    std::uint64_t last_sequence{};
    std::optional<AleEstimatedSnr> estimated_snr{};
};

// Why one observation was or was not recorded; the first failed rule names
// itself, and an excluded observation leaves no placeholder behind.
enum class LocalLqaAdmission : std::uint8_t
{
    recorded,
    duplicate,             // the last admitted observation, delivered again
    stale,                 // at or below the active producer's admitted watermark
    invalid_identity,      // session, generation or sequence is zero: not a real reception
    inactive_producer,     // not from the host-activated live producer (or none is active)
    replay_excluded,       // a file source is not live LQA history
    incomplete,            // no whole, unbroken, untruncated frame with a complete origin
    unconfirmed_frequency, // no confirmed positive frequency / no real capture tag
    missing_time,          // no recorded observation publication UTC
    missing_quality        // no actual local measurement in the producer's 0..48 range
};

// A value copy for a view: entries in no promised order, plus the audit
// counters (evictions of oldest entries at capacity, and rejected non-
// recorded admissions). Nothing references the live model.
struct LocalLqaHistorySnapshot
{
    std::vector<LocalLqaEntry> entries{};
    std::uint64_t evictions{};
    std::uint64_t rejected{};
};

class LocalLqaHistory
{
public:
    // The host activates the ONE live producer, explicitly, when the actual
    // live ALE source changes; the model never auto-activates from a passing
    // observation. Visible history is retained across producers. A NEW
    // producer starts its sequences fresh; re-beginning the SAME producer
    // keeps the admitted watermark, so a polling restart cannot re-count old
    // observations.
    void begin_session(SessionStamp producer) noexcept;

    // Judges one copied public observation. Only the active producer is
    // admitted, and its sequence must exceed the ONE global admitted
    // watermark - a rule independent of entries and eviction, so a replayed
    // old observation can never count again, with no unbounded identity
    // history. Work and storage are bounded by the capacity: a NEW key at
    // 128 entries evicts the entry with the OLDEST last observation time,
    // audited.
    [[nodiscard]] LocalLqaAdmission admit(const AleRxObservation& observation);

    [[nodiscard]] LocalLqaHistorySnapshot snapshot() const;

    // Forgetting is explicit, never a side effect: entries, counters, the
    // active producer and its watermark all clear; the host activates again.
    void reset() noexcept;

private:
    std::vector<LocalLqaEntry> mEntries{};
    std::optional<SessionStamp> mActiveProducer{};
    std::uint64_t mAdmittedWatermark{};
    std::uint64_t mEvictions{};
    std::uint64_t mRejected{};
};

} // namespace modem_app::terminal
