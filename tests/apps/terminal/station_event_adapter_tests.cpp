/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_event_adapter.hpp"

#include "modules/station/ale_local/reception_events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string_view>
#include <variant>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;
namespace station = modem_app::station;

ExchangeEventContext context()
{
    ExchangeEventContext value{};
    REQUIRE(value.device.push_back(0xA1U));
    REQUIRE(value.device.push_back(0x02U));
    value.session = {41U, 7U};
    value.exchange_id_base = 1'000U;
    return value;
}

station::StationEvent call_event()
{
    station::StationEvent value{};
    value.meta.kind = station::EventKind::link_transition;
    value.meta.boot = 17U;
    value.meta.sequence = 9U;
    value.meta.station_epoch = 21U;
    value.meta.input_epoch = 3U;
    value.meta.channel_generation = 4U;
    value.meta.monotonic_us = 52'000U;
    value.meta.utc = station::UtcTime{1'795'541'000'123, station::UtcSource::synchronized_external, 3U, 8U};
    value.delivery = station::EventDelivery::live;
    station::LinkTransition link{};
    link.exchange_id = 6U;
    link.link_epoch = 55U;
    link.old_phase = station::LinkPhase::calling;
    link.new_phase = station::LinkPhase::waiting_response;
    REQUIRE(link.own.assign("KG7HF"));
    REQUIRE(link.peer.assign("K1ABC"));
    link.confirmed_hz = 7'102'000U;
    link.lqa_requested = true;
    link.local_ber_code = 4U;
    REQUIRE(link.diagnostic.assign("Call played and unkeyed"));
    value.body = link;
    return value;
}

// One observation as the receiver publishes it: a call with an AMD command, a peer
// report, local quality and an estimated SNR.
modem_app::terminal::AleRxObservation heard_observation()
{
    modem_app::terminal::AleRxObservation value{};
    value.session = {77U, 1U};
    value.kind = modem_app::terminal::AleRxObservationKind::call;
    value.source_kind = modem_app::terminal::AudioSourceKind::device;
    value.sequence = 5U;
    value.segment = 2U;
    value.sample_index = 96'000U;
    const auto put = [](auto& target, std::string_view text) { std::ranges::copy(text, target.begin()); };
    put(value.own_address, "KG7HF");
    put(value.origin_address, "K1ABC");
    put(value.destination_address, "KG7HF");
    put(value.input_identity, "Sound card");
    put(value.channel_identity, "ch1");
    value.declared_frequency_hz = 7'102'000U;
    value.confirmed_frequency_hz = 7'102'000U;
    value.capture_tag = 9U;
    modem_app::AleReceivedFrameDetails frame{};
    frame.conclusion = modem_app::AleConclusion::from;
    frame.origin_complete = true;
    frame.destination_complete = true;
    frame.invites_response = true;
    frame.first_sample = 95'000U;
    frame.raw_words = {0x00ABCDEFU, 0x00123456U};
    frame.raw_word_count = 2U;
    frame.raw_words_omitted = 1U;
    auto& amd = frame.commands[frame.command_count++];
    amd.kind = modem_app::AleCommandKind::amd;
    amd.raw_word = 0x00555555U;
    amd.valid = true;
    put(amd.text, "HELLO");
    auto& lqa = frame.commands[frame.command_count++];
    lqa.kind = modem_app::AleCommandKind::lqa;
    lqa.valid = true;
    lqa.peer_lqa = modem_app::AlePeerLqa{true, 4U, 20U, 2U};
    frame.local_quality = modem_app::AleLocalQuality{3U, 5U};
    frame.estimated_snr = modem_app::AleEstimatedSnr{12.5, 100U, 40U};
    value.frame = frame;
    return value;
}

