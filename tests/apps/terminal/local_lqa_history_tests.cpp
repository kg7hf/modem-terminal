/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Local LQA history: a bounded host model over already decoded observations.
// Realistic receptions only - two peers on two channels, a later and an
// out-of-order measurement, a duplicate poll delivery, the explicit
// exclusions, and capacity - never a large cross product. No files, threads,
// Qt, radio, audio or network anywhere.
#include "local_lqa_history.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string_view>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

template <std::size_t N> void set_text(std::array<char, N>& field, std::string_view text)
{
    field = {};
    std::ranges::copy(text.substr(0, N), field.begin());
}

AleRxObservation heard(std::string_view peer, std::uint64_t hertz, std::uint64_t sequence, std::int64_t utc_ms,
                       std::size_t votes, std::size_t words)
{
    AleRxObservation observation;
    observation.session = {7U, 2U};
    observation.kind = AleRxObservationKind::sounding;
    observation.source_kind = AudioSourceKind::device;
    observation.sequence = sequence;
    set_text(observation.origin_address, peer);
    set_text(observation.own_address, "KG7HF");
    observation.confirmed_frequency_hz = hertz;
    observation.capture_tag = 0xC0FFEEU;
    observation.observed_utc_unix_milliseconds = utc_ms;
    ::modem_app::AleReceivedFrameDetails frame;
    frame.conclusion = ::modem_app::AleConclusion::twas;
    frame.origin_complete = true;
    frame.destination_complete = true;
    frame.local_quality = ::modem_app::AleLocalQuality{votes, words};
    observation.frame = frame;
    return observation;
}

const LocalLqaEntry* entry_for(const LocalLqaHistorySnapshot& snapshot, std::string_view peer, std::uint64_t hertz)
{
    LocalLqaKey key;
    set_text(key.peer, peer);
    key.frequency_hz = hertz;
    const auto found = std::ranges::find(snapshot.entries, key, &LocalLqaEntry::key);
    return found == snapshot.entries.end() ? nullptr : &*found;
}

TEST_CASE("peers and channels are separate keys with the latest local measurement", "[standalone-terminal][standalone-f32]")
{
    LocalLqaHistory history;
    // Nothing is admitted before the host activates the live producer.
    CHECK(history.admit(heard("N5PWU", 21096000U, 1U, 1000U, 4U, 3U)) == LocalLqaAdmission::inactive_producer);
    history.begin_session({7U, 2U});
    CHECK(history.admit(heard("N5PWU", 21096000U, 1U, 1000U, 4U, 3U)) == LocalLqaAdmission::recorded);
    CHECK(history.admit(heard("OM1", 21096000U, 2U, 2000U, 9U, 2U)) == LocalLqaAdmission::recorded);
    CHECK(history.admit(heard("N5PWU", 7102000U, 3U, 3000U, 12U, 1U)) == LocalLqaAdmission::recorded);
    // A later reception of the same peer+channel updates the measurement and
    // counts the reception.
    auto estimated = heard("N5PWU", 21096000U, 4U, 4000U, 6U, 5U);
    estimated.utc_basis = AleRxUtcBasis::pc_receipt;
    estimated.frame->estimated_snr = ::modem_app::AleEstimatedSnr{-3.2, 86U, 32U};
    CHECK(history.admit(estimated) == LocalLqaAdmission::recorded);

    const auto snapshot = history.snapshot();
    CHECK(snapshot.entries.size() == 3U);
    CHECK(snapshot.evictions == 0U);
    CHECK(snapshot.rejected == 1U); // only the pre-activation attempt
    const auto* fifteen = entry_for(snapshot, "N5PWU", 21096000U);
    REQUIRE(fifteen != nullptr);
    CHECK(fifteen->mean_vote_disagreements == 6U);
    CHECK(fifteen->word_count == 5U);
    CHECK(fifteen->reception_count == 2U);
    CHECK(fifteen->last_observed_utc_ms == 4000);
    CHECK(fifteen->last_utc_basis == AleRxUtcBasis::pc_receipt); // replaced with the time
    const auto* first_seen = entry_for(snapshot, "OM1", 21096000U);
    REQUIRE(first_seen != nullptr);
    CHECK(first_seen->last_utc_basis == AleRxUtcBasis::unspecified); // a new entry takes its own
    const auto* forty = entry_for(snapshot, "N5PWU", 7102000U);
    REQUIRE(forty != nullptr);
    CHECK(forty->reception_count == 1U);
    CHECK(forty->mean_vote_disagreements == 12U);

    // An out-of-order OLDER delivery still counts as a reception but never
    // overwrites the newer measurement.
    auto older = heard("N5PWU", 21096000U, 5U, 3500U, 30U, 1U);
    older.utc_basis = AleRxUtcBasis::event_utc;
    CHECK(history.admit(older) == LocalLqaAdmission::recorded);
    const auto after = history.snapshot();
    const auto* kept = entry_for(after, "N5PWU", 21096000U);
    REQUIRE(kept != nullptr);
    CHECK(kept->last_utc_basis == AleRxUtcBasis::pc_receipt); // the older one does not touch it
    CHECK(kept->reception_count == 3U);
    CHECK(kept->mean_vote_disagreements == 6U);
    CHECK(kept->last_observed_utc_ms == 4000);
    REQUIRE(kept->estimated_snr);
    CHECK(kept->estimated_snr->db == -3.2);

    // The next newer unmeasured frame cannot inherit the previous estimate.
    CHECK(history.admit(heard("N5PWU", 21096000U, 6U, 4500U, 8U, 5U)) == LocalLqaAdmission::recorded);
    const auto latest = history.snapshot();
    const auto* unmeasured = entry_for(latest, "N5PWU", 21096000U);
    REQUIRE(unmeasured != nullptr);
    CHECK_FALSE(unmeasured->estimated_snr.has_value());
}

