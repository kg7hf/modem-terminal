/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The observation-to-HFLINK mapper, judged end to end through the already
// reviewed formatter on realistic snapshots: a complete live sounding, a
// degraded frame, a file replay and a retune. Pure mapping - no sockets,
// queue, GUI, settings store or clock anywhere.
#include "hflink_observation.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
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

constexpr HflinkReportSettings station{"KG7HF", "HFN"};

// A live complete TWAS sounding, as the module publishes one: 2026-11-23
// 17:24:27.512 UTC, confirmed 21.096 MHz, measured votes.
AleRxObservation live_sounding()
{
    AleRxObservation observation;
    observation.session = {7U, 2U};
    observation.kind = AleRxObservationKind::sounding;
    observation.source_kind = AudioSourceKind::device;
    observation.sequence = 19U;
    observation.sample_index = 480000U;
    set_text(observation.own_address, "KG7HF");
    set_text(observation.origin_address, "N5PWU");
    observation.confirmed_frequency_hz = 21096000U;
    observation.capture_tag = 0xC0FFEEU;
    observation.observed_utc_unix_milliseconds = 1795541067512; // 17:24:27.512 UTC
    ::modem_app::AleReceivedFrameDetails frame;
    frame.conclusion = ::modem_app::AleConclusion::twas;
    frame.origin_complete = true;
    frame.destination_complete = true;
    frame.local_quality = ::modem_app::AleLocalQuality{4U, 3U}; // 4 mean votes over 3 words
    observation.frame = frame;
    return observation;
}

TEST_CASE("a complete live sounding maps to an eligible golden report", "[standalone-terminal][standalone-st11]")
{
    const auto facts = make_hflink_report_facts(live_sounding(), station);
    CHECK(facts.session.session == 7U);
    CHECK(facts.session.generation == 2U);
    CHECK(facts.observation_sequence == 19U);
    CHECK(facts.complete_sounding);
    CHECK_FALSE(facts.invites_response); // TWAS
    CHECK(facts.have_utc);
    CHECK(facts.frequency_confirmed);
    REQUIRE(facts.ber_code.has_value());
    CHECK(*facts.ber_code == 4U); // the core table: 4 votes -> code 4
    CHECK_FALSE(facts.sinad_db.has_value());
    CHECK_FALSE(facts.estimated_snr_db.has_value());

    const auto preview = make_hflink_report(facts);
    REQUIRE(preview.valid);
    CHECK(preview.eligible);
    // The report carries the recorded timestamp and measured BER code.
    CHECK(preview.shout == "[17:24:27][FRQ 21096000][TWS][N5PWU][AL0]  BER 04 SN ??");
    CHECK(preview.form_body.starts_with("nick=HFN+KG7HF&"));
}

TEST_CASE("a TIS sounding keeps the invitation and a saturated vote saturates", "[standalone-terminal][standalone-st11]")
{
    auto observation = live_sounding();
    observation.frame->conclusion = ::modem_app::AleConclusion::tis;
    observation.frame->local_quality = ::modem_app::AleLocalQuality{45U, 2U};
    observation.frame->estimated_snr = ::modem_app::AleEstimatedSnr{-2.5, 98U, 32U};
    const auto facts = make_hflink_report_facts(observation, station);
    CHECK(facts.complete_sounding);
    CHECK(facts.invites_response);
    REQUIRE(facts.ber_code.has_value());
    CHECK(*facts.ber_code == 30U); // table saturation, still the TRUE code
    CHECK(facts.estimated_snr_db == -2.5);
    CHECK_FALSE(facts.sinad_db.has_value());
    const auto preview = make_hflink_report(facts);
    CHECK(preview.eligible);
    CHECK(preview.shout.find("[TIS]") != std::string::npos);
    CHECK(preview.sn_is_estimated);
    CHECK(preview.shout.ends_with("BER 30 SN 00"));
}

