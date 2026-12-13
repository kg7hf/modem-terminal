/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/station_profile_store.hpp"

#include "modem/common/status.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace modem_test
{
namespace
{

using ::modem::common::StatusCode;
using modem_app::terminal::StationDraft;

// Each case uses a distinct name inside the CTest working directory, so
// parallel host/CI builds never collide on a shared global temp path.
std::filesystem::path temp_file(const char* name)
{
    return std::filesystem::current_path() / name;
}

void write_file(const std::filesystem::path& path, std::string_view text)
{
    std::FILE* file = std::fopen(path.string().c_str(), "wb");
    REQUIRE(file != nullptr);
    REQUIRE(std::fwrite(text.data(), 1U, text.size(), file) == text.size());
    REQUIRE(std::fclose(file) == 0);
}

std::string read_file(const std::filesystem::path& path)
{
    std::FILE* file = std::fopen(path.string().c_str(), "rb");
    REQUIRE(file != nullptr);
    std::string text(64U * 1024U, '\0');
    const auto count = std::fread(text.data(), 1U, text.size(), file);
    REQUIRE(std::fclose(file) == 0);
    text.resize(count);
    return text;
}

// A real legacy-shaped operational profile: live source, bindings, a channel,
// a scan list and selections. Exactly the native v1 format.
constexpr std::string_view legacy_profile = "format=modem-ale-station\n"
                                            "version=1\n"
                                            "name=Bench station\n"
                                            "own_address=KG7HF\n"
                                            "input_identity=usb-audio\n"
                                            "radio_identity=ic9100\n"
                                            "selected_channel_id=ch1\n"
                                            "selected_scan_list_id=sl1\n"
                                            "source_kind=live\n"
                                            "channel_count=1\n"
                                            "scan_list_count=1\n"
                                            "channel=ch1\tForty meters\t7102000\tUSB\ttrue\tfalse\n"
                                            "scan_list=sl1\tBench\t200\tch1\n";

TEST_CASE("station draft roundtrips through the native store", "[standalone-terminal][standalone-st05a]")
{
    const auto path = temp_file("st05a-roundtrip.profile");
    const StationDraft draft{"Bench station", "KG7HF", 28312500U, 20U, 35U};
    REQUIRE(modem_app::terminal::save_station_draft(path, draft).is_ok());

    const auto text = read_file(path);
    CHECK(text.find("version=6\n") != std::string::npos);
    CHECK(text.find("sounding_duration_s=20\n") != std::string::npos);
    CHECK(text.find("call_scan_duration_s=35\n") != std::string::npos);
    CHECK(text.find("declared_frequency_hz=28312500\n") != std::string::npos);
    CHECK(text.find("source_kind=replay\n") != std::string::npos);
    CHECK(text.find("channel=") == std::string::npos);

    const auto loaded = modem_app::terminal::load_station_draft(path);
    REQUIRE(loaded);
    CHECK(loaded.value() == draft);
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("older station drafts default call scan time without rewriting until Apply", "[standalone-terminal][standalone-st05a]")
{
    const auto path = temp_file("st05a-v1.profile");
    const StationDraft draft{"Session", "ABC", std::nullopt, 35U, 20U};
    const std::string v1 = "format=modem-ale-station\n"
                           "version=1\n"
                           "name=Session\n"
                           "own_address=ABC\n"
                           "input_identity=\n"
                           "radio_identity=\n"
                           "selected_channel_id=\n"
                           "selected_scan_list_id=\n"
                           "source_kind=replay\n"
                           "channel_count=0\n"
                           "scan_list_count=0\n";
    for (const auto version : {1U, 2U, 4U, 5U})
    {
        auto text = v1;
        text.replace(text.find("version=1"), 9U, "version=" + std::to_string(version));
        if (version == 2U) { text += "declared_frequency_hz=7102000\n"; }
        if (version == 4U) { text += "radio_policy=0\tfalse\t5000\n"; }
        if (version == 5U) { text += "sounding_duration_s=35\n"; }
        write_file(path, text);
        const auto loaded = modem_app::terminal::load_station_draft(path);
        REQUIRE(loaded);
        CHECK(loaded.value().sounding_duration_s == (version == 5U ? 35U : 30U));
        CHECK(loaded.value().call_scan_duration_s == 30U);
        CHECK(read_file(path) == text);
    }
    REQUIRE(modem_app::terminal::save_station_draft(path, draft).is_ok());
    CHECK(read_file(path).find("version=6\ncall_scan_duration_s=20\nsounding_duration_s=35\n") != std::string::npos);
    const auto loaded = modem_app::terminal::load_station_draft(path);
    REQUIRE(loaded);
    CHECK(loaded.value() == draft);
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("invalid replacement preserves the previous valid profile", "[standalone-terminal][standalone-st05a]")
{
    const auto path = temp_file("st05a-preserve.profile");
    const StationDraft valid{"Bench station", "KG7HF", 7102000U};
    REQUIRE(modem_app::terminal::save_station_draft(path, valid).is_ok());

    // The incomplete default draft (empty own address) rejects, like Apply.
    CHECK(modem_app::terminal::save_station_draft(path, StationDraft{}).code == StatusCode::invalid_configuration);
    CHECK(modem_app::terminal::save_station_draft(path, StationDraft{"   ", "KG7HF", std::nullopt}).code == StatusCode::invalid_configuration);
    CHECK(modem_app::terminal::save_station_draft(path, StationDraft{"Bench", "kg7hf!", std::nullopt}).code == StatusCode::invalid_configuration);
    CHECK(modem_app::terminal::save_station_draft(path, StationDraft{"Bench", "KG7HF", 0U}).code == StatusCode::invalid_configuration);

    auto bad_duration = valid;
    for (const auto duration : {4U, 61U})
    {
        const auto before = read_file(path);
        bad_duration = valid;
        bad_duration.sounding_duration_s = duration;
        CHECK_FALSE(modem_app::terminal::save_station_draft(path, bad_duration).is_ok());
        CHECK(read_file(path) == before);
        bad_duration = valid;
        bad_duration.call_scan_duration_s = duration;
        CHECK_FALSE(modem_app::terminal::save_station_draft(path, bad_duration).is_ok());
        CHECK(read_file(path) == before);
    }
    const auto loaded = modem_app::terminal::load_station_draft(path);
    REQUIRE(loaded);
    CHECK(loaded.value() == valid);
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("operational profiles reject native load and reduce through import", "[standalone-terminal][standalone-st05a]")
{
    const auto path = temp_file("st05a-legacy.profile");
    for (unsigned version = 1U; version <= 6U; ++version)
    {
        auto text = std::string{legacy_profile};
        text.replace(text.find("version=1"), 9U, "version=" + std::to_string(version));
        if (version == 2U) { text += "declared_frequency_hz=7102000\n"; }
        if (version == 3U)
        {
            const std::string old_list = "scan_list=sl1\tBench\t200\tch1";
            text.replace(text.find(old_list), old_list.size(), "scan_group=sl1\tBench\t200\ttrue\ttrue\tch1");
        }
        if (version == 4U) { text += "radio_policy=0\tfalse\t5000\n"; }
        if (version >= 5U) { text += "sounding_duration_s=35\n"; }
        if (version == 6U) { text += "call_scan_duration_s=45\n"; }
        write_file(path, text);
        const auto rejected = modem_app::terminal::load_station_draft(path);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().code == StatusCode::unavailable);
        const auto imported = modem_app::terminal::import_legacy_station_draft(path);
        REQUIRE(imported);
        CHECK(imported.value() == StationDraft{"Bench station", "KG7HF", std::nullopt});
        CHECK(imported.value().sounding_duration_s == 30U);
        CHECK(read_file(path) == text);
    }
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("version and metadata must match exactly", "[standalone-terminal][standalone-st05a]")
{
    const auto path = temp_file("st05a-version.profile");

    // A version-1 profile carrying the metadata field fails.
    std::string v1_with_field{"format=modem-ale-station\nversion=1\nname=Session\nown_address=ABC\ninput_identity=\nradio_identity=\n"
                              "selected_channel_id=\nselected_scan_list_id=\nsource_kind=replay\ndeclared_frequency_hz=7102000\n"
                              "channel_count=0\nscan_list_count=0\n"};
    write_file(path, v1_with_field);
    CHECK_FALSE(modem_app::terminal::load_station_draft(path));

    // A version-2 profile missing the metadata field fails.
    std::string v2_missing{"format=modem-ale-station\nversion=2\nname=Session\nown_address=ABC\ninput_identity=\nradio_identity=\n"
                           "selected_channel_id=\nselected_scan_list_id=\nsource_kind=replay\nchannel_count=0\nscan_list_count=0\n"};
    write_file(path, v2_missing);
    CHECK_FALSE(modem_app::terminal::load_station_draft(path));

    // Malformed input propagates the codec's explicit failure.
    write_file(path, "not a profile\n");
    CHECK_FALSE(modem_app::terminal::load_station_draft(path));
    REQUIRE(std::filesystem::remove(path));
}

} // namespace
} // namespace modem_test
