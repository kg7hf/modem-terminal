/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/station_profile.hpp"
#include "platform/file_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace modem_test
{
using namespace ::modem_app;
using ::modem::common::Status;
using ::modem::common::StatusCode;

namespace
{
class ProfileDirectory
{
public:
    ProfileDirectory()
    {
        std::error_code error;
        const auto temporary = std::filesystem::temp_directory_path(error);
        REQUIRE_FALSE(error);
        path = temporary / ("modem-ale-profile-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        REQUIRE(std::filesystem::create_directory(path, error));
        REQUIRE_FALSE(error);
    }
    ~ProfileDirectory() noexcept
    {
        std::error_code ignored;
        static_cast<void>(std::filesystem::remove_all(path, ignored));
    }
    ProfileDirectory(const ProfileDirectory&) = delete;
    ProfileDirectory& operator=(const ProfileDirectory&) = delete;
    ProfileDirectory(ProfileDirectory&&) = delete;
    ProfileDirectory& operator=(ProfileDirectory&&) = delete;
    std::filesystem::path path{};
};

[[nodiscard]] AleStationProfile example_profile()
{
    AleStationProfile profile{};
    profile.name = "Shared channels";
    profile.own_address = "ABCDEF123456789";
    profile.source_kind = AleSourceKind::live;
    profile.input_identity = "unavailable input preference";
    profile.radio_identity = "unavailable radio preference";
    profile.channels = {{"day", "Day channel", 14'109'000U, AleChannelMode::usb, true, false}, {"night", "Night channel", 7'104'500U, AleChannelMode::usb, false, true}};
    profile.scan_lists = {{"primary", "Primary", {"day", "night"}, 500U}, {"backup", "Backup", {"night", "day"}, 250U}};
    profile.selected_channel_id = "day";
    profile.selected_scan_list_id = "primary";
    return profile;
}

void write_raw(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream stream{path, std::ios::binary | std::ios::trunc};
    REQUIRE(stream.good());
    stream << text;
    stream.close();
    REQUIRE_FALSE(stream.fail());
}

[[nodiscard]] std::string read_raw(const std::filesystem::path& path)
{
    std::ifstream stream{path, std::ios::binary};
    REQUIRE(stream.good());
    return {std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
}

[[nodiscard]] std::string replace_once(std::string text, std::string_view from, std::string_view to)
{
    const auto position = text.find(from);
    REQUIRE(position != std::string::npos);
    text.replace(position, from.size(), to);
    return text;
}
} // namespace

TEST_CASE("ALE profiles preserve full identity and shared ordered channels on reload", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / std::filesystem::path{u8"station-\u03b1.conf"};
    const auto original = example_profile();
    REQUIRE(save_ale_station_profile(path, original).is_ok());
    const auto loaded = load_ale_station_profile(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value() == original);
    CHECK(loaded.value().channels[1].transmit_permitted);
    CHECK_FALSE(loaded.value().channels[1].receive_permitted);
    // Loading stored live/TX preferences succeeds without binding a device or
    // obtaining any runtime TX permission; this module owns no such interface.
    CHECK(loaded.value().input_identity == "unavailable input preference");

    auto updated = original;
    updated.name = "Edited profile";
    REQUIRE(save_ale_station_profile(path, updated).is_ok());
    const auto reopened = load_ale_station_profile(path);
    REQUIRE(reopened.has_value());
    CHECK(reopened.value() == updated);
}

TEST_CASE("ALE scan group policies round-trip with shared IDs and legacy records", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    auto profile = example_profile();
    profile.declared_frequency_hz = 10145501U;
    profile.scan_lists[0].group_policy = AleScanListPolicy{true, false};
    profile.scan_lists.push_back({"empty", "Empty", {}, 1700U, AleScanListPolicy{false, false}});
    profile.selected_scan_list_id = "empty";
    REQUIRE(save_ale_station_profile(path, profile).is_ok());
    const auto loaded = load_ale_station_profile(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value() == profile);
    const auto raw = read_raw(path);
    CHECK(raw.find("version=3\n") != std::string::npos);
    CHECK(raw.find("scan_group=primary\tPrimary\t500\ttrue\tfalse\tday\tnight\n") != std::string::npos);
    CHECK(raw.find("scan_list=backup\tBackup\t250\tnight\tday\n") != std::string::npos);
    write_raw(path, replace_once(raw, "version=3\n", "version=2\n"));
    CHECK_FALSE(load_ale_station_profile(path).has_value());
    write_raw(path, replace_once(raw, "500\ttrue\tfalse", "500\tmaybe\tfalse"));
    CHECK_FALSE(load_ale_station_profile(path).has_value());
}

TEST_CASE("ALE radio policies preserve earlier profiles and round-trip explicit settings", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    for (unsigned version = 1U; version <= 4U; ++version)
    {
        CAPTURE(version);
        auto original = example_profile();
        if (version >= 2U)
        {
            original.declared_frequency_hz = 10'145'501U;
        }
        if (version == 3U)
        {
            original.scan_lists[0].group_policy = AleScanListPolicy{true, false};
        }
        if (version == 4U)
        {
            original.radio_policy = AleRadioOperatingPolicy{};
        }
        REQUIRE(save_ale_station_profile(path, original).is_ok());
        const auto before = read_raw(path);
        CHECK(before.find("version=" + std::to_string(version) + "\n") != std::string::npos);
        const auto loaded = load_ale_station_profile(path);
        REQUIRE(loaded.has_value());
        CHECK(loaded.value() == original);
        CHECK(loaded.value().radio_policy.has_value() == (version == 4U));
        CHECK_FALSE(loaded.value().sounding_duration_s.has_value());
        CHECK(read_raw(path) == before);
        REQUIRE(save_ale_station_profile(path, loaded.value()).is_ok());
        CHECK(read_raw(path) == before);
    }

    auto profile = example_profile();
    profile.radio_policy = AleRadioOperatingPolicy{};
    REQUIRE(save_ale_station_profile(path, profile).is_ok());
    const auto defaults = load_ale_station_profile(path);
    REQUIRE(defaults.has_value());
    CHECK(defaults.value() == profile);
    CHECK(read_raw(path).find("version=4\nradio_policy=0\tfalse\t5000\n") != std::string::npos);

    // Both inclusive boundaries, with retained recording metadata and groups.
    profile.declared_frequency_hz = 10'145'501U;
    profile.scan_lists[0].group_policy = AleScanListPolicy{true, false};
    profile.scan_lists.push_back({"empty", "Empty", {}, 80U, AleScanListPolicy{false, false}});
    for (const auto& [park, hold] : std::array{std::pair{1'800'000ULL, 1000U}, std::pair{54'000'000ULL, 20000U}})
    {
        profile.radio_policy = AleRadioOperatingPolicy{park, true, hold};
        REQUIRE(save_ale_station_profile(path, profile).is_ok());
        const auto loaded = load_ale_station_profile(path);
        REQUIRE(loaded.has_value());
        CHECK(loaded.value() == profile);
    }
}

TEST_CASE("ALE radio policy failures preserve saved and malformed file bytes", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    auto original = example_profile();
    original.radio_policy = AleRadioOperatingPolicy{};
    REQUIRE(save_ale_station_profile(path, original).is_ok());
    const auto before = read_raw(path);
    const std::array invalid_policies{
        AleRadioOperatingPolicy{0U, false, 5000U},
        AleRadioOperatingPolicy{1'799'999U, false, 5000U},
        AleRadioOperatingPolicy{54'000'001U, false, 5000U},
        AleRadioOperatingPolicy{original.channels[0].frequency_hz, true, 5000U},
        AleRadioOperatingPolicy{std::nullopt, false, 999U},
        AleRadioOperatingPolicy{std::nullopt, false, 1001U},
        AleRadioOperatingPolicy{std::nullopt, false, 20001U}};
    constexpr std::array<std::string_view, invalid_policies.size()> reasons{
        "1.8 to 54 MHz", "1.8 to 54 MHz", "1.8 to 54 MHz", "selected scan group",
        "legacy tune hold", "legacy tune hold", "legacy tune hold"};
    for (std::size_t index = 0U; index < invalid_policies.size(); ++index)
    {
        CAPTURE(index);
        auto invalid = original;
        invalid.radio_policy = invalid_policies[index];
        const auto rejected = save_ale_station_profile(path, invalid);
        CHECK_FALSE(rejected.is_ok());
        CHECK(std::string_view{rejected.message}.find(reasons[index]) != std::string_view::npos);
        CHECK(read_raw(path) == before);
    }

    const auto broken = directory.path / "broken.conf";
    const std::string policy_line = "radio_policy=0\tfalse\t5000\n";
    const std::array corrupt_files{
        replace_once(before, "version=4\n", "version=7\n"),
        replace_once(before, "version=4\n", "version=3\n"),
        replace_once(before, policy_line, ""),
        before + policy_line,
        replace_once(before, policy_line, "radio_policy=0\tfalse\t1500\n"),
        replace_once(before, policy_line, "radio_policy=14109000\ttrue\t5000\n"),
        replace_once(before, policy_line, "radio_policy=0\tmaybe\t5000\n"),
        replace_once(before, policy_line, "radio_policy=0\tfalse\t4294967296\n"),
        replace_once(before, policy_line, "radio_policy=0\tfalse\t5000\textra\n")};
    for (std::size_t index = 0U; index < corrupt_files.size(); ++index)
    {
        CAPTURE(index);
        write_raw(broken, corrupt_files[index]);
        CHECK_FALSE(load_ale_station_profile(broken).has_value());
        CHECK(read_raw(broken) == corrupt_files[index]);
        CHECK(read_raw(path) == before);
    }
}

TEST_CASE("ALE sounding duration round-trips with all earlier optional policies", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "sounding.conf";
    auto profile = example_profile();
    profile.declared_frequency_hz = 10'145'501U;
    profile.radio_policy = AleRadioOperatingPolicy{};
    profile.scan_lists[0].group_policy = AleScanListPolicy{false, true};
    for (const auto duration : {5U, 20U, 30U, 35U, 60U})
    {
        CAPTURE(duration);
        profile.sounding_duration_s = duration;
        REQUIRE(save_ale_station_profile(path, profile).is_ok());
        const auto loaded = load_ale_station_profile(path);
        REQUIRE(loaded.has_value());
        CHECK(loaded.value() == profile);
        CHECK(read_raw(path).find("version=5\nsounding_duration_s=" + std::to_string(duration) + "\n") != std::string::npos);
    }
}

TEST_CASE("ALE sounding duration rejects malformed versions without rewriting files", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "sounding.conf";
    auto profile = example_profile();
    profile.sounding_duration_s = 30U;
    REQUIRE(save_ale_station_profile(path, profile).is_ok());
    const auto good = read_raw(path);
    for (const auto duration : {0U, 4U, 61U})
    {
        profile.sounding_duration_s = duration;
        CHECK_FALSE(save_ale_station_profile(path, profile).is_ok());
        CHECK(read_raw(path) == good);
    }
    const auto broken = directory.path / "broken.conf";
    const std::string field = "sounding_duration_s=30\n";
    std::array malformed{
        replace_once(good, field, ""), good + field,
        replace_once(good, field, "sounding_duration_s=4\n"),
        replace_once(good, field, "sounding_duration_s=61\n"),
        replace_once(good, field, "sounding_duration_s=-1\n"),
        replace_once(good, field, "sounding_duration_s=4294967296\n"),
        replace_once(good, field, "sounding_duration_s=30seconds\n")};
    for (const auto& text : malformed)
    {
        write_raw(broken, text);
        CHECK_FALSE(load_ale_station_profile(broken).has_value());
        CHECK(read_raw(broken) == text);
        CHECK(read_raw(path) == good);
    }
    for (unsigned version = 1U; version <= 4U; ++version)
    {
        const auto text = replace_once(good, "version=5\n", "version=" + std::to_string(version) + "\n");
        write_raw(broken, text);
        CHECK_FALSE(load_ale_station_profile(broken).has_value());
        CHECK(read_raw(broken) == text);
    }
}

TEST_CASE("ALE call scan profile v6 preserves sounding and rejects malformed edits", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "call-scan.conf";
    const auto malformed = directory.path / "broken.conf";
    auto profile = example_profile();
    profile.radio_policy = AleRadioOperatingPolicy{};
    profile.scan_lists.front().group_policy = AleScanListPolicy{false, true};
    profile.sounding_duration_s = 35U;
    profile.call_scan_duration_s = 60U;
    REQUIRE(save_ale_station_profile(path, profile).is_ok());
    const auto loaded = load_ale_station_profile(path);
    REQUIRE(loaded);
    CHECK(loaded.value() == profile);
    const auto good = read_raw(path);
    const std::string field = "call_scan_duration_s=60\n";
    REQUIRE(good.find("version=6\n" + field) != std::string::npos);

    const std::array invalid{
        replace_once(good, "version=6\n", "version=5\n"),
        replace_once(good, field, ""),
        good + field,
        replace_once(good, field, "call_scan_duration_s=4294967296\n")};
    for (const auto& text : invalid)
    {
        write_raw(malformed, text);
        CHECK_FALSE(load_ale_station_profile(malformed));
        CHECK(read_raw(malformed) == text);
    }
    CHECK(read_raw(path) == good);
}

TEST_CASE("ALE profile validation rejects unusable identities and channel references", "[ale-terminal][ale-p04]")
{
    auto profile = example_profile();
    SECTION("Empty own address")
    {
        profile.own_address.clear();
    }
    SECTION("Lowercase own address")
    {
        profile.own_address = "kg7hf";
    }
    SECTION("Full address overflow")
    {
        profile.own_address = "ABCDEFGHIJKLMNOP";
    }
    SECTION("Wildcard own address")
    {
        profile.own_address = "AB?";
    }
    SECTION("Duplicate channel ID")
    {
        profile.channels[1].id = profile.channels[0].id;
    }
    SECTION("Duplicate scan-list ID")
    {
        profile.scan_lists[1].id = profile.scan_lists[0].id;
    }
    SECTION("Missing channel reference")
    {
        profile.scan_lists[0].channel_ids[0] = "missing";
    }
    SECTION("Repeated channel reference")
    {
        profile.scan_lists[0].channel_ids[1] = "day";
    }
    SECTION("Missing selected channel")
    {
        profile.selected_channel_id = "missing";
    }
    SECTION("Missing selected scan list")
    {
        profile.selected_scan_list_id = "missing";
    }
    SECTION("Zero frequency")
    {
        profile.channels[0].frequency_hz = 0U;
    }
    SECTION("Frequency representation overflow")
    {
        profile.channels[0].frequency_hz = ale_profile_max_frequency_hz + 1U;
    }
    SECTION("Zero dwell")
    {
        profile.scan_lists[0].dwell_ms = 0U;
    }
    SECTION("Dwell overflow")
    {
        profile.scan_lists[0].dwell_ms = ale_profile_max_dwell_ms + 1U;
    }
    SECTION("Empty scan list")
    {
        profile.scan_lists[0].channel_ids.clear();
    }
    SECTION("Control character in name")
    {
        profile.name = "wrong\nfield=true";
    }
    SECTION("Oversized input binding")
    {
        profile.input_identity.assign(ale_profile_max_binding_bytes + 1U, 'x');
    }
    SECTION("Unsupported mode")
    {
        profile.channels[0].mode = static_cast<AleChannelMode>(1U);
    }
    SECTION("Unsupported source")
    {
        profile.source_kind = static_cast<AleSourceKind>(2U);
    }
    CHECK_FALSE(validate_ale_station_profile(profile).is_ok());
}

TEST_CASE("ALE unconfigured replay settings and maximum bounded collections round-trip", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    AleStationProfile profile{};
    profile.name = "Replay before device selection";
    profile.own_address = "1";
    REQUIRE(save_ale_station_profile(path, profile).is_ok());
    const auto empty = load_ale_station_profile(path);
    REQUIRE(empty.has_value());
    CHECK(empty.value() == profile);

    profile.name.assign(ale_profile_max_name_bytes, 'N');
    profile.input_identity.assign(ale_profile_max_binding_bytes, 'I');
    profile.radio_identity.assign(ale_profile_max_binding_bytes, 'R');
    for (std::size_t index = 0U; index < ale_profile_max_channels; ++index)
    {
        auto id = "channel-" + std::to_string(index);
        id.append(ale_profile_max_id_bytes - id.size(), 'x');
        profile.channels.push_back({id, profile.name, ale_profile_max_frequency_hz, AleChannelMode::usb, true, false});
    }
    for (std::size_t index = 0U; index < ale_profile_max_scan_lists; ++index)
    {
        auto id = "list-" + std::to_string(index);
        id.append(ale_profile_max_id_bytes - id.size(), 'y');
        AleScanListProfile list{id, profile.name, {}, ale_profile_max_dwell_ms};
        for (const auto& channel : profile.channels)
        {
            list.channel_ids.push_back(channel.id);
        }
        profile.scan_lists.push_back(std::move(list));
    }
    REQUIRE(save_ale_station_profile(path, profile).is_ok());
    const auto loaded = load_ale_station_profile(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value() == profile);
    CHECK(read_raw(path).size() < ale_profile_max_file_bytes);
    profile.channels.push_back({"one-too-many", "Overflow", 1U});
    CHECK_FALSE(validate_ale_station_profile(profile).is_ok());
}

TEST_CASE("ALE invalid edits and failed replacements preserve the last saved profile", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    const auto original = example_profile();
    REQUIRE(save_ale_station_profile(path, original).is_ok());
    const auto previous = read_raw(path);
    auto invalid = original;
    invalid.channels[0].frequency_hz = 0U;
    CHECK_FALSE(save_ale_station_profile(path, invalid).is_ok());
    CHECK(read_raw(path) == previous);
    CHECK_FALSE(save_ale_station_profile(directory.path / "absent" / "station.conf", original).is_ok());
    CHECK(read_raw(path) == previous);

    const auto blocked = directory.path / "blocked";
    std::error_code error;
    REQUIRE(std::filesystem::create_directory(blocked, error));
    REQUIRE_FALSE(error);
    const auto retained = blocked / "station.conf";
    REQUIRE(save_ale_station_profile(retained, original).is_ok());
    CHECK_FALSE(save_ale_station_profile(blocked, original).is_ok());
    CHECK(read_raw(retained) == previous);
    // No abandoned temporary file remains after the replacement failure.
    CHECK(std::distance(std::filesystem::directory_iterator{directory.path}, std::filesystem::directory_iterator{}) == 2);
}

TEST_CASE("ALE corrupt and unsupported profile files fail without changing active settings", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    const auto active = example_profile();
    REQUIRE(save_ale_station_profile(path, active).is_ok());
    const auto good = read_raw(path);
    auto corrupt = good;
    SECTION("Unknown version")
    {
        corrupt = replace_once(good, "version=1\n", "version=7\n");
    }
    SECTION("Unknown future TX policy")
    {
        corrupt += "automatic_replies=true\n";
    }
    SECTION("Duplicate scalar")
    {
        corrupt += "own_address=OTHER\n";
    }
    SECTION("Unsupported mode")
    {
        corrupt = replace_once(good, "\tUSB\t", "\tLSB\t");
    }
    SECTION("Invalid integer")
    {
        corrupt = replace_once(good, "14109000", "18446744073709551616");
    }
    SECTION("Truncated between records")
    {
        corrupt.erase(corrupt.rfind("scan_list="));
    }
    SECTION("Malformed boolean")
    {
        corrupt = replace_once(good, "\ttrue\t", "\tyes\t");
    }
    SECTION("Extra record field")
    {
        corrupt = replace_once(good, "\tUSB\ttrue\tfalse\n", "\tUSB\ttrue\tfalse\textra\n");
    }
    SECTION("Missing scalar")
    {
        corrupt = replace_once(good, "source_kind=live\n", "");
    }
    const auto broken = directory.path / "broken.conf";
    write_raw(broken, corrupt);
    const auto loaded = load_ale_station_profile(broken);
    CHECK_FALSE(loaded.has_value());
    CHECK(read_raw(path) == good);
    CHECK(active == example_profile());
}

TEST_CASE("ALE profile reads reject oversized files instead of truncating them", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "oversized.conf";
    write_raw(path, std::string(ale_profile_max_file_bytes + 1U, 'x'));
    const auto loaded = load_ale_station_profile(path);
    CHECK(loaded.error().code == StatusCode::buffer_too_small);
}

TEST_CASE("Existing configuration text storage preserves exact bytes and replaces files", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "existing.conf";
    const auto native = path.string();
    REQUIRE(write_text_file(native.c_str(), "previous").is_ok());
    constexpr std::string_view replacement{"A\0B", 3U};
    REQUIRE(write_text_file(native.c_str(), replacement).is_ok());
    std::array<char, 3U> exact{};
    const auto read = read_text_file(native.c_str(), exact);
    REQUIRE(read.has_value());
    CHECK(read.value() == replacement.size());
    CHECK(std::string_view{exact.data(), read.value()} == replacement);
    CHECK(read_text_file(path, std::span{exact}.first(2U)).error().code == StatusCode::buffer_too_small);
    // The overflow read closed its handle, so the next replacement can proceed.
    REQUIRE(write_text_file(native.c_str(), "next").is_ok());
    CHECK(read_raw(path) == "next");
}

TEST_CASE("Concurrent ALE profile saves leave one complete owned profile", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    const auto first = example_profile();
    auto second = first;
    second.name = "Second writer";
    second.channels[0].frequency_hz = 7'000'000U;
    auto previous = first;
    previous.name = "Previous saved profile";
    REQUIRE(save_ale_station_profile(path, previous).is_ok());
    std::barrier start{3};
    std::array<Status, 2U> results{};
    std::jthread writer_one{[&]
                            {
                                start.arrive_and_wait();
                                results[0] = save_ale_station_profile(path, first);
                            }};
    std::jthread writer_two{[&]
                            {
                                start.arrive_and_wait();
                                results[1] = save_ale_station_profile(path, second);
                            }};
    start.arrive_and_wait();
    writer_one.join();
    writer_two.join();
    CAPTURE(results[0].code, results[0].message, results[1].code, results[1].message);
    // Windows may explicitly reject a simultaneous replacement. Success is not
    // guaranteed for both callers; a failed caller must never publish partial data.
    CHECK((results[0].is_ok() || results[0].code == StatusCode::io_error));
    CHECK((results[1].is_ok() || results[1].code == StatusCode::io_error));
    const auto loaded = load_ale_station_profile(path);
    REQUIRE(loaded.has_value());
    CHECK(((results[0].is_ok() && loaded.value() == first) || (results[1].is_ok() && loaded.value() == second) || (!results[0].is_ok() && !results[1].is_ok() && loaded.value() == previous)));
    CHECK(std::distance(std::filesystem::directory_iterator{directory.path}, std::filesystem::directory_iterator{}) == 1);
    REQUIRE(save_ale_station_profile(path, second).is_ok());
    const auto retried = load_ale_station_profile(path);
    REQUIRE(retried.has_value());
    CHECK(retried.value() == second);
}

#if defined(_WIN32)
TEST_CASE("A denied Windows replacement retains the last usable ALE profile", "[ale-terminal][ale-p04]")
{
    ProfileDirectory directory;
    const auto path = directory.path / "station.conf";
    const auto original = example_profile();
    REQUIRE(save_ale_station_profile(path, original).is_ok());
    const auto previous = read_raw(path);
    const HANDLE locked = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(locked != INVALID_HANDLE_VALUE);
    auto replacement = original;
    replacement.name = "Must not replace the locked profile";
    const auto saved = save_ale_station_profile(path, replacement);
    CHECK(CloseHandle(locked) != 0);
    CHECK(saved.code == StatusCode::io_error);
    CHECK(read_raw(path) == previous);
    const auto loaded = load_ale_station_profile(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value() == original);
    CHECK(std::distance(std::filesystem::directory_iterator{directory.path}, std::filesystem::directory_iterator{}) == 1);
}
#endif

} // namespace modem_test