station::StationEvent reception_event_of(const modem_app::terminal::AleRxObservation& observation, station::EventDelivery delivery)
{
    auto facts = station::reception_facts_from(observation);
    station::StationEvent event{};
    event.meta.kind = station::EventKind::reception;
    event.meta.boot = 17U;
    event.meta.sequence = 30U;
    event.meta.sample = facts.sample;
    event.meta.input_epoch = facts.input_epoch;
    event.meta.channel_generation = facts.channel_generation;
    event.meta.source = facts.source;
    event.meta.time_basis = station::TimeBasis::publication_only;
    event.delivery = delivery;
    event.body = facts.reception;
    return event;
}

TEST_CASE("A reception read back from its event is the observation the receiver published", "[remote-ale-p2][station-events]")
{
    const auto original = heard_observation();
    const auto event = reception_event_of(original, station::EventDelivery::live);
    const auto adapted = reception_event_from(event, context(), ReceptionEventContext{"Sound card"}, 12U, 1'800'000'000'123);
    REQUIRE(adapted.has_value());
    const auto& back = adapted->observation;
    CHECK(back.session == original.session);
    CHECK(back.kind == original.kind);
    CHECK(back.source_kind == original.source_kind);
    CHECK(back.segment == original.segment);
    CHECK(back.sample_index == original.sample_index);
    CHECK(back.own_address == original.own_address);
    CHECK(back.origin_address == original.origin_address);
    CHECK(back.destination_address == original.destination_address);
    CHECK(back.channel_identity == original.channel_identity);
    CHECK(back.input_identity == original.input_identity);
    CHECK(back.declared_frequency_hz == original.declared_frequency_hz);
    CHECK(back.confirmed_frequency_hz == original.confirmed_frequency_hz);
    CHECK(back.capture_tag == original.capture_tag);
    // The PC's own sequence, not the receiver's.
    CHECK(back.sequence == 12U);
    REQUIRE(back.frame.has_value());
    const auto& frame = *back.frame;
    const auto& source = *original.frame;
    CHECK(frame.conclusion == source.conclusion);
    CHECK(frame.origin_complete == source.origin_complete);
    CHECK(frame.destination_complete == source.destination_complete);
    CHECK(frame.invites_response == source.invites_response);
    CHECK(frame.first_sample == source.first_sample);
    CHECK(frame.raw_word_count == 2U);
    CHECK(frame.raw_words[0] == 0x00ABCDEFU);
    CHECK(frame.raw_words_omitted == 1U);
    REQUIRE(frame.command_count == 2U);
    CHECK(frame.commands[0].kind == modem_app::AleCommandKind::amd);
    CHECK(frame.commands[0].text == source.commands[0].text);
    REQUIRE(frame.commands[1].peer_lqa.has_value());
    CHECK(frame.commands[1].peer_lqa->ber_code == std::optional<std::uint32_t>{4U});
    REQUIRE(frame.local_quality.has_value());
    CHECK(frame.local_quality->mean_vote_disagreements == 3U);
    CHECK(frame.local_quality->word_count == 5U);
    REQUIRE(frame.estimated_snr.has_value());
    CHECK(frame.estimated_snr->db == 12.5);
}

TEST_CASE("A reception carries no UTC of its own and the PC says when it took it", "[remote-ale-p2][station-events]")
{
    const auto event = reception_event_of(heard_observation(), station::EventDelivery::live);
    // The event is publication-only and holds no UTC.
    CHECK(event.meta.time_basis == station::TimeBasis::publication_only);
    CHECK_FALSE(event.meta.utc.has_value());
    const auto live = reception_event_from(event, context(), {}, 1U, 1'800'000'000'123);
    REQUIRE(live.has_value());
    CHECK(live->time_basis == ReceptionTimeBasis::pc_receipt);
    CHECK(live->observation.utc_basis == AleRxUtcBasis::pc_receipt);
    CHECK(live->observation.observed_utc_unix_milliseconds == std::optional<std::int64_t>{1'800'000'000'123});
    // No receipt time was passed (a repeat or a recovered event): nothing is invented.
    const auto later = reception_event_from(event, context(), {}, 2U, std::nullopt);
    REQUIRE(later.has_value());
    CHECK(later->time_basis == ReceptionTimeBasis::unknown);
    CHECK(later->observation.utc_basis == AleRxUtcBasis::unspecified);
    CHECK_FALSE(later->observation.observed_utc_unix_milliseconds.has_value());
    // A UTC the event holds is its own and wins over any receipt time.
    auto with_utc = event;
    with_utc.meta.utc = station::UtcTime{1'795'000'000'000, station::UtcSource::synchronized_external, 1U, std::nullopt};
    const auto own = reception_event_from(with_utc, context(), {}, 3U, 1'800'000'000'123);
    REQUIRE(own.has_value());
    CHECK(own->time_basis == ReceptionTimeBasis::event_utc);
    CHECK(own->observation.utc_basis == AleRxUtcBasis::event_utc);
    CHECK(own->observation.observed_utc_unix_milliseconds == std::optional<std::int64_t>{1'795'000'000'000});
}

