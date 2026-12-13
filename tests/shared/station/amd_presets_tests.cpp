/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Focused acceptance for the AMD preset store alone: named composer texts
// persist through the shared codec and the exact core AMD validator. Pure
// file and validation work — nothing here sends, calls or touches a device.
#include "shared/station/amd_presets.hpp"

#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <iterator>
#include <string>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

TEST_CASE("AMD presets roundtrip with exact validation and preserved files", "[standalone-terminal][amd-presets]")
{
    const modem_system_test::ScratchDirectory directory{"amd preset store"};
    const auto path = directory.path() / "amd-presets.conf";

    // A missing file and an empty path are an empty list, not an error.
    const auto missing = load_amd_presets(path);
    REQUIRE(missing.has_value());
    CHECK(missing.value().empty());
    const auto pathless = load_amd_presets({});
    REQUIRE(pathless.has_value());
    CHECK(pathless.value().empty());

    // Roundtrip with boundary characters: the AMD set's edges survive
    // exactly (space, '!', digits, '@', uppercase, '_'), quotes included,
    // and nothing is case-converted or truncated.
    const AmdPresets presets{{"Caf\xC3\xA9", " !09@AZ_"}, {"Grid \"DN06\"", "QTH GRID DN06 PWR 100W"},
                             {std::string(63U, 'N'), std::string(90U, 'M')}};
    REQUIRE(save_amd_presets(path, presets).is_ok());
    const auto loaded = load_amd_presets(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value() == presets);

    // One validation, one reason, reused by save: capacity, name rules,
    // uniqueness and the exact core text validator.
    CHECK_FALSE(validate_amd_presets(AmdPresets(amd_preset_capacity + 1U, {"N", "TEXT"})).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{"", "TEXT"}}).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{"   ", "TEXT"}}).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{std::string(64U, 'N'), "TEXT"}}).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{"TAB\tNAME", "TEXT"}}).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{"A", "TEXT"}, {"A", "OTHER"}}).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{"A", ""}}).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{"A", "lowercase"}}).is_ok());
    CHECK_FALSE(validate_amd_presets(AmdPresets{{"A", std::string(91U, 'M')}}).is_ok());
    CHECK(validate_amd_presets(AmdPresets{{"A", std::string(90U, 'M')}}).is_ok());

    // A refused draft writes nothing: the stored file stays byte-identical.
    std::string before;
    {
        std::ifstream stored{path};
        before.assign(std::istreambuf_iterator<char>{stored}, {});
    }
    CHECK_FALSE(save_amd_presets(path, AmdPresets{{"A", "lowercase"}}).is_ok());
    {
        std::ifstream stored{path};
        CHECK(std::string{std::istreambuf_iterator<char>{stored}, {}} == before);
    }

    // A malformed file is an error and is preserved unchanged, never
    // rewritten by a load.
    const std::string malformed{"amd-presets-1\n2\n\"ONLY ONE\" \"TEXT\"\n"};
    {
        std::ofstream output{path};
        output << malformed;
    }
    const auto rejected = load_amd_presets(path);
    REQUIRE_FALSE(rejected.has_value());
    {
        std::ifstream stored{path};
        CHECK(std::string{std::istreambuf_iterator<char>{stored}, {}} == malformed);
    }
    // In-file rule violations are malformed too (lowercase text).
    {
        std::ofstream output{path};
        output << "amd-presets-1\n1\n\"A\" \"bad text\"\n";
    }
    CHECK_FALSE(load_amd_presets(path).has_value());

    const std::string invalid_utf8{"amd-presets-1\n1\n\"\xFF\" \"TEXT\"\n"};
    {
        std::ofstream output{path, std::ios::binary};
        output << invalid_utf8;
    }
    CHECK_FALSE(load_amd_presets(path).has_value());
    {
        std::ifstream stored{path, std::ios::binary};
        CHECK(std::string{std::istreambuf_iterator<char>{stored}, {}} == invalid_utf8);
    }

    // Deleting the last preset survives a restart: an empty LIST saved to a
    // real path persists as an empty list (only an empty PATH is a no-op).
    REQUIRE(save_amd_presets(path, AmdPresets{}).is_ok());
    const auto emptied = load_amd_presets(path);
    REQUIRE(emptied.has_value());
    CHECK(emptied.value().empty());

    // An empty path is a valid no-op save, like the audio store.
    CHECK(save_amd_presets({}, presets).is_ok());
}

} // namespace
} // namespace modem_test
