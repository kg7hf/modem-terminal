/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Reporting preferences persist identity and the future-live automatic option.
// The codec performs no sending, and errors never rewrite what is on disk.
#include "reporting_settings_store.hpp"

#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

namespace
{

using modem_app::terminal::load_reporting_settings;
using modem_app::terminal::ReportingSettingsDraft;
using modem_app::terminal::save_reporting_settings;

[[nodiscard]] std::string read_all(const std::filesystem::path& path)
{
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

TEST_CASE("reporting preferences round trip, defaults and the empty no-op", "[standalone-terminal][standalone-st11]")
{
    modem_system_test::ScratchDirectory scratch{"reporting-prefs-roundtrip"};
    const auto path = scratch.path() / "reporting.txt";

    const ReportingSettingsDraft configured{"KG7HF/P", "modem terminal", true};
    REQUIRE(save_reporting_settings(path, configured).is_ok());
    const auto loaded = load_reporting_settings(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value() == configured);
    CHECK(read_all(path) == "modem-terminal reporting v2\nKG7HF/P\nmodem terminal\n1\n");

    // The unconfigured default round trips too: an empty reporter is legal
    // and stays exactly empty, never guessed or invented.
    const ReportingSettingsDraft unconfigured{"", "marker only"};
    REQUIRE(save_reporting_settings(path, unconfigured).is_ok());
    const auto reloaded = load_reporting_settings(path);
    REQUIRE(reloaded.has_value());
    CHECK(reloaded.value() == unconfigured);

    const auto absent = load_reporting_settings(scratch.path() / "never-written.txt");
    REQUIRE(absent.has_value());
    CHECK(absent.value() == ReportingSettingsDraft{});
    CHECK_FALSE(absent.value().automatic_send);
    CHECK(save_reporting_settings(std::filesystem::path{}, configured).is_ok()); // valid no-op

    // The field rules hold at save, before any byte reaches the disk.
    const auto durable = read_all(path);
    for (const auto& bad : {ReportingSettingsDraft{"", "", true},                          // automatic requires configured reporter
                            ReportingSettingsDraft{"kg7hf", ""},                           // lowercase is not normalized, it is refused
                            ReportingSettingsDraft{"TOOLONGREPORTER1", ""},                // 16 characters
                            ReportingSettingsDraft{"KG7HF", std::string{"tab\tmarker"}},   // control character
                            ReportingSettingsDraft{"KG7HF", "sixteen chars!!!"},           // 16-character marker
                            ReportingSettingsDraft{"REPORTER15CHAR/", "MARKER15CHARS!!"}}) // 15 + separator + 15 = 31 wire characters
    {
        CHECK_FALSE(save_reporting_settings(path, bad).is_ok());
        CHECK_FALSE(save_reporting_settings(std::filesystem::path{}, bad).is_ok()); // the no-op judges too
    }
    CHECK(read_all(path) == durable);
}

TEST_CASE("malformed, truncated or trailing content never rewrites the file", "[standalone-terminal][standalone-st11]")
{
    modem_system_test::ScratchDirectory scratch{"reporting-prefs-malformed"};
    const auto path = scratch.path() / "reporting.txt";

    for (const auto* content : {"not a reporting file\n",                               // wrong header
                                "modem-terminal reporting v1\n",                        // missing reporter line
                                "modem-terminal reporting v1\nKG7HF\n",                 // missing marker line
                                "modem-terminal reporting v1\nKG7HF\nmarker\nextra\n",  // trailing content
                                "modem-terminal reporting v1\nkg7hf\nmarker\n",         // rule-breaking reporter
                                "modem-terminal reporting v1\nKG7HF\nbad\x01marker\n", // control character
                                "modem-terminal reporting v2\nKG7HF\nmarker\n",
                                "modem-terminal reporting v2\nKG7HF\nmarker\n2\n",
                                "modem-terminal reporting v2\nKG7HF\nmarker\ntrue\n",
                                "modem-terminal reporting v2\n\nmarker\n1\n",
                                "modem-terminal reporting v2\nKG7HF\nmarker\n1\nextra\n"})
    {
        {
            std::ofstream file{path, std::ios::binary};
            file << content;
        }
        const auto before = read_all(path);
        const auto loaded = load_reporting_settings(path);
        REQUIRE_FALSE(loaded.has_value());
        CHECK(read_all(path) == before); // the load touched nothing
    }
}

TEST_CASE("legacy reporting preferences load with automatic sending off and remain unchanged", "[standalone-terminal][standalone-st11]")
{
    modem_system_test::ScratchDirectory scratch{"reporting-prefs-v1"};
    const auto path = scratch.path() / "reporting.txt";
    {
        std::ofstream file{path, std::ios::binary};
        file << "modem-terminal reporting v1\nKG7HF\nHFN\n";
    }
    const auto original = read_all(path);
    const auto loaded = load_reporting_settings(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value().reporter == "KG7HF");
    CHECK(loaded.value().marker == "HFN");
    CHECK_FALSE(loaded.value().automatic_send);
    CHECK(read_all(path) == original);
    REQUIRE(save_reporting_settings(path, loaded.value()).is_ok());
    CHECK(read_all(path) == "modem-terminal reporting v2\nKG7HF\nHFN\n0\n");
}
} // namespace