TEST_CASE("repeated or replayed deliveries never inflate the count", "[standalone-terminal][standalone-f32]")
{
    LocalLqaHistory history;
    history.begin_session({7U, 2U});
    const auto ten = heard("N5PWU", 21096000U, 10U, 1000U, 4U, 3U);
    CHECK(history.admit(ten) == LocalLqaAdmission::recorded);
    CHECK(history.admit(ten) == LocalLqaAdmission::duplicate);
    CHECK(history.admit(ten) == LocalLqaAdmission::duplicate);
    // 10 -> 11 -> 10: after a newer observation, replaying the older,
    // already-counted one is STALE, not another reception.
    CHECK(history.admit(heard("N5PWU", 21096000U, 11U, 2000U, 6U, 2U)) == LocalLqaAdmission::recorded);
    CHECK(history.admit(ten) == LocalLqaAdmission::stale);
    const auto snapshot = history.snapshot();
    REQUIRE(snapshot.entries.size() == 1U);
    CHECK(snapshot.entries.front().reception_count == 2U);
    CHECK(snapshot.entries.front().mean_vote_disagreements == 6U);
    CHECK(snapshot.rejected == 3U);

    // Re-beginning the SAME producer keeps the watermark: a polling restart
    // cannot re-count the already-admitted observation.
    history.begin_session({7U, 2U});
    CHECK(history.admit(ten) == LocalLqaAdmission::stale);

    // A NEW producer is ignored until the host activates it; once activated
    // its fresh sequence numbering records legitimately.
    auto new_session = heard("N5PWU", 21096000U, 10U, 3000U, 2U, 1U);
    new_session.session = {8U, 1U};
    CHECK(history.admit(new_session) == LocalLqaAdmission::inactive_producer);
    history.begin_session({8U, 1U});
    CHECK(history.admit(new_session) == LocalLqaAdmission::recorded);
    CHECK(history.snapshot().entries.front().reception_count == 3U);
    // And the replaced producer's late observation never counts again.
    CHECK(history.admit(ten) == LocalLqaAdmission::inactive_producer);
}

