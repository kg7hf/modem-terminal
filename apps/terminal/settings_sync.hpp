/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The first-connect comparison of modem-terminal's saved station settings with the
// settings an embedded modem holds, and what the operator may do about a difference.
//
// 50K view: when the terminal connects to a modem, it compares the two records once.
// Equal: nothing happens. Different: the operator is asked which set to keep, and
// neither side changes until the answer. "Use modem-terminal's settings" sends the PC
// profile to the modem and saves it there; "Keep the modem's settings" makes the modem's
// record the PC profile and keeps the old profile as a backup copy.
//
// Detailed view: this is a state machine with no I/O of its own. The controller feeds
// it what it has read (the PC profile from its store, the modem's active record from the
// station provider) and does what it returns (send an Apply, save a record). The
// comparison leaves the revision out: two records that differ only in revision are the
// same settings. A modem with no record, or a PC with no profile, is not a conflict:
// the first offers to send, the second adopts the modem's record. Every refusal the
// modem can give an Apply (busy while scanning, field errors, a denied loss policy, a
// stale scope) is shown in words against the PC profile and nothing is changed.
//
// 5th-grade view: two notebooks that should say the same thing. When they do not, a
// person picks which one to copy, and nobody copies over the other without being asked.

#include "shared/station/ale_contract.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace modem_app::terminal
{

enum class SyncPhase : std::uint8_t
{
    idle,        // Not connected, or the comparison has not begun.
    waiting,     // Connected; the modem's record or the PC profile is still being read.
    in_sync,     // The two are the same settings (revision aside), or neither side has any.
    differs,     // They differ and the operator has not chosen: neither side is changed.
    modem_empty, // The modem holds no record; the operator may send the PC profile.
    applying,    // The PC profile is being sent to the modem and saved there.
    adopting,    // The modem's record is being saved as the PC profile.
    resolved,    // The operator's choice is done.
    failed       // The PC profile could not be read, or a choice failed; see the message.
};

// What one side holds. known: its read has finished. record: empty means it holds none.
struct SyncSide
{
    bool known{};
    std::optional<station::SettingsRecord> record{};
    std::uint64_t generation{}; // Moves each time the modem's record is read afresh.
    std::string error{};        // The PC profile exists but could not be read.
};

// How the modem answered an Apply of the PC profile.
struct SyncApplyResult
{
    bool completed{};
    station::Status status{station::Status::ok};
    std::string diagnostic{};
    std::string field_errors{}; // The Apply's field errors, in words.
};

struct SyncStep
{
    enum class Kind : std::uint8_t
    {
        none,
        apply_to_modem, // Send settings, durable (saved on the modem, then made active).
        adopt_on_pc     // Save record as the PC profile, keeping the old one as a backup.
    };
    Kind kind{Kind::none};
    station::SettingsRecord record{};
    bool backup_old_profile{};  // For adopt_on_pc when the PC had a profile to keep.
    std::string done_message{}; // What to say when an adopt_on_pc is saved; empty for the usual words.
};

// What the screens show of the comparison.
struct SyncView
{
    SyncPhase phase{SyncPhase::idle};
    std::uint64_t serial{}; // Moves each time a new difference is found, so a popup opens once.
    std::string pc_summary{};
    std::string modem_summary{};
    std::string message{};
    bool can_use_pc{};
    bool can_use_modem{};
    // Neither side has chosen a controller-loss policy, so sending the PC profile needs the
    // operator to pick 1, 2 or 3 first (policy 0 keeps the modem's station inhibited).
    bool needs_loss_policy{};
};

// One line: profile name, own address, and the channels and groups held.
[[nodiscard]] std::string summarize_settings(const station::Settings& settings);

// True when the two are the same settings: every field but the record's revision. A PC
// profile whose controller-loss policy is 0 has not chosen one, so that field is left out
// of the comparison; a policy of 1, 2 or 3 is compared like any other field.
[[nodiscard]] bool same_settings(const station::SettingsRecord& pc, const station::SettingsRecord& modem) noexcept;

// An Apply refusal in words: which fields, against which channel or group.
[[nodiscard]] std::string describe_field_errors(const station::Outcome& outcome);

// Where the PC profile's backup copy goes: the same folder, the same name with the UTC
// time of the choice in it, so no earlier backup is ever overwritten.
// Example: ale-station-settings-v1.conf -> ale-station-settings-v1.backup-20261128T155000Z.conf
[[nodiscard]] std::filesystem::path backup_path(const std::filesystem::path& record_file, std::int64_t utc_seconds);

class SettingsSync final
{
public:
    // Called every tick with what is known. Returns the one thing the controller must do
    // now, if anything. A disconnect returns to idle; the next connection compares again.
    [[nodiscard]] SyncStep observe(bool connected, const SyncSide& pc, const SyncSide& modem);
    // The operator's two choices. Refused (none) unless a choice is open.
    // choose_pc takes the policy the operator picked (1, 2 or 3) for the case where neither
    // side has one; otherwise it is ignored. A PC profile with policy 0 is sent with the
    // modem's own policy in its place, and the PC profile is saved with it afterwards.
    [[nodiscard]] SyncStep choose_pc(station::LossPolicy picked = station::LossPolicy::unconfigured);
    [[nodiscard]] SyncStep choose_modem();
    // How the work finished.
    // Returns what to do next: after an Apply that filled in the PC profile's loss policy,
    // the PC profile is saved with it.
    [[nodiscard]] SyncStep apply_finished(const SyncApplyResult& result);
    void adopt_finished(bool saved, const std::string& detail);

    [[nodiscard]] const SyncView& view() const noexcept { return mView; }

private:
    void open_choice(SyncPhase phase, const std::string& message);

    SyncView mView{};
    std::optional<station::SettingsRecord> mPc{};
    std::optional<station::SettingsRecord> mModem{};
    std::uint64_t mNeedGeneration{};                        // After a stale Apply, wait for a record read after it.
    std::uint64_t mSeenGeneration{};                        // The modem's record generation at the last tick.
    bool mCompared{};                                       // This connection has been compared already.
    std::optional<station::SettingsRecord> mPcWithPolicy{}; // The PC profile as sent, to be saved once the modem has it.
};

} // namespace modem_app::terminal