TEST_CASE("degraded frames never report as complete soundings", "[standalone-terminal][standalone-st11]")
{
    // Each realistic degradation, one at a time, on the same good base.
    auto truncated = live_sounding();
    truncated.frame->truncated = true;
    CHECK_FALSE(make_hflink_report_facts(truncated, station).complete_sounding);

    auto mid_chain = live_sounding();
    mid_chain.frame->acquired_mid_chain = true;
    mid_chain.frame->origin_complete = false;
    CHECK_FALSE(make_hflink_report_facts(mid_chain, station).complete_sounding);

    auto broken = live_sounding();
    broken.frame->chain_broken = true;
    CHECK_FALSE(make_hflink_report_facts(broken, station).complete_sounding);

    auto call = live_sounding();
    call.kind = AleRxObservationKind::call;
    set_text(call.destination_address, "KG7HF");
    CHECK_FALSE(make_hflink_report_facts(call, station).complete_sounding);

    auto partial = live_sounding();
    partial.kind = AleRxObservationKind::partial_frame;
    partial.frame.reset();
    const auto partial_facts = make_hflink_report_facts(partial, station);
    CHECK_FALSE(partial_facts.complete_sounding);
    CHECK_FALSE(partial_facts.ber_code.has_value()); // no frame, no measurement
    // And the formatter refuses them all the same way.
    CHECK_FALSE(make_hflink_report(partial_facts).valid);
}

TEST_CASE("a file replay previews declared metadata and stays honest", "[standalone-terminal][standalone-st11]")
{
    auto replay = live_sounding();
    replay.source_kind = AudioSourceKind::file;
    replay.confirmed_frequency_hz.reset();
    replay.capture_tag = 0U;
    replay.declared_frequency_hz = 7102000U; // the recording's metadata
    replay.observed_utc_unix_milliseconds.reset(); // replay UTC stays absent
    const auto facts = make_hflink_report_facts(replay, station);
    CHECK(facts.complete_sounding);
    CHECK(facts.frequency_hz == 7102000U);
    CHECK_FALSE(facts.frequency_confirmed);
    CHECK_FALSE(facts.have_utc);
    // The formatter then says exactly why this is not postable: the time is
    // missing, never invented as midnight.
    const auto preview = make_hflink_report(facts);
    CHECK_FALSE(preview.valid);
    CHECK(preview.reason.find("time") != std::string::npos);
}

TEST_CASE("a retune or unanchored capture is never confirmed", "[standalone-terminal][standalone-st11]")
{
    // Live but the host could not confirm the frequency for THIS reception.
    auto unconfirmed = live_sounding();
    unconfirmed.confirmed_frequency_hz.reset();
    const auto facts = make_hflink_report_facts(unconfirmed, station);
    CHECK(facts.frequency_hz == 0U);
    CHECK_FALSE(facts.frequency_confirmed);
    // A declared value is NOT used as a live fallback.
    auto declared_only = live_sounding();
    declared_only.confirmed_frequency_hz.reset();
    declared_only.declared_frequency_hz = 21096000U;
    CHECK(make_hflink_report_facts(declared_only, station).frequency_hz == 0U);

    // A confirmed value without a real capture tag stays unconfirmed.
    auto untagged = live_sounding();
    untagged.capture_tag = 0U;
    const auto untagged_facts = make_hflink_report_facts(untagged, station);
    CHECK(untagged_facts.frequency_hz == 21096000U);
    CHECK_FALSE(untagged_facts.frequency_confirmed);
    const auto preview = make_hflink_report(untagged_facts);
    REQUIRE(preview.valid); // previewable
    CHECK_FALSE(preview.eligible);
}

TEST_CASE("the peer's LQA is never read and bounded copies never shorten", "[standalone-terminal][standalone-st11]")
{
    // A frame with NO local measurement but a peer LQA command: the peer's
    // figures must not become ours.
    auto observation = live_sounding();
    observation.frame->local_quality.reset();
    observation.frame->command_count = 1U;
    observation.frame->commands[0].kind = ::modem_app::AleCommandKind::lqa;
    observation.frame->commands[0].peer_lqa = ::modem_app::AlePeerLqa{false, 2U, 21U, 4U};
    const auto facts = make_hflink_report_facts(observation, station);
    CHECK_FALSE(facts.ber_code.has_value());
    CHECK_FALSE(facts.sinad_db.has_value());
    const auto unmeasured = make_hflink_report(facts);
    CHECK_FALSE(unmeasured.valid);
    CHECK_FALSE(unmeasured.eligible);
    CHECK(unmeasured.reason == "no local BER measurement is available");

    // An overlong reporter leaves the field unterminated; the formatter
    // rejects it as truncated instead of anything being silently cut.
    const auto facts_long = make_hflink_report_facts(live_sounding(), {"REPORTERNAMETOOLONG", ""});
    const auto preview = make_hflink_report(facts_long);
    CHECK_FALSE(preview.valid);
    CHECK(preview.reason.find("truncated") != std::string::npos);
}

} // namespace
} // namespace modem_test
