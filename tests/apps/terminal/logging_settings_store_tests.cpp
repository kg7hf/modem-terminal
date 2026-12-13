/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Logging preferences persistence: severity, category and the remembered
// destination round trip through the atomic writer; file_enabled is session
// state and ALWAYS loads false, so a restart never rearms a log file; errors
// never rewrite what is on disk.
#include "logging_settings_store.hpp"

#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

namespace
{

using modem::common::DiagnosticCategory;
using modem::common::DiagnosticLevel;
using modem_app::terminal::load_logging_settings;
using modem_app::terminal::LoggingSettingsDraft;
using modem_app::terminal::save_logging_settings;

[[nodiscard]] std::string read_all(const std::filesystem::path& path)
{
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

TEST_CASE("logging preferences round trip and a restart never rearms the file", "[standalone-terminal][standalone-st09b]")
{
    modem_system_test::ScratchDirectory scratch{"logging-prefs-roundtrip"};
    const auto path = scratch.path() / "logging.txt";

    LoggingSettingsDraft armed{};
    armed.level = DiagnosticLevel::debug;
    armed.category = DiagnosticCategory::session;
    armed.file_enabled = true; // session state: saved as a DESTINATION only
    // A u8 literal, so the round trip proves the INTENDED filename and never
    // an ACP transcoding of the source file.
    armed.path = scratch.path() / std::filesystem::path{u8"logs mit spaces"} / std::filesystem::path{u8"sitzung-日誌 übung.log"};
    REQUIRE(save_logging_settings(path, armed).is_ok());

    const auto restarted = load_logging_settings(path);
    REQUIRE(restarted.has_value());
    CHECK(restarted.value().level == DiagnosticLevel::debug);
    CHECK(restarted.value().category == DiagnosticCategory::session);
    CHECK_FALSE(restarted.value().file_enabled); // NEVER rearmed by a restart
    CHECK(restarted.value().path == armed.path); // the full UTF-8 path, spaces and all

    // A missing file is the defaulted draft; an empty save path is a no-op.
    const auto absent = load_logging_settings(scratch.path() / "never-written.txt");
    REQUIRE(absent.has_value());
    CHECK(absent.value() == LoggingSettingsDraft{});
    CHECK(save_logging_settings(std::filesystem::path{}, armed).is_ok());

    // An empty destination survives too: preferences without a file history.
    LoggingSettingsDraft pathless{};
    pathless.level = DiagnosticLevel::error;
    REQUIRE(save_logging_settings(path, pathless).is_ok());
    const auto reloaded = load_logging_settings(path);
    REQUIRE(reloaded.has_value());
    CHECK(reloaded.value() == pathless);
}

TEST_CASE("malformed, wrong-version or out-of-range content never rewrites the file", "[standalone-terminal][standalone-st09b]")
{
    modem_system_test::ScratchDirectory scratch{"logging-prefs-malformed"};
    const auto path = scratch.path() / "logging.txt";

    for (const auto* content : {"not a logging file\n", "modem-terminal logging v1\n9 1\nx.log\n", "modem-terminal logging v1\n1 42\nx.log\n", "modem-terminal logging v1\nbroken\nx.log\n",
                                "modem-terminal logging v1\n1 2\n\xFF\xFE bad bytes\n",        // a corrupt destination byte REPORTS, never terminates
                                "modem-terminal logging v1\n1 2\nx.log\nunexpected trailer\n", // trailing content is corruption, not ignored
                                "modem-terminal logging v1\n1 2\n"})                           // a truncated file is missing its destination line
    {
        {
            std::ofstream file{path, std::ios::binary};
            file << content;
        }
        const auto before = read_all(path);
        const auto loaded = load_logging_settings(path);
        REQUIRE_FALSE(loaded.has_value());
        CHECK(read_all(path) == before); // the load touched nothing
    }

    // An invalid draft is refused before any byte reaches the disk, and the
    // previous durable values stay exactly as written.
    LoggingSettingsDraft good{};
    good.level = DiagnosticLevel::warning;
    good.category = DiagnosticCategory::host;
    REQUIRE(save_logging_settings(path, good).is_ok());
    const auto durable = read_all(path);
    LoggingSettingsDraft forged{};
    forged.level = static_cast<DiagnosticLevel>(250U);
    CHECK_FALSE(save_logging_settings(path, forged).is_ok());
    CHECK(read_all(path) == durable);
    // The empty-path no-op means "a valid draft with nowhere configured":
    // the same forged draft is refused there too, for consistent semantics.
    CHECK_FALSE(save_logging_settings(std::filesystem::path{}, forged).is_ok());

    // A destination the one-line format cannot carry is refused before the
    // disk: the line format cannot preserve an embedded line break.
    LoggingSettingsDraft unlineable{};
    unlineable.path = std::filesystem::path{"logs"} / "evil\nname.log";
    CHECK_FALSE(save_logging_settings(path, unlineable).is_ok());
    CHECK(read_all(path) == durable);

    const auto still = load_logging_settings(path);
    REQUIRE(still.has_value());
    CHECK(still.value() == good);
}

} // namespace
