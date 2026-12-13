/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The HFLINK report strings, measured BER codes and GET-verified form
// limits. These cases use the local formatter only.
#include "shared/reporting/hflink_report.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <limits>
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

HflinkReportFacts heard_n5pwu()
{
    HflinkReportFacts facts;
    facts.session.session = 9U;
    facts.session.generation = 3U;
    facts.observation_sequence = 41U;
    facts.source_kind = AudioSourceKind::device;
    facts.complete_sounding = true;
    set_text(facts.origin, "N5PWU");
    set_text(facts.reporter, "KG7HF");
    facts.frequency_hz = 21096000U;
    facts.frequency_confirmed = true;
    facts.have_utc = true;
    facts.utc_hour = 17U;
    facts.utc_minute = 24U;
    facts.utc_second = 27U;
    facts.invites_response = true;
    facts.ber_code = 4U;
    return facts;
}

TEST_CASE("the wire BER carries the measured code with lower values better", "[standalone-terminal][standalone-st11]")
{
    auto facts = heard_n5pwu();
    for (std::uint32_t code = 0U; code <= 30U; ++code)
    {
        CAPTURE(code);
        facts.ber_code = code;
        const auto preview = make_hflink_report(facts);
        REQUIRE(preview.eligible);
        const auto digits = (code < 10U ? "0" : "") + std::to_string(code);
        CHECK(preview.shout.ends_with("BER " + digits + " SN ??"));
        CHECK(preview.form_body.find("BER+" + digits + "+SN+%3F%3F&") != std::string::npos);
    }
}

TEST_CASE("the report line and form body match the HFLINK wire format", "[standalone-terminal][standalone-st11]")
{
    auto facts = heard_n5pwu();
    const auto preview = make_hflink_report(facts);
    REQUIRE(preview.valid);
    CHECK(preview.eligible); // live device source
    CHECK(preview.shout == "[17:24:27][FRQ 21096000][TIS][N5PWU][AL0]  BER 04 SN ??");

    set_text(facts.marker, "HFN");
    const auto with_marker = make_hflink_report(facts);
    REQUIRE(with_marker.valid);
    CHECK(with_marker.form_body.starts_with("nick=HFN+KG7HF&"));
    CHECK(with_marker.form_body.ends_with("&email=linker&send=&Submit=send"));
    CHECK(with_marker.form_body.find("shout=%5B17%3A24%3A27%5D%5BFRQ+21096000%5D") != std::string::npos);
    CHECK(with_marker.form_body.find("%5BN5PWU%5D%5BAL0%5D") != std::string::npos);
    // Nothing raw leaks through the encoding, and no location is ever sent.
    CHECK(with_marker.form_body.find('[') == std::string::npos);
    CHECK(with_marker.form_body.find(' ') == std::string::npos);
    CHECK(with_marker.form_body.find("lat") == std::string::npos);
    CHECK(with_marker.form_body.find("lon") == std::string::npos);

    // No marker means no stray space in the nick.
    CHECK(preview.form_body.starts_with("nick=KG7HF&"));

    // Integer hertz on the wire, never the portal's display.
    facts.marker = {};
    facts.frequency_hz = 7102000U;
    set_text(facts.origin, "VE3WHZ");
    facts.invites_response = false;
    facts.ber_code = 0U;
    const auto forty = make_hflink_report(facts);
    CHECK(forty.shout == "[17:24:27][FRQ 07102000][TWS][VE3WHZ][AL0]  BER 00 SN ??");
    CHECK(forty.form_body.find("%5BFRQ+07102000%5D%5BTWS%5D%5BVE3WHZ%5D") != std::string::npos);

    // A measured SINAD posts two digits; an absent one is marked, never 0.
    facts.sinad_db = 7U;
    CHECK(make_hflink_report(facts).shout.find("SN 07") != std::string::npos);
    facts.sinad_db.reset();
    CHECK(make_hflink_report(facts).shout.find("SN ??") != std::string::npos);
    CHECK(make_hflink_report(facts).shout.find("SN 00") == std::string::npos);

    CHECK_FALSE(forty.sn_is_estimated);
    facts.estimated_snr_db = 3.6;
    const auto with_estimate = make_hflink_report(facts);
    CHECK(with_estimate.eligible == forty.eligible);
    CHECK(with_estimate.sn_is_estimated);
    CHECK(with_estimate.shout == "[17:24:27][FRQ 07102000][TWS][VE3WHZ][AL0]  BER 00 SN 04");
    CHECK(with_estimate.form_body.find("SN+04&email=linker") != std::string::npos);
    facts.estimated_snr_db = -3.2;
    CHECK(make_hflink_report(facts).shout.ends_with("SN 00"));
    facts.estimated_snr_db = 45.0;
    CHECK(make_hflink_report(facts).shout.ends_with("SN 30"));
    facts.sinad_db = 7U;
    const auto with_sinad = make_hflink_report(facts);
    CHECK(with_sinad.shout.ends_with("SN 07"));
    CHECK_FALSE(with_sinad.sn_is_estimated);
}

