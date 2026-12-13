/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/settings_validator.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstdint>
#include <string_view>

// The one settings validator. The cases keep the rules the standalone station
// always enforced, and the wire reference's text rules that the byte-only
// profile check did not.

namespace modem_test
{
using namespace ::modem_app::station;

namespace
{

// A record the station accepts: two channels, one group using both, selected.
Settings accepted_record()
{
    Settings settings{};
    REQUIRE(settings.profile_id.assign("standalone"));
    REQUIRE(settings.profile_name.assign("Standalone ALE station"));
    REQUIRE(settings.own.assign("KG7HF"));
    Channel first{};
    REQUIRE(first.id.assign("ch1"));
    REQUIRE(first.name.assign("Fixture 7.102"));
    first.frequency_hz = 7'102'000U;
    first.tx_allowed = true;
    REQUIRE(settings.channels.push_back(first));
    Channel second{};
    REQUIRE(second.id.assign("ch2"));
    REQUIRE(second.name.assign("Other 7.185"));
    second.frequency_hz = 7'185'000U;
    REQUIRE(settings.channels.push_back(second));
    Group group{};
    REQUIRE(group.id.assign("scan"));
    REQUIRE(group.name.assign("Station scan"));
    REQUIRE(group.channel_indices.push_back(0U));
    REQUIRE(group.channel_indices.push_back(1U));
    group.dwell_ms = 30'000U;
    group.tx_allowed = true;
    group.sounding_allowed = true;
    REQUIRE(settings.groups.push_back(group));
    settings.selected_group = 0U;
    settings.sounding_seconds = 30U;
    settings.call_scan_seconds = 30U;
    return settings;
}

// One refused record: what is wrong, the wire field the validator names, and
// the channel or group it names.
struct Fault
{
    const char* what;
    void (*spoil)(Settings&);
    std::uint16_t field;
    std::string_view element;
};

constexpr std::array faults{
    Fault{"schema above the current one", [](Settings& s) { s.schema = 3U; }, 1U, ""},
    Fault{"schema zero", [](Settings& s) { s.schema = 0U; }, 1U, ""},
    Fault{"link timeout above an hour", [](Settings& s) { s.link_timeout_seconds = 3601U; }, 34U, ""},
    Fault{"link timeout a schema 1 record cannot carry",
          [](Settings& s)
          {
              s.schema = 1U;
              s.link_timeout_seconds = 60U;
          },
          34U, ""},
    Fault{"link timeout disabled in a schema 1 record",
          [](Settings& s)
          {
              s.schema = 1U;
              s.link_timeout_seconds = 0U;
          },
          34U, ""},
    Fault{"profile id", [](Settings& s) { REQUIRE(s.profile_id.assign("not valid")); }, 2U, ""},
    Fault{"profile name of spaces", [](Settings& s) { REQUIRE(s.profile_name.assign("   ")); }, 3U, ""},
    Fault{"empty own address", [](Settings& s) { s.own.clear(); }, 4U, ""},
    Fault{"lower case own address", [](Settings& s) { REQUIRE(s.own.assign("kg7hf")); }, 4U, ""},
    Fault{"call scan time", [](Settings& s) { s.call_scan_seconds = 4U; }, 20U, ""},
    Fault{"sounding time", [](Settings& s) { s.sounding_seconds = 61U; }, 19U, ""},
    Fault{"park out of range", [](Settings& s) { s.parked_tx_hz = 1'000U; }, 18U, ""},
    Fault{"channel id repeated", [](Settings& s) { REQUIRE(s.channels.values()[1].id.assign("ch1")); }, 6U, "ch1"},
    Fault{"channel id characters", [](Settings& s) { REQUIRE(s.channels.values()[0].id.assign("a b")); }, 6U, ""},
    Fault{"channel name malformed UTF-8", [](Settings& s) { REQUIRE(s.channels.values()[0].name.assign("\xC3\x28")); }, 7U, "ch1"},
    Fault{"channel name truncated UTF-8", [](Settings& s) { REQUIRE(s.channels.values()[0].name.assign("ab\xE2\x82")); }, 7U, "ch1"},
    Fault{"channel name overlong UTF-8", [](Settings& s) { REQUIRE(s.channels.values()[0].name.assign("\xC0\xAF")); }, 7U, "ch1"},
    Fault{"channel name surrogate", [](Settings& s) { REQUIRE(s.channels.values()[0].name.assign("\xED\xA0\x80")); }, 7U, "ch1"},
    Fault{"channel name control character", [](Settings& s) { REQUIRE(s.channels.values()[0].name.assign("a\tb")); }, 7U, "ch1"},
    Fault{"channel name DEL", [](Settings& s) { REQUIRE(s.channels.values()[0].name.assign("a\x7F")); }, 7U, "ch1"},
    Fault{"channel name of spaces", [](Settings& s) { REQUIRE(s.channels.values()[0].name.assign("    ")); }, 7U, "ch1"},
    Fault{"channel name empty", [](Settings& s) { s.channels.values()[0].name.clear(); }, 7U, "ch1"},
    Fault{"channel frequency zero", [](Settings& s) { s.channels.values()[0].frequency_hz = 0U; }, 8U, "ch1"},
    Fault{"channel frequency above 54 MHz", [](Settings& s) { s.channels.values()[1].frequency_hz = 54'000'001U; }, 8U, "ch2"},
    Fault{"channel frequency repeated", [](Settings& s) { s.channels.values()[1].frequency_hz = 7'102'000U; }, 8U, "ch2"},
    Fault{"group id characters", [](Settings& s) { REQUIRE(s.groups.values()[0].id.assign("a/b")); }, 11U, ""},
    Fault{"group name empty", [](Settings& s) { s.groups.values()[0].name.clear(); }, 12U, "scan"},
    Fault{"group name malformed UTF-8", [](Settings& s) { REQUIRE(s.groups.values()[0].name.assign("\x80")); }, 12U, "scan"},
    Fault{"group dwell zero", [](Settings& s) { s.groups.values()[0].dwell_ms = 0U; }, 14U, "scan"},
    Fault{"group dwell above a minute", [](Settings& s) { s.groups.values()[0].dwell_ms = 60'001U; }, 14U, "scan"},
    Fault{"group member out of range", [](Settings& s) { REQUIRE(s.groups.values()[0].channel_indices.push_back(5U)); }, 13U, "scan"},
    Fault{"group member repeated", [](Settings& s) { REQUIRE(s.groups.values()[0].channel_indices.push_back(0U)); }, 13U, "scan"},
    Fault{"loss policy outside the defined values", [](Settings& s) { s.loss_policy = static_cast<LossPolicy>(4U); }, 23U, ""},
    Fault{"selected group missing", [](Settings& s) { s.selected_group = 3U; }, 17U, ""},
    Fault{"park inside the selected group", [](Settings& s) { s.parked_tx_hz = 7'185'000U; }, 18U, "scan"},
};

} // namespace

TEST_CASE("The validator accepts a complete station record", "[remote-ale-p2][settings]")
{
    const auto check = validate_settings(accepted_record());
    CHECK(check.ok());
    CHECK(check.errors.empty());
}

TEST_CASE("The link timeout is disabled, or from 1 to 3600 seconds, and a schema 1 record means the default", "[remote-ale-p2][settings][link-timeout]")
{
    auto settings = accepted_record();
    CHECK(settings.schema == 2U);
    CHECK(settings.link_timeout_seconds == 30U); // the default of a record nobody set
    for (const auto seconds : {0U, 1U, 29U, 30U, 3600U})
    {
        INFO(seconds);
        settings.link_timeout_seconds = seconds;
        CHECK(validate_settings(settings).ok());
    }
    // The record of a station or a file from before the setting existed.
    auto earlier = accepted_record();
    earlier.schema = 1U;
    CHECK(validate_settings(earlier).ok());
}

TEST_CASE("The validator accepts what the wire allows and the old check refused or never saw", "[remote-ale-p2][settings]")
{
    auto settings = accepted_record();
    // Well-formed UTF-8 of one, two, three and four bytes, with an inner space.
    REQUIRE(settings.channels.values()[0].name.assign("A \xC3\xA9 \xE2\x82\xAC \xF0\x9F\x93\xBB"));
    // No channel, no group and no selection is a valid inactive configuration.
    Settings empty{};
    REQUIRE(empty.profile_id.assign("p"));
    REQUIRE(empty.profile_name.assign("n"));
    REQUIRE(empty.own.assign("A"));
    empty.sounding_seconds = 5U;
    empty.call_scan_seconds = 60U;
    CHECK(validate_settings(settings).ok());
    CHECK(validate_settings(empty).ok());
    // A group may be empty; the parked frequency may sit outside the selected group.
    settings.groups.values()[0].channel_indices.clear();
    settings.parked_tx_hz = 7'185'000U;
    CHECK(validate_settings(settings).ok());
}

TEST_CASE("Each fault is refused with its own wire field and the channel or group it concerns", "[remote-ale-p2][settings]")
{
    const auto& fault = faults[static_cast<std::size_t>(GENERATE(Catch::Generators::range(0, static_cast<int>(faults.size()))))];
    INFO(fault.what);
    auto settings = accepted_record();
    fault.spoil(settings);

    const auto check = validate_settings(settings);
    REQUIRE_FALSE(check.ok());
    CHECK(check.status == Status::invalid);
    CHECK(std::string_view{check.reason}.size() > 10U);
    REQUIRE(check.errors.size() == 1U);
    const auto& error = check.errors.values()[0];
    CHECK(error.field == fault.field);
    CHECK(error.status == Status::invalid);
    if (fault.element.empty())
    {
        // An offending ID that breaks the ID grammar cannot be named as an
        // element; the field and member still say where it is.
        CHECK_FALSE(error.element.has_value());
    }
    else
    {
        REQUIRE(error.element.has_value());
        CHECK(error.element->view() == fault.element);
    }
}

TEST_CASE("Repeated group names are refused for the later group", "[remote-ale-p2][settings]")
{
    auto settings = accepted_record();
    Group second = settings.groups.values()[0];
    REQUIRE(second.id.assign("other"));
    REQUIRE(settings.groups.push_back(second));
    const auto check = validate_settings(settings);
    REQUIRE_FALSE(check.ok());
    REQUIRE(check.errors.size() == 1U);
    CHECK(check.errors.values()[0].field == 12U);
    CHECK(check.errors.values()[0].element->view() == "other");
    CHECK(check.errors.values()[0].member == std::uint8_t{1U});
}

TEST_CASE("A record with several faults reports the first in the order the standalone checks ran", "[remote-ale-p2][settings]")
{
    auto settings = accepted_record();
    settings.channels.values()[1].frequency_hz = 54'000'001U; // a later fault
    settings.groups.values()[0].dwell_ms = 0U;                // a middle fault
    settings.call_scan_seconds = 1U;                          // the first fault
    auto check = validate_settings(settings);
    REQUIRE(check.errors.size() == 1U);
    CHECK(check.errors.values()[0].field == 20U);
    settings.call_scan_seconds = 30U;
    check = validate_settings(settings);
    CHECK(check.errors.values()[0].field == 14U);
    settings.groups.values()[0].dwell_ms = 1U;
    check = validate_settings(settings);
    CHECK(check.errors.values()[0].field == 8U);
}

TEST_CASE("The name and ID rules are exposed for the codec and the presenter", "[remote-ale-p2][settings]")
{
    CHECK(is_valid_name("Net", 127U));
    CHECK_FALSE(is_valid_name("", 127U));
    CHECK_FALSE(is_valid_name("abcd", 3U));
    CHECK(is_valid_id("ch_1-a.b"));
    CHECK_FALSE(is_valid_id(""));
    CHECK_FALSE(is_valid_id("a b"));
    CHECK_FALSE(is_valid_id("\xC3\xA9"));
}

} // namespace modem_test
