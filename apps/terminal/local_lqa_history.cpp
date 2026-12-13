/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "local_lqa_history.hpp"

#include <algorithm>

namespace modem_app::terminal
{
namespace
{

// The heard origin, bounded by its own fixed array.
[[nodiscard]] bool complete_origin(const AleRxObservation& observation) noexcept
{
    const auto& origin = observation.origin_address;
    const bool named = origin.front() != '\0' && origin.back() == '\0'; // non-empty AND terminated
    const bool whole_kind = observation.kind == AleRxObservationKind::sounding || observation.kind == AleRxObservationKind::call;
    const auto& frame = observation.frame;
    return whole_kind && named && frame && frame->origin_complete && !frame->truncated && !frame->chain_broken;
}

[[nodiscard]] LocalLqaKey key_of(const AleRxObservation& observation) noexcept
{
    LocalLqaKey key;
    key.peer = observation.origin_address;
    key.frequency_hz = observation.confirmed_frequency_hz.value_or(0U);
    return key;
}

} // namespace

void LocalLqaHistory::begin_session(SessionStamp producer) noexcept
{
    // Re-beginning the SAME producer keeps the watermark: a polling restart
    // never re-counts what was already admitted. A new producer starts its
    // sequences fresh. Visible history stays either way.
    if (!mActiveProducer || !(*mActiveProducer == producer))
    {
        mActiveProducer = producer;
        mAdmittedWatermark = 0U;
    }
}

LocalLqaAdmission LocalLqaHistory::admit(const AleRxObservation& observation)
{
    // The first failed rule names itself; an excluded observation leaves no
    // placeholder and no key behind.
    const auto reject = [this](LocalLqaAdmission why)
    {
        ++mRejected;
        return why;
    };
    if (observation.session.session == 0U || observation.session.generation == 0U || observation.sequence == 0U)
    {
        return reject(LocalLqaAdmission::invalid_identity);
    }
    if (!mActiveProducer || !(*mActiveProducer == observation.session))
    {
        // Only the producer the host activated counts; a late observation
        // from a replaced source, or anything before activation, never
        // enters the live history. Nothing auto-activates.
        return reject(LocalLqaAdmission::inactive_producer);
    }
    if (observation.source_kind != AudioSourceKind::device)
    {
        return reject(LocalLqaAdmission::replay_excluded);
    }
    if (!complete_origin(observation))
    {
        return reject(LocalLqaAdmission::incomplete);
    }
    if (!observation.confirmed_frequency_hz || *observation.confirmed_frequency_hz == 0U || observation.capture_tag == 0U)
    {
        // No guessed current-radio snapshot ever stands in for the real one.
        return reject(LocalLqaAdmission::unconfirmed_frequency);
    }
    if (!observation.observed_utc_unix_milliseconds)
    {
        return reject(LocalLqaAdmission::missing_time);
    }
    const auto& frame = *observation.frame;
    if (!frame.local_quality || frame.local_quality->word_count == 0U || frame.local_quality->mean_vote_disagreements > 48U)
    {
        // Absent, empty, or outside the producer's 0..48 native range: there
        // is no actual measurement to keep.
        return reject(LocalLqaAdmission::missing_quality);
    }

    // ONE global watermark for the active producer, independent of entries
    // and eviction: within a session the module's sequence only grows, so an
    // equal one is the same observation delivered by another poll and a
    // smaller one is an older, already-counted observation replayed. Neither
    // can inflate any count, even after its entry was evicted, and no
    // unbounded identity history is kept.
    if (observation.sequence == mAdmittedWatermark)
    {
        return reject(LocalLqaAdmission::duplicate);
    }
    if (observation.sequence < mAdmittedWatermark)
    {
        return reject(LocalLqaAdmission::stale);
    }

    const auto key = key_of(observation);
    const auto found = std::ranges::find(mEntries, key, &LocalLqaEntry::key);

    mAdmittedWatermark = observation.sequence;
    const auto utc = *observation.observed_utc_unix_milliseconds;
    if (found != mEntries.end())
    {
        // A distinct reception of a known key: count it, and keep the LATEST
        // measurement by observation time (an out-of-order older delivery
        // never overwrites a newer measurement).
        ++found->reception_count;
        found->last_session = observation.session;
        found->last_sequence = observation.sequence;
        if (utc >= found->last_observed_utc_ms)
        {
            found->mean_vote_disagreements = frame.local_quality->mean_vote_disagreements;
            found->word_count = frame.local_quality->word_count;
            found->last_observed_utc_ms = utc;
            found->last_utc_basis = observation.utc_basis;
            found->estimated_snr = frame.estimated_snr;
        }
        return LocalLqaAdmission::recorded;
    }

    if (mEntries.size() >= local_lqa_history_capacity)
    {
        // Auditable eviction: the key with the OLDEST last observation goes.
        const auto oldest = std::ranges::min_element(mEntries, {}, &LocalLqaEntry::last_observed_utc_ms);
        mEntries.erase(oldest);
        ++mEvictions;
    }
    LocalLqaEntry entry;
    entry.key = key;
    entry.mean_vote_disagreements = frame.local_quality->mean_vote_disagreements;
    entry.word_count = frame.local_quality->word_count;
    entry.reception_count = 1U;
    entry.last_observed_utc_ms = utc;
    entry.last_utc_basis = observation.utc_basis;
    entry.last_session = observation.session;
    entry.last_sequence = observation.sequence;
    entry.estimated_snr = frame.estimated_snr;
    mEntries.push_back(entry);
    return LocalLqaAdmission::recorded;
}

LocalLqaHistorySnapshot LocalLqaHistory::snapshot() const
{
    return {mEntries, mEvictions, mRejected};
}

void LocalLqaHistory::reset() noexcept
{
    mEntries.clear();
    mActiveProducer.reset();
    mAdmittedWatermark = 0U;
    mEvictions = 0U;
    mRejected = 0U;
}

} // namespace modem_app::terminal
