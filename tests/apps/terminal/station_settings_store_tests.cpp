/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_settings_store.hpp"

#include "answer_policy_store.hpp"
#include "shared/ale/station_profile.hpp"
#include "shared/station/settings_validator.hpp"
#include "shared/station/station_profile_store.hpp"
#include "tests/support/scratch_directory.hpp"
#include "tx_permission_store.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

namespace modem_test
{
namespace
{
using namespace modem_app;
using namespace modem_app::terminal;

PcStationSettingsPaths paths_in(const std::filesystem::path& folder)
{
    return {folder / "ale-station-settings-v1.conf", folder / "ale-station.conf", folder / "ale-channel-plan.conf", folder / "answer-policy-v1.conf", folder / "tx-permission-v1.conf"};
}

std::string contents(const std::filesystem::path& path)
{
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

void write(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(file.good());
}

StationSettingsJob completion(PcStationSettingsStore& store)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
    do
    {
        auto result = store.poll();
        REQUIRE(result.has_value());
        if (result.value())
        {
            return *result.value();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    } while (std::chrono::steady_clock::now() < deadline);
    FAIL("The settings worker did not return its job");
    return {};
}

station::SettingsRecord record()
{
    station::SettingsRecord value{};
    value.revision = 17U;
    auto& settings = value.settings;
    REQUIRE(settings.profile_id.assign("operator-profile-7"));
    REQUIRE(settings.profile_name.assign("Test Session"));
    REQUIRE(settings.own.assign("KG7HF"));
    settings.sounding_seconds = 45U;
    settings.call_scan_seconds = 60U;
    settings.tx_preference = false;
    settings.auto_answer = false;
    settings.loss_policy = station::LossPolicy::receive_scan_only;
    settings.parked_tx_hz = 14'109'000U;
    station::Channel channel{};
    REQUIRE(channel.id.assign("ch40"));
    REQUIRE(channel.name.assign("Digital 40 m"));
    channel.frequency_hz = 7'102'000U;
    channel.tx_allowed = true;
    REQUIRE(settings.channels.push_back(channel));
    REQUIRE(channel.id.assign("ch17"));
    REQUIRE(channel.name.assign("Digital 17 m"));
    channel.frequency_hz = 18'106'000U;
    channel.tx_allowed = false;
    REQUIRE(settings.channels.push_back(channel));
    station::Group group{};
    REQUIRE(group.id.assign("HFN"));
    REQUIRE(group.name.assign("Digital network"));
    group.dwell_ms = 500U;
    group.tx_allowed = true;
    group.sounding_allowed = false;
    REQUIRE(group.channel_indices.push_back(1U));
    REQUIRE(group.channel_indices.push_back(0U));
    REQUIRE(settings.groups.push_back(group));
    REQUIRE(group.id.assign("HFL"));
    REQUIRE(group.name.assign("Voice network"));
    group.dwell_ms = 800U;
    group.tx_allowed = false;
    group.sounding_allowed = true;
    group.channel_indices.clear();
    REQUIRE(group.channel_indices.push_back(0U));
    REQUIRE(settings.groups.push_back(group));
    settings.selected_group = 1U;
    REQUIRE(station::validate_settings(settings).ok());
    return value;
}

void seed_legacy(const PcStationSettingsPaths& paths)
{
    const StationDraft identity{"Test Session", "KG7HF", 10'145'000U, 45U, 60U};
    REQUIRE(save_station_draft(paths.legacy_station, identity).is_ok());
    AleStationProfile plan{};
    plan.name = "Standalone ALE station";
    plan.own_address = "OLD"; // The independent identity file is authoritative for identity.
    plan.source_kind = AleSourceKind::live;
    plan.input_identity = "old-audio-device";
    plan.radio_identity = "old-radio-device";
    plan.channels.push_back({.id = "ch40", .name = "Digital 40 m", .frequency_hz = 7'102'000U, .transmit_permitted = true});
    plan.channels.push_back({.id = "ch17", .name = "Digital 17 m", .frequency_hz = 18'106'000U, .transmit_permitted = false});
    plan.scan_lists.push_back({.id = "HFN", .name = "Digital network", .channel_ids = {"ch17", "ch40"}, .dwell_ms = 500U, .group_policy = AleScanListPolicy{true, false}});
    plan.scan_lists.push_back({.id = "HFL", .name = "Voice network", .channel_ids = {"ch40"}, .dwell_ms = 800U, .group_policy = std::nullopt});
    plan.selected_scan_list_id = "HFL";
    plan.radio_policy = AleRadioOperatingPolicy{.parked_vfo_b_hz = 14'109'000U};
    REQUIRE(save_ale_station_profile(paths.legacy_plan, plan).is_ok());
    REQUIRE(save_answer_policy(paths.legacy_answer, {false}).is_ok());
    REQUIRE(save_tx_permission(paths.legacy_tx, {false}).is_ok());
}

TEST_CASE("PC settings store copies one complete commit and retains its result credit", "[remote-ale-p2][station-store]")
{
    modem_system_test::ScratchDirectory folder{"station-store-copy"};
    const auto paths = paths_in(folder.path());
    PcStationSettingsStore store{paths};
    auto supplied = record();
    const auto expected = supplied;
    REQUIRE(store.request_commit(supplied) == ModuleStatus::ok);
    supplied.revision = 99U;
    REQUIRE(supplied.settings.own.assign("BRAVO"));
    CHECK(store.request_commit(supplied) == ModuleStatus::busy);
    CHECK(store.request_load() == ModuleStatus::busy);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
    while (!std::filesystem::exists(paths.record) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    REQUIRE(std::filesystem::exists(paths.record));
    CHECK(store.request_load() == ModuleStatus::busy); // Written is not the same as result collected.
    const auto saved = completion(store);
    CHECK(saved.kind == StationSettingsJob::Kind::commit);
    CHECK(saved.status == ModuleStatus::ok);
    REQUIRE(saved.record);
    CHECK(*saved.record == expected);
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto loaded = completion(store);
    CHECK(loaded.kind == StationSettingsJob::Kind::load);
    CHECK(loaded.status == ModuleStatus::ok);
    REQUIRE(loaded.record);
    CHECK(*loaded.record == expected); // All fields, including loss policy and ordered membership.
    const auto consumed = store.poll();
    REQUIRE(consumed);
    CHECK_FALSE(*consumed);
}

TEST_CASE("PC settings migration preserves identity plan policies and old files", "[remote-ale-p2][station-store]")
{
    modem_system_test::ScratchDirectory folder{"station-store-migration"};
    const auto paths = paths_in(folder.path());
    seed_legacy(paths);
    const auto identity_before = contents(paths.legacy_station);
    const auto plan_before = contents(paths.legacy_plan);
    const auto answer_before = contents(paths.legacy_answer);
    const auto tx_before = contents(paths.legacy_tx);
    PcStationSettingsStore store{paths};
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto migrated = completion(store);
    CHECK(migrated.status == ModuleStatus::ok);
    REQUIRE(migrated.record);
    auto expected = record();
    expected.revision = 1U;
    REQUIRE(expected.settings.profile_id.assign("standalone"));
    expected.settings.groups.values()[1].tx_allowed = true; // Legacy lists inherit eligible channel policy.
    expected.settings.loss_policy = station::LossPolicy::unconfigured;
    CHECK(*migrated.record == expected);
    CHECK_FALSE(std::filesystem::exists(paths.record)); // Load does not silently perform migration writes.
    REQUIRE(store.request_commit(*migrated.record) == ModuleStatus::ok);
    CHECK(completion(store).status == ModuleStatus::ok);
    CHECK(contents(paths.legacy_station) == identity_before);
    CHECK(contents(paths.legacy_plan) == plan_before);
    CHECK(contents(paths.legacy_answer) == answer_before);
    CHECK(contents(paths.legacy_tx) == tx_before);
    // Once the complete file exists, old preferences no longer override it.
    REQUIRE(save_tx_permission(paths.legacy_tx, {true}).is_ok());
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto current = completion(store);
    REQUIRE(current.record);
    CHECK(*current.record == expected);
}

TEST_CASE("A legacy station identity can migrate before any channel plan is configured", "[remote-ale-p2][station-store]")
{
    modem_system_test::ScratchDirectory folder{"station-store-identity-only"};
    const auto paths = paths_in(folder.path());
    REQUIRE(save_station_draft(paths.legacy_station, {"My station", "KG7HF", {}, 25U, 35U}).is_ok());
    PcStationSettingsStore store{paths};
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto loaded = completion(store);
    CHECK(loaded.status == ModuleStatus::ok);
    REQUIRE(loaded.record);
    const auto& settings = loaded.record->settings;
    CHECK(settings.profile_name.view() == "My station");
    CHECK(settings.own.view() == "KG7HF");
    CHECK(settings.sounding_seconds == 25U);
    CHECK(settings.call_scan_seconds == 35U);
    CHECK(settings.channels.empty());
    CHECK(settings.groups.empty());
    CHECK_FALSE(settings.selected_group);
    CHECK(settings.tx_preference);
    CHECK(settings.auto_answer);
    CHECK(settings.loss_policy == station::LossPolicy::unconfigured);
}

TEST_CASE("A malformed authoritative record is preserved and never falls back to legacy", "[remote-ale-p2][station-store]")
{
    modem_system_test::ScratchDirectory folder{"station-store-corrupt"};
    const auto paths = paths_in(folder.path());
    REQUIRE(save_tx_permission(paths.legacy_tx, {false}).is_ok());
    PcStationSettingsStore store{paths};
    REQUIRE(store.request_load() == ModuleStatus::ok);
    CHECK(completion(store).status == ModuleStatus::invalid);
    REQUIRE(store.incomplete_legacy_preferences());
    seed_legacy(paths);
    const std::string broken = "modem-terminal station-settings v1\nidentity\t1\t1\tpartial";
    write(paths.record, broken);
    REQUIRE(store.request_load() == ModuleStatus::ok);
    CHECK_FALSE(store.incomplete_legacy_preferences());
    const auto loaded = completion(store);
    CHECK(loaded.status == ModuleStatus::invalid);
    CHECK_FALSE(loaded.record);
    CHECK(contents(paths.record) == broken);
    CHECK_FALSE(store.incomplete_legacy_preferences());
    CHECK(contents(paths.legacy_tx).find("\n0\n") != std::string::npos);
    REQUIRE(store.request_commit(record()) == ModuleStatus::ok);
    CHECK_FALSE(store.incomplete_legacy_preferences());
    CHECK(completion(store).status == ModuleStatus::ok);
    REQUIRE(store.request_load() == ModuleStatus::ok);
    REQUIRE(completion(store).record);
    CHECK_FALSE(store.incomplete_legacy_preferences());
}

TEST_CASE("Missing settings and an empty destination do not fabricate durable success", "[remote-ale-p2][station-store]")
{
    modem_system_test::ScratchDirectory folder{"station-store-first-use"};
    auto paths = paths_in(folder.path());
    paths.record.clear();
    PcStationSettingsStore store{paths};
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto empty = completion(store);
    CHECK(empty.status == ModuleStatus::ok);
    CHECK_FALSE(empty.record);
    CHECK_FALSE(store.incomplete_legacy_preferences());
    CHECK(store.request_commit(record()) == ModuleStatus::unavailable);
    // Saving TX-off before an identity existed must not become an ON default.
    REQUIRE(save_tx_permission(paths.legacy_tx, {false}).is_ok());
    const auto before = contents(paths.legacy_tx);
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto incomplete = completion(store);
    CHECK(incomplete.status == ModuleStatus::invalid);
    CHECK_FALSE(incomplete.record);
    CHECK(store.incomplete_legacy_preferences());
    CHECK(contents(paths.legacy_tx) == before);

    // A new load clears the prior classification; corrupt legacy identity
    // must not reuse the valid-preferences exception.
    write(paths.legacy_station, "broken identity");
    REQUIRE(store.request_load() == ModuleStatus::ok);
    CHECK_FALSE(store.incomplete_legacy_preferences());
    CHECK(completion(store).status == ModuleStatus::invalid);
    CHECK_FALSE(store.incomplete_legacy_preferences());

    REQUIRE(save_station_draft(paths.legacy_station, {"Recovered", "KG7HF", {}}).is_ok());
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto repaired = completion(store);
    REQUIRE(repaired.record);
    CHECK_FALSE(repaired.record->settings.tx_preference);
    CHECK_FALSE(store.incomplete_legacy_preferences());
}

TEST_CASE("Rejected settings retain the previous complete record and optional fields round trip", "[remote-ale-p2][station-store]")
{
    modem_system_test::ScratchDirectory folder{"station-store-rejected"};
    const auto paths = paths_in(folder.path());
    PcStationSettingsStore store{paths};
    auto original = record();
    original.settings.selected_group.reset();
    original.settings.parked_tx_hz.reset();
    REQUIRE(store.request_commit(original) == ModuleStatus::ok);
    CHECK(completion(store).status == ModuleStatus::ok);
    const auto previous = contents(paths.record);
    auto invalid = original;
    invalid.settings.channels.values()[0].frequency_hz = 1U;
    CHECK(store.request_commit(invalid) == ModuleStatus::invalid);
    CHECK(contents(paths.record) == previous);
    REQUIRE(store.request_load() == ModuleStatus::ok);
    const auto loaded = completion(store);
    REQUIRE(loaded.record);
    CHECK(*loaded.record == original);
}

TEST_CASE("The link timeout is saved and loaded, and a record from before the setting loads with the default", "[remote-ale-p2][station-store][link-timeout]")
{
    modem_system_test::ScratchDirectory folder{"station-store-link-timeout"};
    const auto paths = paths_in(folder.path());
    PcStationSettingsStore store{paths};
    const auto load = [&store]
    {
        REQUIRE(store.request_load() == ModuleStatus::ok);
        return completion(store);
    };

    // A set value and the disabled timer both come back as saved.
    for (const auto seconds : {600U, 0U, 3600U})
    {
        INFO(seconds);
        auto saved = record();
        saved.settings.link_timeout_seconds = seconds;
        REQUIRE(store.request_commit(saved) == ModuleStatus::ok);
        REQUIRE(completion(store).status == ModuleStatus::ok);
        const auto loaded = load();
        REQUIRE(loaded.record);
        CHECK(*loaded.record == saved);
        CHECK(loaded.record->settings.link_timeout_seconds == seconds);
    }

    // The file of a version before the setting: schema 1, seven policy values.
    const auto current = record();
    REQUIRE(store.request_commit(current) == ModuleStatus::ok);
    REQUIRE(completion(store).status == ModuleStatus::ok);
    const auto written = contents(paths.record);
    const std::string identity_now = "identity\t17\t2\t";
    const std::string policy_now = "\t30\nchannels";
    REQUIRE(written.find(identity_now) != std::string::npos);
    REQUIRE(written.find(policy_now) != std::string::npos);
    auto earlier = written;
    earlier.replace(earlier.find(identity_now), identity_now.size(), "identity\t17\t1\t");
    earlier.replace(earlier.find(policy_now), policy_now.size(), "\nchannels");
    write(paths.record, earlier);
    const auto loaded = load();
    CHECK(loaded.status == ModuleStatus::ok);
    REQUIRE(loaded.record);
    CHECK(loaded.record->settings.schema == 1U);
    CHECK(loaded.record->settings.link_timeout_seconds == station::default_link_timeout_seconds);
    CHECK(station::at_current_schema(loaded.record->settings) == current.settings);
    CHECK(contents(paths.record) == earlier); // Loading does not rewrite the file.

    // The schema and the policy line must agree, and the value must be in range.
    auto cut = written;
    cut.replace(cut.find(policy_now), policy_now.size(), "\nchannels"); // schema 2 without the value
    auto padded = earlier;
    padded.replace(padded.find("\nchannels"), 9U, "\t30\nchannels"); // schema 1 with the value
    auto beyond = written;
    beyond.replace(beyond.find(policy_now), policy_now.size(), "\t3601\nchannels");
    for (const auto& text : {cut, padded, beyond})
    {
        write(paths.record, text);
        const auto refused = load();
        CHECK(refused.status == ModuleStatus::invalid);
        CHECK_FALSE(refused.record);
        CHECK(contents(paths.record) == text);
    }
}

TEST_CASE("A filesystem replacement failure returns the admitted record without claiming it saved", "[remote-ale-p2][station-store]")
{
    modem_system_test::ScratchDirectory folder{"station-store-replace-failure"};
    const auto paths = paths_in(folder.path());
    REQUIRE(std::filesystem::create_directory(paths.record));
    const auto marker = paths.record / "keep.txt";
    write(marker, "previous destination content");
    PcStationSettingsStore store{paths};
    const auto candidate = record();
    REQUIRE(store.request_commit(candidate) == ModuleStatus::ok);
    const auto failed = completion(store);
    CHECK(failed.kind == StationSettingsJob::Kind::commit);
    CHECK(failed.status == ModuleStatus::failed);
    REQUIRE(failed.record);
    CHECK(*failed.record == candidate);
    CHECK(contents(marker) == "previous destination content");
}

} // namespace
} // namespace modem_test