TEST_CASE("Supplementary events point at a reception and give no row of their own", "[remote-ale-p2][station-events]")
{
    const auto facts = station::reception_facts_from(heard_observation());
    REQUIRE(facts.amd.size() == 1U);
    CHECK(facts.amd.values()[0].text.view() == "HELLO");
    REQUIRE(facts.quality.has_value());
    CHECK(facts.quality->confirmed_hz == 7'102'000U);
    REQUIRE(facts.peer_reports.size() == 1U);
    // None of them is a reception: they produce no observation.
    station::StationEvent amd{};
    amd.meta.kind = station::EventKind::amd_received;
    amd.meta.boot = 17U;
    amd.meta.sequence = 31U;
    amd.body = facts.amd.values()[0];
    CHECK_FALSE(reception_event_from(amd, context(), {}, 1U, std::nullopt).has_value());
    station::StationEvent quality{};
    quality.meta.kind = station::EventKind::local_quality;
    quality.meta.boot = 17U;
    quality.meta.sequence = 32U;
    quality.body = *facts.quality;
    CHECK_FALSE(reception_event_from(quality, context(), {}, 1U, std::nullopt).has_value());
}

TEST_CASE("A break in the audio is a discontinuity reception, never a missing-event range", "[remote-ale-p2][station-events]")
{
    modem_app::terminal::AleRxObservation gap{};
    gap.session = {77U, 1U};
    gap.kind = modem_app::terminal::AleRxObservationKind::discontinuity;
    gap.source_kind = modem_app::terminal::AudioSourceKind::device;
    gap.segment = 3U;
    gap.sample_index = 48'000U;
    const auto facts = station::reception_facts_from(gap);
    CHECK(facts.reception.observation_kind == station::ObservationKind::discontinuity);
    CHECK_FALSE(facts.reception.first_sample.has_value());
    const auto event = reception_event_of(gap, station::EventDelivery::live);
    const auto adapted = reception_event_from(event, context(), {}, 4U, std::nullopt);
    REQUIRE(adapted.has_value());
    CHECK(adapted->observation.kind == modem_app::terminal::AleRxObservationKind::discontinuity);
    CHECK_FALSE(adapted->observation.frame.has_value());
}