TEST_CASE("every rejection is explicit with its own reason", "[standalone-terminal][standalone-st11]")
{
    const auto reason_of = [](HflinkReportFacts facts)
    {
        const auto preview = make_hflink_report(facts);
        REQUIRE_FALSE(preview.valid);
        CHECK_FALSE(preview.eligible);
        CHECK(preview.shout.empty());
        CHECK(preview.form_body.empty());
        return preview.reason;
    };

    auto no_origin = heard_n5pwu();
    no_origin.origin = {};
    CHECK(reason_of(no_origin).find("origin") != std::string::npos);

    auto no_reporter = heard_n5pwu();
    no_reporter.reporter = {};
    CHECK(reason_of(no_reporter).find("reporter") != std::string::npos);

    auto partial = heard_n5pwu();
    partial.complete_sounding = false;
    CHECK(reason_of(partial).find("incomplete") != std::string::npos);

    auto unknown_frequency = heard_n5pwu();
    unknown_frequency.frequency_hz = 0U;
    CHECK(reason_of(unknown_frequency).find("frequency") != std::string::npos);

    // A missing time never silently becomes midnight; a TRUE midnight with
    // have_utc is valid.
    auto no_time = heard_n5pwu();
    no_time.have_utc = false;
    CHECK(reason_of(no_time).find("time") != std::string::npos);
    auto midnight = heard_n5pwu();
    midnight.utc_hour = 0U;
    midnight.utc_minute = 0U;
    midnight.utc_second = 0U;
    const auto midnight_preview = make_hflink_report(midnight);
    REQUIRE(midnight_preview.valid);
    CHECK(midnight_preview.shout.starts_with("[00:00:00]"));

    auto bad_time = heard_n5pwu();
    bad_time.utc_hour = 24U;
    CHECK(reason_of(bad_time).find("time") != std::string::npos);

    // Callsigns stay inside the ALE set; grammar-altering bytes reject.
    auto bad_callsign = heard_n5pwu();
    set_text(bad_callsign.origin, "N5[WU");
    CHECK(reason_of(bad_callsign).find("callsign") != std::string::npos);
    auto lowercase = heard_n5pwu();
    set_text(lowercase.reporter, "kg7hf");
    CHECK(reason_of(lowercase).find("callsign") != std::string::npos);
    auto portable = heard_n5pwu();
    set_text(portable.origin, "N5PWU/7");
    CHECK(make_hflink_report(portable).valid);

    // The marker is printable operator text; control bytes reject.
    auto bad_marker = heard_n5pwu();
    set_text(bad_marker.marker, "HF\nN");
    CHECK(reason_of(bad_marker).find("marker") != std::string::npos);

    // A malformed source kind is never reinterpreted, least of all as live.
    auto bad_kind = heard_n5pwu();
    bad_kind.source_kind = static_cast<AudioSourceKind>(7);
    CHECK(reason_of(bad_kind).find("source") != std::string::npos);

    auto missing_ber = heard_n5pwu();
    missing_ber.ber_code.reset();
    CHECK(reason_of(missing_ber) == "no local BER measurement is available");
    missing_ber.ber_code = 31U;
    CHECK(reason_of(missing_ber) == "no local BER measurement is available");

    auto bad_ber = heard_n5pwu();
    bad_ber.ber_code = 32U;
    CHECK(reason_of(bad_ber).find("BER") != std::string::npos);

    auto bad_sinad = heard_n5pwu();
    bad_sinad.sinad_db = 100U;
    CHECK(reason_of(bad_sinad).find("SINAD") != std::string::npos);

    auto bad_estimate = heard_n5pwu();
    bad_estimate.estimated_snr_db = std::numeric_limits<double>::quiet_NaN();
    CHECK(reason_of(bad_estimate).find("estimated SNR") != std::string::npos);

    // A field filled to the brim was truncated upstream: rejected whole,
    // never posted shortened.
    auto unterminated = heard_n5pwu();
    unterminated.origin.fill('A');
    CHECK(reason_of(unterminated).find("truncated") != std::string::npos);

    // The live form's 30-byte nick limit covers marker + space + reporter
    // COMBINED; over it the report is rejected, not silently shortened.
    auto long_nick = heard_n5pwu();
    set_text(long_nick.marker, "AAAAAAAAAAAAAAA");   // 15
    set_text(long_nick.reporter, "BBBBBBBBBBBBBBB"); // 15 + space = 31
    CHECK(reason_of(long_nick).find("30-byte") != std::string::npos);
    set_text(long_nick.marker, "AAAAAAAAAAAAAA"); // 14 + 1 + 15 = 30: allowed
    CHECK(make_hflink_report(long_nick).valid);
}

