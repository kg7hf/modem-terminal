/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/quality_history.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <string_view>

namespace modem_test
{

using namespace modem_app;
using namespace std::chrono_literals;

[[nodiscard]] static AleReceiveObservation reception(std::string_view peer, std::string_view channel, AleSourceKind source = AleSourceKind::live)
{
    AleReceiveObservation observation{};
    observation.kind = AleObservationKind::call;
    observation.origin = AleObservationOrigin::decoded;
    observation.source = source;
    observation.own_address = {'A', 'B', 'C'};
    observation.destination_address = observation.own_address;
    std::ranges::copy(peer, observation.origin_address.begin());
    std::ranges::copy(channel, observation.channel_identity.begin());
    observation.time.monotonic = std::chrono::steady_clock::time_point{10s};
    observation.epoch = {4U, 2U};
    observation.position = {4U, 23'100U};
    observation.frame.emplace();
    observation.frame->origin_complete = true;
    observation.frame->destination_complete = true;
    observation.frame->local_quality = AleLocalQuality{9U, 2U};
    return observation;
}

static void set_report(AleReceiveObservation& observation, const AlePeerLqa& lqa)
{
    auto& frame = *observation.frame;
    frame.command_count = 1U;
    frame.commands[0].valid = true;
    frame.commands[0].kind = AleCommandKind::lqa;
    frame.commands[0].peer_lqa = lqa;
}

TEST_CASE("ALE history preserves peer, channel, own identity, and both measured directions", "[ale-terminal][ale-p06]")
{
    AleQualityHistory history;
    auto first = reception("ALPHA", "40m");
    set_report(first, {false, 7U, std::nullopt, std::nullopt});
    REQUIRE(history.observe(first));

    auto other_peer = reception("BRAVO", "40m");
    other_peer.frame->local_quality = AleLocalQuality{11U, 3U};
    REQUIRE(history.observe(other_peer));
    auto other_channel = reception("ALPHA", "20m");
    other_channel.frame->local_quality = AleLocalQuality{3U, 1U};
    REQUIRE(history.observe(other_channel));

    const auto* first_record = history.find(quality_channel(first));
    const auto* peer_record = history.find(quality_channel(other_peer));
    const auto* channel_record = history.find(quality_channel(other_channel));
    REQUIRE(first_record != nullptr);
    REQUIRE(peer_record != nullptr);
    REQUIRE(channel_record != nullptr);
    CHECK(first_record->measured_here->measurement.mean_vote_disagreements == 9U);
    CHECK(peer_record->measured_here->measurement.mean_vote_disagreements == 11U);
    CHECK(channel_record->measured_here->measurement.mean_vote_disagreements == 3U);
    REQUIRE(first_record->reported_by_peer);
    CHECK(first_record->reported_by_peer->measurement.ber_code == 7U);
    CHECK_FALSE(first_record->reported_by_peer->measurement.sinad_db);
    CHECK_FALSE(peer_record->reported_by_peer);
    CHECK_FALSE(channel_record->reported_by_peer);

    first.kind = AleObservationKind::sounding;
    first.time.monotonic += 15s;
    first.frame->local_quality = AleLocalQuality{1U, 4U};
    REQUIRE(history.observe(first));
    const auto& local = *first_record->measured_here;
    const auto& reported = *first_record->reported_by_peer;
    CHECK(local.measurement.mean_vote_disagreements == 1U);
    CHECK(local.provenance.observation_count == 2U);
    CHECK(reported.provenance.observation_count == 1U);
    CHECK(reported.provenance.age(first.time.monotonic) == 15s);
    CHECK_FALSE(local.provenance.stale(first.time.monotonic));
    CHECK(reported.provenance.stale(std::chrono::steady_clock::time_point{3610s}));
    CHECK(local.provenance.sample.sample_index == first.position.sample_index);
    CHECK(reported.provenance.epoch == first.epoch);

    first.own_address = {'N', 'E', 'W'};
    REQUIRE(history.observe(first));
    CHECK(history.records(AleSourceKind::live).size() == 4U);
    CHECK(history.find(quality_channel(first)) != first_record);
}

TEST_CASE("ALE history excludes partial frames and undirected or unknown peer reports", "[ale-terminal][ale-p06]")
{
    AleQualityHistory history;
    auto partial = reception("ALPHA", "40m");
    set_report(partial, {false, 8U, 9U, 10U});
    partial.frame->chain_broken = true;
    CHECK_FALSE(history.observe(partial));
    partial.frame->chain_broken = false;
    partial.frame->destination_complete = false;
    REQUIRE(history.observe(partial));
    CHECK_FALSE(history.find(quality_channel(partial))->reported_by_peer);
    partial.frame->destination_complete = true;
    partial.destination_address = {'X', 'Y', 'Z'};
    REQUIRE(history.observe(partial));
    CHECK_FALSE(history.find(quality_channel(partial))->reported_by_peer);
    partial.destination_address = partial.own_address;
    set_report(partial, {true, std::nullopt, std::nullopt, std::nullopt});
    REQUIRE(history.observe(partial));
    CHECK_FALSE(history.find(quality_channel(partial))->reported_by_peer);
    partial.frame->commands[0].valid = false;
    partial.frame->commands[0].peer_lqa->ber_code = 3U;
    REQUIRE(history.observe(partial));
    CHECK_FALSE(history.find(quality_channel(partial))->reported_by_peer);
    partial.frame->commands[0].valid = true;
    partial.frame->group_call = true;
    REQUIRE(history.observe(partial));
    CHECK_FALSE(history.find(quality_channel(partial))->reported_by_peer);
    partial.kind = AleObservationKind::partial_frame;
    CHECK_FALSE(history.observe(partial));
}

TEST_CASE("ALE replay history has independent bounded retention", "[ale-terminal][ale-p06]")
{
    AleQualityHistory history;
    auto live = reception("ALPHA", "40m");
    REQUIRE(history.observe(live));
    auto replay = reception("ALPHA", "40m", AleSourceKind::replay);
    REQUIRE(history.observe(replay));

    for (std::size_t i = 0U; i < AleQualityHistory::capacity_per_source; ++i)
    {
        REQUIRE(history.observe(reception(std::string{"OTHER"} + std::to_string(i), "40m", AleSourceKind::replay)));
    }

    CHECK(history.records(AleSourceKind::live).size() == 1U);
    CHECK(history.records(AleSourceKind::replay).size() == AleQualityHistory::capacity_per_source);
    CHECK(history.evicted(AleSourceKind::live) == 0U);
    CHECK(history.evicted(AleSourceKind::replay) == 1U);
    CHECK(history.find(quality_channel(live)) != nullptr);
    CHECK(history.find(quality_channel(replay)) == nullptr);
}

} // namespace modem_test