TEST_CASE("Station exchange adaptation preserves event-time facts and producer identity", "[remote-ale-p2][station-events]")
{
    auto event = call_event();
    const auto owner = context();
    const auto adapted = exchange_event_from(event, owner, 51U);
    REQUIRE(adapted);
    CHECK(adapted->identity.device == owner.device);
    CHECK(adapted->identity.boot == 17U);
    CHECK(adapted->identity.sequence == 9U);
    CHECK(adapted->meta == event.meta);
    CHECK(adapted->delivery == station::EventDelivery::live);
    CHECK_FALSE(adapted->enrichment_only);
    const auto& row = adapted->exchange;
    CHECK(row.sequence == 51U);
    CHECK(row.exchange_id == 1'006U);
    CHECK(row.session == owner.session);
    CHECK(row.outcome == StationExchangeOutcome::request_sent);
    CHECK(row.utc_ms == 1'795'541'000'123);
    CHECK(row.own_address == "KG7HF");
    CHECK(row.peer == "K1ABC");
    CHECK(row.confirmed_frequency_hz == 7'102'000U);
    CHECK(row.local_ber_code == 4U);
    CHECK_FALSE(row.local_snr_db);
    CHECK(row.local_origin);
    CHECK(row.lqa_requested);
    CHECK(row.detail == "Call played and unkeyed");
    CHECK_FALSE(row.peer_lqa);
    // Reuse of the reader's input storage cannot change the copied facts.
    auto& link = std::get<station::LinkTransition>(event.body);
    REQUIRE(link.own.assign("BRAVO"));
    link.confirmed_hz = 14'346'000U;
    event.meta.utc.reset();
    CHECK(row.own_address == "KG7HF");
    CHECK(row.confirmed_frequency_hz == 7'102'000U);
    CHECK(adapted->meta.utc.has_value());
}

TEST_CASE("Station exchange adaptation keeps absent measurements and time unknown", "[remote-ale-p2][station-events]")
{
    auto event = call_event();
    event.meta.utc.reset();
    auto& link = std::get<station::LinkTransition>(event.body);
    link.confirmed_hz.reset();
    link.local_ber_code.reset();
    link.origin = station::LinkOrigin::incoming;
    link.lqa_requested = false;
    const auto adapted = exchange_event_from(event, context(), 1U);
    REQUIRE(adapted);
    CHECK(adapted->exchange.utc_ms == 0);
    CHECK_FALSE(adapted->meta.utc);
    CHECK_FALSE(adapted->exchange.confirmed_frequency_hz);
    CHECK_FALSE(adapted->exchange.local_ber_code);
    CHECK_FALSE(adapted->exchange.local_snr_db);
    CHECK_FALSE(adapted->exchange.local_origin);
    CHECK_FALSE(adapted->exchange.lqa_requested);
}

TEST_CASE("Only classified link outcomes become exchange history events", "[remote-ale-p2][station-events]")
{
    auto event = call_event();
    auto& link = std::get<station::LinkTransition>(event.body);
    StationExchangeOutcome expected{};
    SECTION("Linked")
    {
        link.new_phase = station::LinkPhase::linked;
        expected = StationExchangeOutcome::linked;
    }
    SECTION("Response timeout")
    {
        link.terminal = true;
        link.cause = station::LinkCause::protocol_timeout;
        expected = StationExchangeOutcome::no_response;
    }
    SECTION("Failure after reaching the peer")
    {
        link.terminal = true;
        link.cause = station::LinkCause::protocol_timeout;
        link.status = station::Status::station_failure;
        expected = StationExchangeOutcome::failed;
    }
    SECTION("Operator stop")
    {
        link.terminal = true;
        link.cause = station::LinkCause::operator_stop;
        expected = StationExchangeOutcome::cancelled;
    }
    SECTION("Unlinked")
    {
        link.terminal = true;
        link.cause = station::LinkCause::completed;
        expected = StationExchangeOutcome::unlinked;
    }
    const auto adapted = exchange_event_from(event, context(), 1U);
    REQUIRE(adapted);
    CHECK(adapted->exchange.outcome == expected);
    link.terminal = false;
    link.old_phase = station::LinkPhase::idle;
    link.new_phase = station::LinkPhase::responding;
    CHECK_FALSE(exchange_event_from(event, context(), 2U));
    event.meta.kind = station::EventKind::health;
    CHECK_FALSE(exchange_event_from(event, context(), 2U));
    event.body = station::Health{};
    CHECK_FALSE(exchange_event_from(event, context(), 2U));
}

TEST_CASE("A peer report enriches its exchange without inventing local facts", "[remote-ale-p2][station-events]")
{
    auto event = call_event();
    event.meta.kind = station::EventKind::peer_lqa;
    station::PeerLqaEvent report{};
    report.exchange_id = 6U;
    report.link_epoch = 55U;
    report.reception_sequence = 7U;
    REQUIRE(report.peer.assign("K1ABC"));
    report.report = {true, 2U, 21U, {}};
    event.body = report;
    const auto adapted = exchange_event_from(event, context(), 2U);
    REQUIRE(adapted);
    CHECK(adapted->enrichment_only);
    CHECK(adapted->exchange.exchange_id == 1'006U);
    CHECK(adapted->exchange.outcome == StationExchangeOutcome::peer_report_received);
    CHECK(adapted->exchange.peer == "K1ABC");
    REQUIRE(adapted->exchange.peer_lqa);
    CHECK(adapted->exchange.peer_lqa->ber_code == 2U);
    CHECK(adapted->exchange.peer_lqa->sinad_db == 21U);
    CHECK_FALSE(adapted->exchange.peer_lqa->multipath_ms);
    CHECK(adapted->exchange.own_address.empty());
    CHECK_FALSE(adapted->exchange.confirmed_frequency_hz);
    CHECK_FALSE(adapted->exchange.local_snr_db);
    CHECK_FALSE(adapted->exchange.local_ber_code);
    CHECK_FALSE(adapted->exchange.lqa_requested);
    // report_requested is the peer's flag, not proof of our directed request.
    std::get<station::PeerLqaEvent>(event.body).exchange_id = 0U;
    CHECK_FALSE(exchange_event_from(event, context(), 3U));
}

TEST_CASE("Recovered and synthetic events never qualify for automatic reports", "[remote-ale-p2][station-events]")
{
    const std::array sources{station::Source::live, station::Source::replay, station::Source::injected};
    const std::array deliveries{station::EventDelivery::live, station::EventDelivery::recovered};
    auto event = call_event();
    const auto owner = context();
    const auto original = exchange_event_from(event, owner, 1U);
    REQUIRE(original);
    for (const auto delivery : deliveries)
    {
        for (const auto source : sources)
        {
            event.delivery = delivery;
            event.meta.source = source;
            CHECK(eligible_for_automatic_report(event) == (delivery == station::EventDelivery::live && source == station::Source::live));
            const auto adapted = exchange_event_from(event, owner, 99U);
            REQUIRE(adapted);
            CHECK(adapted->identity == original->identity);
            CHECK(adapted->delivery == delivery);
            CHECK(adapted->meta.source == source);
        }
    }
    station::StationEvent unclassified{};
    CHECK_FALSE(eligible_for_automatic_report(unclassified));
}

TEST_CASE("Invalid producer or exchange numbering cannot alias a history row", "[remote-ale-p2][station-events]")
{
    auto event = call_event();
    auto owner = context();
    CHECK_FALSE(exchange_event_from(event, owner, 0U));
    const auto original = exchange_event_from(event, owner, 1U);
    REQUIRE(original);
    event.meta.boot += 1U;
    const auto rebooted = exchange_event_from(event, owner, 1U);
    REQUIRE(rebooted);
    CHECK_FALSE(rebooted->identity == original->identity);
    REQUIRE(owner.device.push_back(0x03U));
    const auto different_device = exchange_event_from(event, owner, 1U);
    REQUIRE(different_device);
    CHECK_FALSE(different_device->identity == rebooted->identity);
    owner.device.clear();
    CHECK_FALSE(exchange_event_from(event, owner, 1U));
    owner = context();
    event.meta.boot = 0U;
    CHECK_FALSE(exchange_event_from(event, owner, 1U));
    event = call_event();
    event.meta.sequence = 0U;
    CHECK_FALSE(exchange_event_from(event, owner, 1U));
    event = call_event();
    std::get<station::LinkTransition>(event.body).exchange_id = 0U;
    CHECK_FALSE(exchange_event_from(event, owner, 1U));
    event = call_event();
    owner.exchange_id_base = std::numeric_limits<std::uint64_t>::max() - 6U;
    const auto last = exchange_event_from(event, owner, 1U);
    REQUIRE(last);
    CHECK(last->exchange.exchange_id == std::numeric_limits<std::uint64_t>::max());
    ++owner.exchange_id_base;
    CHECK_FALSE(exchange_event_from(event, owner, 1U));
}

} // namespace
} // namespace modem_test