TEST_CASE("eligibility is separate from formatting and never inferred", "[standalone-terminal][standalone-st11]")
{
    // A replay with declared metadata previews the IDENTICAL strings but is
    // never postable.
    auto live = heard_n5pwu();
    auto replay = heard_n5pwu();
    replay.source_kind = AudioSourceKind::file;
    replay.frequency_confirmed = false; // declared metadata, not observed
    const auto live_preview = make_hflink_report(live);
    const auto replay_preview = make_hflink_report(replay);
    REQUIRE(replay_preview.valid);
    CHECK(replay_preview.shout == live_preview.shout);
    CHECK(replay_preview.form_body == live_preview.form_body);
    CHECK_FALSE(replay_preview.eligible);
    CHECK(replay_preview.reason.find("preview only") != std::string::npos);
    CHECK(live_preview.eligible);
    CHECK(live_preview.reason.empty());

    // Live but with only a declared frequency: valid preview, not eligible.
    auto declared = heard_n5pwu();
    declared.frequency_confirmed = false;
    const auto declared_preview = make_hflink_report(declared);
    REQUIRE(declared_preview.valid);
    CHECK_FALSE(declared_preview.eligible);
    CHECK(declared_preview.reason.find("declared") != std::string::npos);

    // No real reception identity: previewable, never postable. The host's
    // dedup identity is session AND generation AND observation sequence,
    // each real and nonzero.
    for (const int missing : {0, 1, 2})
    {
        auto unanchored = heard_n5pwu();
        if (missing == 0)
        {
            unanchored.session.session = 0U;
        }
        else if (missing == 1)
        {
            unanchored.session.generation = 0U;
        }
        else
        {
            unanchored.observation_sequence = 0U;
        }
        const auto unanchored_preview = make_hflink_report(unanchored);
        REQUIRE(unanchored_preview.valid);
        CHECK_FALSE(unanchored_preview.eligible);
        CHECK(unanchored_preview.reason.find("identity") != std::string::npos);
    }
}

} // namespace
} // namespace modem_test