TEST_CASE("exclusions are explicit and leave nothing behind", "[standalone-terminal][standalone-f32]")
{
    LocalLqaHistory history;
    history.begin_session({7U, 2U});

    auto replay = heard("N5PWU", 21096000U, 1U, 1000U, 4U, 3U);
    replay.source_kind = AudioSourceKind::file;
    CHECK(history.admit(replay) == LocalLqaAdmission::replay_excluded);

    auto unmeasured = heard("N5PWU", 21096000U, 2U, 2000U, 0U, 0U);
    unmeasured.frame->local_quality.reset();
    CHECK(history.admit(unmeasured) == LocalLqaAdmission::missing_quality);
    auto no_words = heard("N5PWU", 21096000U, 3U, 3000U, 4U, 0U);
    CHECK(history.admit(no_words) == LocalLqaAdmission::missing_quality);

    auto unconfirmed = heard("N5PWU", 21096000U, 4U, 4000U, 4U, 3U);
    unconfirmed.confirmed_frequency_hz.reset();
    CHECK(history.admit(unconfirmed) == LocalLqaAdmission::unconfirmed_frequency);
    auto untagged = heard("N5PWU", 21096000U, 5U, 5000U, 4U, 3U);
    untagged.capture_tag = 0U;
    CHECK(history.admit(untagged) == LocalLqaAdmission::unconfirmed_frequency);

    auto untimed = heard("N5PWU", 21096000U, 6U, 6000U, 4U, 3U);
    untimed.observed_utc_unix_milliseconds.reset();
    CHECK(history.admit(untimed) == LocalLqaAdmission::missing_time);

    auto partial = heard("N5PWU", 21096000U, 7U, 7000U, 4U, 3U);
    partial.kind = AleRxObservationKind::partial_frame;
    CHECK(history.admit(partial) == LocalLqaAdmission::incomplete);
    auto mid_chain = heard("N5PWU", 21096000U, 8U, 8000U, 4U, 3U);
    mid_chain.frame->origin_complete = false;
    CHECK(history.admit(mid_chain) == LocalLqaAdmission::incomplete);
    auto broken = heard("N5PWU", 21096000U, 10U, 10000U, 4U, 3U);
    broken.frame->chain_broken = true;
    CHECK(history.admit(broken) == LocalLqaAdmission::incomplete);
    auto unterminated = heard("N5PWU", 21096000U, 11U, 11000U, 4U, 3U);
    unterminated.origin_address.fill('A');
    CHECK(history.admit(unterminated) == LocalLqaAdmission::incomplete);

    // Quality outside the producer's native 0..48 range is not a measurement.
    auto out_of_range = heard("N5PWU", 21096000U, 12U, 12000U, 49U, 3U);
    CHECK(history.admit(out_of_range) == LocalLqaAdmission::missing_quality);

    // A zero session, generation or sequence is not a real reception.
    auto no_session = heard("N5PWU", 21096000U, 13U, 13000U, 4U, 3U);
    no_session.session.session = 0U;
    CHECK(history.admit(no_session) == LocalLqaAdmission::invalid_identity);
    auto no_generation = heard("N5PWU", 21096000U, 14U, 14000U, 4U, 3U);
    no_generation.session.generation = 0U;
    CHECK(history.admit(no_generation) == LocalLqaAdmission::invalid_identity);
    auto no_sequence = heard("N5PWU", 21096000U, 0U, 15000U, 4U, 3U);
    CHECK(history.admit(no_sequence) == LocalLqaAdmission::invalid_identity);

    const auto snapshot = history.snapshot();
    CHECK(snapshot.entries.empty());
    CHECK(snapshot.rejected == 14U);

    // reset() is the only way to forget, and it forgets everything.
    CHECK(history.admit(heard("N5PWU", 21096000U, 9U, 9000U, 4U, 3U)) == LocalLqaAdmission::recorded);
    history.reset();
    const auto cleared = history.snapshot();
    CHECK(cleared.entries.empty());
    CHECK(cleared.rejected == 0U);
    CHECK(cleared.evictions == 0U);
}

TEST_CASE("capacity evicts the oldest key, audited", "[standalone-terminal][standalone-f32]")
{
    LocalLqaHistory history;
    history.begin_session({7U, 2U});
    // 128 distinct peers; the first one heard is the oldest.
    for (std::size_t index = 0U; index < local_lqa_history_capacity; ++index)
    {
        const auto peer = "P" + std::to_string(index);
        REQUIRE(history.admit(heard(peer, 14109000U, 100U + index, 1000 + static_cast<std::int64_t>(index), 4U, 3U)) ==
                LocalLqaAdmission::recorded);
    }
    CHECK(history.snapshot().entries.size() == local_lqa_history_capacity);

    // One more NEW key: the oldest (P0) is evicted and the eviction counted.
    CHECK(history.admit(heard("FRESH", 14109000U, 999U, 999000, 4U, 3U)) == LocalLqaAdmission::recorded);
    const auto snapshot = history.snapshot();
    CHECK(snapshot.entries.size() == local_lqa_history_capacity);
    CHECK(snapshot.evictions == 1U);
    CHECK(entry_for(snapshot, "P0", 14109000U) == nullptr);
    CHECK(entry_for(snapshot, "FRESH", 14109000U) != nullptr);
    // An EXISTING key still updates without any eviction.
    CHECK(history.admit(heard("P1", 14109000U, 1000U, 999001, 2U, 2U)) == LocalLqaAdmission::recorded);
    CHECK(history.snapshot().evictions == 1U);

    // The review's exact hole, closed: replaying the EVICTED key's old
    // observation stays stale, because the watermark is the model's, not an
    // entry's, and eviction cannot forget it.
    CHECK(history.admit(heard("P0", 14109000U, 100U, 1000, 4U, 3U)) == LocalLqaAdmission::stale);
    CHECK(history.snapshot().entries.size() == local_lqa_history_capacity);
}

} // namespace
} // namespace modem_test
