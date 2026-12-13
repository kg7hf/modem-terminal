/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The first-connect comparison of modem-terminal's settings with an embedded modem's:
// when it asks, when it stays quiet, what each choice returns for the controller to do,
// and how each refusal of an Apply is reported. The machine has no I/O; every case here
// is a value in and a value out.
#include "settings_sync.hpp"

#include <catch2/catch_test_macros.hpp>

namespace modem_app::terminal
{
namespace
{

station::Channel channel(std::string_view id, std::uint64_t hz)
{
    station::Channel value{};
    REQUIRE(value.id.assign(id));
    REQUIRE(value.name.assign(id));
    value.frequency_hz = hz;
    value.tx_allowed = true;
    return value;
}

station::SettingsRecord record(std::string_view profile, std::string_view own, std::size_t channels, station::Revision revision = 1U, station::LossPolicy policy = station::LossPolicy::stop_ale)
{
    station::SettingsRecord value{};
    value.revision = revision;
    value.settings.loss_policy = policy;
    REQUIRE(value.settings.profile_name.assign(profile));
    REQUIRE(value.settings.own.assign(own));
    for (std::size_t index = 0U; index < channels; ++index)
    {
        REQUIRE(value.settings.channels.push_back(channel("C" + std::to_string(index), 3'000'000U + (static_cast<std::uint64_t>(index) * 1000U))));
    }
    return value;
}

SyncSide known(std::optional<station::SettingsRecord> value, std::uint64_t generation = 1U)
{
    return {true, std::move(value), generation, {}};
}

} // namespace

TEST_CASE("Equal settings are left alone, and the revision is not a setting", "[settings-sync]")
{
    SettingsSync sync;
    const auto pc = record("Base", "KG7HF", 3, 4U);
    auto modem = pc;
    modem.revision = 9U; // Another save counter, the same settings.
    CHECK(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::in_sync);
    CHECK_FALSE(sync.view().can_use_pc);
    CHECK_FALSE(sync.view().can_use_modem);
    CHECK(sync.view().serial == 0U); // No popup.
}

TEST_CASE("Different settings ask, change neither side, and name each side", "[settings-sync]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12);
    const auto modem = record("Bench test", "N0CALL", 3);
    CHECK(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    const auto& view = sync.view();
    CHECK(view.phase == SyncPhase::differs);
    CHECK(view.serial == 1U);
    CHECK(view.can_use_pc);
    CHECK(view.can_use_modem);
    CHECK(view.pc_summary == "Field list · own address KG7HF · 12 channels, 0 groups");
    CHECK(view.modem_summary == "Bench test · own address N0CALL · 3 channels, 0 groups");
    // Asking again every tick neither repeats the question nor acts.
    CHECK(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    CHECK(sync.view().serial == 1U);
}

TEST_CASE("Nothing is decided until both sides have been read", "[settings-sync]")
{
    SettingsSync sync;
    CHECK(sync.observe(true, SyncSide{}, known(record("A", "B", 1))).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::waiting);
    CHECK(sync.choose_pc().kind == SyncStep::Kind::none);
    CHECK(sync.choose_modem().kind == SyncStep::Kind::none);
    CHECK(sync.observe(true, known(record("A", "B", 1)), SyncSide{}).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::waiting);
}

TEST_CASE("Using modem-terminal's settings sends the PC profile and reports the result", "[settings-sync]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12);
    REQUIRE(sync.observe(true, known(pc), known(record("Bench test", "N0CALL", 3))).kind == SyncStep::Kind::none);
    const auto step = sync.choose_pc();
    REQUIRE(step.kind == SyncStep::Kind::apply_to_modem);
    CHECK(step.record.settings == pc.settings);
    CHECK(sync.view().phase == SyncPhase::applying);
    CHECK(sync.choose_pc().kind == SyncStep::Kind::none); // Not twice.
    CHECK(sync.choose_modem().kind == SyncStep::Kind::none);
    static_cast<void>(sync.apply_finished({true, station::Status::ok, {}, {}}));
    CHECK(sync.view().phase == SyncPhase::resolved);
    CHECK(sync.view().message.find("The modem now runs modem-terminal's settings") == 0U);
}

TEST_CASE("Keeping the modem's settings saves them as the PC profile and keeps the old profile", "[settings-sync]")
{
    SettingsSync sync;
    const auto modem = record("Bench test", "N0CALL", 3);
    REQUIRE(sync.observe(true, known(record("Field list", "KG7HF", 12)), known(modem)).kind == SyncStep::Kind::none);
    const auto step = sync.choose_modem();
    REQUIRE(step.kind == SyncStep::Kind::adopt_on_pc);
    CHECK(step.record.settings == modem.settings);
    CHECK(step.backup_old_profile);
    CHECK(sync.view().phase == SyncPhase::adopting);
    sync.adopt_finished(true, "modem-terminal now uses the modem's settings. The earlier ones are kept as a backup.");
    CHECK(sync.view().phase == SyncPhase::resolved);
    // A failed save changes nothing and the choice is open again.
    SettingsSync again;
    REQUIRE(again.observe(true, known(record("Field list", "KG7HF", 12)), known(modem)).kind == SyncStep::Kind::none);
    REQUIRE(again.choose_modem().kind == SyncStep::Kind::adopt_on_pc);
    again.adopt_finished(false, "The disk is full.");
    CHECK(again.view().phase == SyncPhase::differs);
    CHECK(again.view().can_use_pc);
    CHECK(again.view().message.find("nothing was changed") != std::string::npos);
}

TEST_CASE("A modem with no record is offered the PC profile, without a question", "[settings-sync]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12);
    CHECK(sync.observe(true, known(pc), known(std::nullopt)).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::modem_empty);
    CHECK(sync.view().serial == 0U); // No popup.
    CHECK(sync.view().can_use_pc);
    CHECK_FALSE(sync.view().can_use_modem);
    CHECK(sync.choose_modem().kind == SyncStep::Kind::none); // It has nothing to keep.
    CHECK(sync.choose_pc().kind == SyncStep::Kind::apply_to_modem);
}

TEST_CASE("A PC with no profile adopts the modem's record at once, without a question", "[settings-sync]")
{
    SettingsSync sync;
    const auto modem = record("Bench test", "N0CALL", 3);
    const auto step = sync.observe(true, known(std::nullopt), known(modem));
    REQUIRE(step.kind == SyncStep::Kind::adopt_on_pc);
    CHECK(step.record.settings == modem.settings);
    CHECK_FALSE(step.backup_old_profile); // There was nothing to keep.
    CHECK(sync.view().serial == 0U);
    sync.adopt_finished(true, {});
    CHECK(sync.view().phase == SyncPhase::resolved);
    // Neither side holding anything is not a conflict.
    SettingsSync neither;
    CHECK(neither.observe(true, known(std::nullopt), known(std::nullopt)).kind == SyncStep::Kind::none);
    CHECK(neither.view().phase == SyncPhase::in_sync);
}

TEST_CASE("A scanning modem refuses the Apply and the choice stays open", "[settings-sync]")
{
    SettingsSync sync;
    REQUIRE(sync.observe(true, known(record("Field list", "KG7HF", 12)), known(record("Bench test", "N0CALL", 3))).kind == SyncStep::Kind::none);
    REQUIRE(sync.choose_pc().kind == SyncStep::Kind::apply_to_modem);
    static_cast<void>(sync.apply_finished({false, station::Status::busy, "stop the scan before changing the channel plan", {}}));
    CHECK(sync.view().phase == SyncPhase::differs);
    CHECK(sync.view().can_use_pc);
    CHECK(sync.view().message.find("Stop the scan") != std::string::npos);
    CHECK(sync.choose_pc().kind == SyncStep::Kind::apply_to_modem); // Again, once the scan is stopped.
}

TEST_CASE("Field errors are shown against the PC profile and the modem is unchanged", "[settings-sync]")
{
    station::Outcome outcome{};
    station::FieldError bad{8U, std::nullopt, std::nullopt, station::Status::invalid};
    station::Id id{};
    REQUIRE(id.assign("C7"));
    bad.element = id;
    REQUIRE(outcome.errors.push_back(bad));
    REQUIRE(outcome.errors.push_back({23U, std::nullopt, std::nullopt, station::Status::denied}));
    const auto words = describe_field_errors(outcome);
    CHECK(words == "channel frequency of \"C7\": invalid; loss policy: denied");

    SettingsSync sync;
    REQUIRE(sync.observe(true, known(record("Field list", "KG7HF", 12)), known(record("Bench test", "N0CALL", 3))).kind == SyncStep::Kind::none);
    REQUIRE(sync.choose_pc().kind == SyncStep::Kind::apply_to_modem);
    static_cast<void>(sync.apply_finished({false, station::Status::invalid, {}, words}));
    CHECK(sync.view().phase == SyncPhase::differs);
    CHECK(sync.view().message.find("channel frequency of \"C7\": invalid") != std::string::npos);
    CHECK(sync.view().message.find("Nothing was changed on the modem.") != std::string::npos);
}

TEST_CASE("A stale Apply reads the modem again and compares again", "[settings-sync]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12);
    REQUIRE(sync.observe(true, known(pc, 1U), known(record("Bench test", "N0CALL", 3), 1U)).kind == SyncStep::Kind::none);
    REQUIRE(sync.choose_pc().kind == SyncStep::Kind::apply_to_modem);
    static_cast<void>(sync.apply_finished({false, station::Status::stale, {}, {}}));
    CHECK(sync.view().phase == SyncPhase::waiting);
    // The old read is not good enough; the next one is.
    CHECK(sync.observe(true, known(pc, 1U), known(record("Bench test", "N0CALL", 3), 1U)).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::waiting);
    CHECK(sync.observe(true, known(pc, 1U), known(record("Changed elsewhere", "N0CALL", 5), 2U)).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::differs);
    CHECK(sync.view().serial == 2U); // The new difference is asked about again.
    CHECK(sync.view().modem_summary.find("Changed elsewhere") == 0U);
}

TEST_CASE("An unreadable PC profile is never compared or replaced", "[settings-sync]")
{
    SettingsSync sync;
    SyncSide pc{};
    pc.error = "The file is damaged.";
    CHECK(sync.observe(true, pc, known(record("Bench test", "N0CALL", 3))).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::failed);
    CHECK_FALSE(sync.view().can_use_pc);
    CHECK_FALSE(sync.view().can_use_modem);
    CHECK(sync.view().message.find("Nothing was changed.") != std::string::npos);
    CHECK(sync.choose_pc().kind == SyncStep::Kind::none);
    CHECK(sync.choose_modem().kind == SyncStep::Kind::none);
}

TEST_CASE("A new connection compares again, and a disconnect drops a pending choice", "[settings-sync]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12);
    const auto modem = record("Bench test", "N0CALL", 3);
    REQUIRE(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    REQUIRE(sync.view().phase == SyncPhase::differs);
    CHECK(sync.observe(false, known(pc), known(modem)).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::idle);
    CHECK(sync.choose_pc().kind == SyncStep::Kind::none);
    CHECK(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::differs);
    CHECK(sync.view().serial == 2U); // Asked again on the new connection.
}

TEST_CASE("The backup copy is named by the UTC time of the choice and never reuses a name", "[settings-sync]")
{
    const std::filesystem::path file = std::filesystem::path{"config"} / "ale-station-settings-v1.conf";
    CHECK(backup_path(file, 1795881000).filename().string() == "ale-station-settings-v1.backup-20261128T155000Z.conf");
    CHECK(backup_path(file, 1709251199).filename().string() == "ale-station-settings-v1.backup-20240229T235959Z.conf"); // A leap day.
    CHECK(backup_path(file, 0).filename().string() == "ale-station-settings-v1.backup-19700101T000000Z.conf");
    CHECK(backup_path(file, 1795881000) != backup_path(file, 1795881001));
    CHECK(backup_path(file, 0).parent_path() == file.parent_path());
}

TEST_CASE("A PC profile with no loss policy chosen does not differ on that field alone", "[settings-sync][policy]")
{
    SettingsSync sync;
    const auto pc = record("Base", "KG7HF", 3, 1U, station::LossPolicy::unconfigured);
    const auto modem = record("Base", "KG7HF", 3, 8U, station::LossPolicy::stop_ale);
    CHECK(same_settings(pc, modem));
    CHECK(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    CHECK(sync.view().phase == SyncPhase::in_sync);
    CHECK(sync.view().serial == 0U); // No popup.
    // Every other field still counts.
    CHECK_FALSE(same_settings(record("Base", "KG7HF", 4, 1U, station::LossPolicy::unconfigured), modem));
    // A chosen policy is compared like any other field.
    CHECK_FALSE(same_settings(record("Base", "KG7HF", 3, 1U, station::LossPolicy::receive_scan_only), modem));
    CHECK(same_settings(record("Base", "KG7HF", 3, 1U, station::LossPolicy::stop_ale), modem));
    // And a modem that has none either: equal.
    CHECK(same_settings(pc, record("Base", "KG7HF", 3, 8U, station::LossPolicy::unconfigured)));
}

TEST_CASE("Sending a profile with no policy sends the modem's own and then saves it in the PC profile", "[settings-sync][policy]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12, 1U, station::LossPolicy::unconfigured);
    const auto modem = record("Bench test", "N0CALL", 3, 8U, station::LossPolicy::receive_scan_only);
    REQUIRE(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    CHECK_FALSE(sync.view().needs_loss_policy); // The modem has one to carry over.
    const auto step = sync.choose_pc();
    REQUIRE(step.kind == SyncStep::Kind::apply_to_modem);
    CHECK(step.record.settings.loss_policy == station::LossPolicy::receive_scan_only); // Never policy 0.
    auto expected = pc.settings;
    expected.loss_policy = station::LossPolicy::receive_scan_only;
    CHECK(step.record.settings == expected); // Nothing else is changed.
    const auto next = sync.apply_finished({true, station::Status::ok, {}, {}});
    REQUIRE(next.kind == SyncStep::Kind::adopt_on_pc); // The PC profile becomes configured.
    CHECK(next.record.settings == expected);
    CHECK_FALSE(next.backup_old_profile);
    CHECK(next.done_message.find("controller-loss policy") != std::string::npos);
    CHECK(sync.view().phase == SyncPhase::adopting);
    sync.adopt_finished(true, next.done_message);
    CHECK(sync.view().phase == SyncPhase::resolved);
}

TEST_CASE("When neither side has a policy the operator must pick one first", "[settings-sync][policy]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12, 1U, station::LossPolicy::unconfigured);
    REQUIRE(sync.observe(true, known(pc), known(record("Bench test", "N0CALL", 3, 8U, station::LossPolicy::unconfigured))).kind == SyncStep::Kind::none);
    CHECK(sync.view().needs_loss_policy);
    const auto refused = sync.choose_pc();
    CHECK(refused.kind == SyncStep::Kind::none); // Nothing is sent with policy 0.
    CHECK(sync.view().phase == SyncPhase::differs);
    CHECK(sync.view().message.find("Choose one") != std::string::npos);
    const auto step = sync.choose_pc(station::LossPolicy::continue_operation);
    REQUIRE(step.kind == SyncStep::Kind::apply_to_modem);
    CHECK(step.record.settings.loss_policy == station::LossPolicy::continue_operation);
    CHECK(sync.apply_finished({true, station::Status::ok, {}, {}}).kind == SyncStep::Kind::adopt_on_pc);

    // A modem with no record at all is the same: the policy is picked first.
    SettingsSync empty;
    REQUIRE(empty.observe(true, known(pc), known(std::nullopt)).kind == SyncStep::Kind::none);
    CHECK(empty.view().needs_loss_policy);
    CHECK(empty.choose_pc().kind == SyncStep::Kind::none);
    CHECK(empty.choose_pc(station::LossPolicy::stop_ale).record.settings.loss_policy == station::LossPolicy::stop_ale);
}

TEST_CASE("A chosen PC policy is sent as it is, and the modem's policy comes over with Keep", "[settings-sync][policy]")
{
    SettingsSync sync;
    const auto pc = record("Field list", "KG7HF", 12, 1U, station::LossPolicy::receive_scan_only);
    const auto modem = record("Bench test", "N0CALL", 3, 8U, station::LossPolicy::stop_ale);
    REQUIRE(sync.observe(true, known(pc), known(modem)).kind == SyncStep::Kind::none);
    CHECK_FALSE(sync.view().needs_loss_policy);
    const auto step = sync.choose_pc();
    REQUIRE(step.kind == SyncStep::Kind::apply_to_modem);
    CHECK(step.record.settings == pc.settings);
    CHECK(sync.apply_finished({true, station::Status::ok, {}, {}}).kind == SyncStep::Kind::none); // Nothing to copy back.

    SettingsSync keep;
    REQUIRE(keep.observe(true, known(record("Field list", "KG7HF", 12, 1U, station::LossPolicy::unconfigured)), known(modem)).kind == SyncStep::Kind::none);
    const auto adopt = keep.choose_modem();
    REQUIRE(adopt.kind == SyncStep::Kind::adopt_on_pc);
    CHECK(adopt.record.settings.loss_policy == station::LossPolicy::stop_ale); // Comes with the rest.
}

TEST_CASE("Settings summaries say what is held, in the singular too", "[settings-sync]")
{
    auto value = record("One", "KG7HF", 1);
    CHECK(summarize_settings(value.settings) == "One · own address KG7HF · 1 channel, 0 groups");
    CHECK(summarize_settings({}) == "(no profile name) · own address not set · 0 channels, 0 groups");
}

} // namespace modem_app::terminal
