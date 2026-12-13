/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Focused codec acceptance for the audio settings store alone: the monitor
// listening preference (volume, mute) persists beside the device draft and
// software levels. Pure file codec — no controller, device or endpoint is
// involved and no monitor state is started here.
#include "audio_settings_store.hpp"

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

TEST_CASE("Monitor preferences persist with legacy defaults and strict validation", "[standalone-terminal][monitor-prefs]")
{
    const modem_system_test::ScratchDirectory directory{"monitor preference settings"};
    const auto path = directory.path() / "audio.conf";

    // Old v1 and v2 files load the 100/unmuted default without a rewrite.
    const std::string legacy1{"audio-settings-1\n0\n0\n0\n0\n0\n0\n"};
    {
        std::ofstream output{path};
        output << legacy1;
    }
    auto loaded = load_audio_settings(path);
    REQUIRE(loaded);
    CHECK(loaded->monitor.volume_percent == 100U);
    CHECK_FALSE(loaded->monitor.muted);
    {
        std::ifstream unchanged{path};
        CHECK(std::string{std::istreambuf_iterator<char>{unchanged}, {}} == legacy1);
    }
    const std::string legacy2{"audio-settings-2\n0\n0\n0\n0\n0\n0\n1234 5678\n"};
    {
        std::ofstream output{path};
        output << legacy2;
    }
    loaded = load_audio_settings(path);
    REQUIRE(loaded);
    CHECK(loaded->levels.rx == 1234U);
    CHECK(loaded->levels.tx == 5678U);
    CHECK(loaded->monitor.volume_percent == 100U);
    CHECK_FALSE(loaded->monitor.muted);
    {
        std::ifstream unchanged{path};
        CHECK(std::string{std::istreambuf_iterator<char>{unchanged}, {}} == legacy2);
    }

    // New roundtrip including zero volume and mute; the device draft and
    // RX/TX scalars ride along untouched, and the LATEST values win.
    REQUIRE(save_audio_settings(path, loaded->settings, {2345U, 6789U}, {0U, true}) == ModuleStatus::ok);
    auto restored = load_audio_settings(path);
    REQUIRE(restored);
    CHECK(restored->monitor.volume_percent == 0U);
    CHECK(restored->monitor.muted);
    CHECK(restored->levels.rx == 2345U);
    CHECK(restored->levels.tx == 6789U);
    CHECK(restored->settings.source_kind == AudioSourceKind::file);
    REQUIRE(save_audio_settings(path, restored->settings, {2345U, 6789U}, {47U, false}) == ModuleStatus::ok);
    restored = load_audio_settings(path);
    REQUIRE(restored);
    CHECK(restored->monitor.volume_percent == 47U);
    CHECK_FALSE(restored->monitor.muted);

    // Out-of-range volume is rejected on save with the stored file left
    // untouched, and on load; a malformed mute flag is rejected too.
    CHECK(save_audio_settings(path, restored->settings, {}, {101U, false}) == ModuleStatus::invalid);
    CHECK(load_audio_settings(path)->monitor.volume_percent == 47U);
    {
        std::ofstream invalid{path};
        invalid << "audio-settings-3\n0\n0\n0\n0\n0\n0\n5 5\n101 0\n";
    }
    auto rejected = load_audio_settings(path);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error() == ModuleStatus::invalid);
    {
        std::ofstream invalid{path};
        invalid << "audio-settings-3\n0\n0\n0\n0\n0\n0\n5 5\n50 2\n";
    }
    rejected = load_audio_settings(path);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error() == ModuleStatus::invalid);
}

} // namespace
} // namespace modem_test
