/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "settings_sync.hpp"

#include <array>
#include <cstdio>
#include <string_view>
#include <utility>

namespace modem_app::terminal
{

namespace
{

// The wire reference's FieldError field IDs (section 5), by name.
std::string_view field_name(std::uint16_t field) noexcept
{
    static constexpr std::array<std::string_view, 27U> names{
        "the whole record",    "schema",           "profile id",        "profile name",  "own address",   "channels",    "channel id", "channel name",   "channel frequency",
        "channel TX",          "groups",           "group id",          "group name",    "group members", "group dwell", "group TX",   "group sounding", "selected group",
        "parked TX frequency", "sounding seconds", "call scan seconds", "TX preference", "auto answer",   "loss policy", "peer",       "AMD text",       "scope"};
    return field < names.size() ? names[field] : std::string_view{"a field"};
}

std::string_view status_words(station::Status status) noexcept
{
    switch (status)
    {
    case station::Status::invalid:
        return "invalid";
    case station::Status::unsupported:
        return "not supported";
    case station::Status::busy:
        return "busy";
    case station::Status::stale:
        return "stale";
    case station::Status::denied:
        return "denied";
    case station::Status::limit:
        return "over its limit";
    case station::Status::persistence_failure:
        return "could not be saved";
    default:
        return "refused";
    }
}

} // namespace

std::string summarize_settings(const station::Settings& settings)
{
    std::string out;
    out += settings.profile_name.empty() ? std::string{"(no profile name)"} : std::string{settings.profile_name.view()};
    out += " · own address ";
    out += settings.own.empty() ? std::string{"not set"} : std::string{settings.own.view()};
    out += " · " + std::to_string(settings.channels.values().size()) + (settings.channels.values().size() == 1U ? " channel" : " channels");
    out += ", " + std::to_string(settings.groups.values().size()) + (settings.groups.values().size() == 1U ? " group" : " groups");
    return out;
}

bool same_settings(const station::SettingsRecord& pc, const station::SettingsRecord& modem) noexcept
{
    // The revision belongs to whichever side saved the record; it is not a setting.
    auto mine = pc.settings;
    if (mine.loss_policy == station::LossPolicy::unconfigured)
    {
        mine.loss_policy = modem.settings.loss_policy; // Not chosen on the PC: not a difference.
    }
    return mine == modem.settings;
}

std::string describe_field_errors(const station::Outcome& outcome)
{
    std::string out;
    for (const auto& error : outcome.errors.values())
    {
        if (!out.empty())
        {
            out += "; ";
        }
        out += std::string{field_name(error.field)};
        if (error.element && !error.element->empty())
        {
            out += " of \"" + std::string{error.element->view()} + "\"";
        }
        if (error.member)
        {
            out += " (item " + std::to_string(static_cast<unsigned>(*error.member) + 1U) + ")";
        }
        out += ": ";
        out += std::string{status_words(error.status)};
    }
    return out;
}

std::filesystem::path backup_path(const std::filesystem::path& record_file, std::int64_t utc_seconds)
{
    // Civil date from days since 1970-01-01 (proleptic Gregorian), so no platform time call is needed.
    auto days = utc_seconds / 86400;
    auto rest = utc_seconds % 86400;
    if (rest < 0)
    {
        rest += 86400;
        --days;
    }
    days += 719468;
    const auto era = (days >= 0 ? days : days - 146096) / 146097;
    const auto day_of_era = days - era * 146097;
    const auto year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    const auto day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    const auto month_part = (5 * day_of_year + 2) / 153;
    const auto day = day_of_year - (153 * month_part + 2) / 5 + 1;
    const auto month = month_part < 10 ? month_part + 3 : month_part - 9;
    const auto year = year_of_era + era * 400 + (month <= 2 ? 1 : 0);
    char stamp[96]{};
    std::snprintf(stamp, sizeof stamp, "%04lld%02lld%02lldT%02lld%02lld%02lldZ", static_cast<long long>(year), static_cast<long long>(month), static_cast<long long>(day),
                  static_cast<long long>(rest / 3600), static_cast<long long>((rest / 60) % 60), static_cast<long long>(rest % 60));
    auto name = record_file.stem().string() + ".backup-" + stamp + record_file.extension().string();
    return record_file.parent_path() / name;
}

void SettingsSync::open_choice(SyncPhase phase, const std::string& message)
{
    mView.phase = phase;
    mView.message = message;
    mView.can_use_pc = mPc.has_value();
    mView.can_use_modem = mModem.has_value();
}

SyncStep SettingsSync::observe(bool connected, const SyncSide& pc, const SyncSide& modem)
{
    if (!connected)
    {
        // The comparison belongs to one connection. What the operator last saw stays only
        // until the next one; a pending choice is not carried across.
        const auto serial = mView.serial;
        mView = {};
        mView.serial = serial;
        mPc.reset();
        mModem.reset();
        mNeedGeneration = 0U;
        mSeenGeneration = 0U;
        mCompared = false;
        return {};
    }
    mSeenGeneration = modem.generation;
    if (mCompared || mView.phase == SyncPhase::applying || mView.phase == SyncPhase::adopting || mView.phase == SyncPhase::failed)
    {
        // Already compared on this connection, or work is in flight, or the profile could not be read.
        // A new record from the modem is noted for a later choice but never acted on by itself.
        if (modem.known && modem.record && modem.generation >= mNeedGeneration)
        {
            mModem = modem.record;
        }
        return {};
    }
    if (!pc.error.empty())
    {
        mView.phase = SyncPhase::failed;
        mView.message = "modem-terminal's saved settings could not be read, so they were not compared with the modem's. " + pc.error + " Nothing was changed.";
        mView.can_use_pc = false;
        mView.can_use_modem = false;
        mCompared = true;
        return {};
    }
    if (!pc.known || !modem.known || modem.generation < mNeedGeneration)
    {
        mView.phase = SyncPhase::waiting;
        return {};
    }
    mCompared = true;
    mPcWithPolicy.reset();
    mPc = pc.record;
    mModem = modem.record;
    mView.pc_summary = pc.record ? summarize_settings(pc.record->settings) : std::string{};
    mView.modem_summary = modem.record ? summarize_settings(modem.record->settings) : std::string{};
    if (!pc.record && !modem.record)
    {
        mView.phase = SyncPhase::in_sync;
        mView.message = "Neither modem-terminal nor the modem has saved settings yet.";
        mView.can_use_pc = false;
        mView.can_use_modem = false;
        return {};
    }
    if (!pc.record)
    {
        // No profile on the PC yet: the modem's record becomes it. Nothing is lost on either side.
        mView.phase = SyncPhase::adopting;
        mView.message = "modem-terminal has no saved settings; using the modem's.";
        mView.can_use_pc = false;
        mView.can_use_modem = false;
        return {SyncStep::Kind::adopt_on_pc, *modem.record, false, {}};
    }
    if (!modem.record)
    {
        open_choice(SyncPhase::modem_empty, "The modem holds no settings. You can send modem-terminal's settings to it.");
        mView.can_use_modem = false;
        mView.needs_loss_policy = pc.record->settings.loss_policy == station::LossPolicy::unconfigured;
        return {};
    }
    if (same_settings(*pc.record, *modem.record))
    {
        mView.phase = SyncPhase::in_sync;
        mView.message = "The modem's settings match modem-terminal's.";
        mView.can_use_pc = false;
        mView.can_use_modem = false;
        return {};
    }
    ++mView.serial;
    open_choice(SyncPhase::differs, "The embedded modem's settings differ from modem-terminal's. Which do you want to use?");
    mView.needs_loss_policy = pc.record->settings.loss_policy == station::LossPolicy::unconfigured && modem.record->settings.loss_policy == station::LossPolicy::unconfigured;
    return {};
}

SyncStep SettingsSync::choose_pc(station::LossPolicy picked)
{
    if ((mView.phase != SyncPhase::differs && mView.phase != SyncPhase::modem_empty) || !mPc)
    {
        return {};
    }
    auto sending = *mPc;
    mPcWithPolicy.reset();
    if (sending.settings.loss_policy == station::LossPolicy::unconfigured)
    {
        // The modem will not take policy 0 over a configured one, and a modem at 0 keeps its
        // station inhibited. So: the modem's own policy goes in its place, else the operator's pick.
        if (mModem && mModem->settings.loss_policy != station::LossPolicy::unconfigured)
        {
            sending.settings.loss_policy = mModem->settings.loss_policy;
        }
        else if (picked != station::LossPolicy::unconfigured)
        {
            sending.settings.loss_policy = picked;
        }
        else
        {
            mView.needs_loss_policy = true;
            mView.message =
                "Neither the modem nor modem-terminal has a controller-loss policy. Choose one (continue, receive and scan only, or stop) first: with none the modem will not start receive or a scan.";
            return {};
        }
        mPcWithPolicy = sending;
    }
    mView.phase = SyncPhase::applying;
    mView.message = "Sending modem-terminal's settings to the modem...";
    mView.can_use_pc = false;
    mView.can_use_modem = false;
    mView.needs_loss_policy = false;
    return {SyncStep::Kind::apply_to_modem, sending, false, {}};
}

SyncStep SettingsSync::choose_modem()
{
    if (mView.phase != SyncPhase::differs || !mModem)
    {
        return {};
    }
    mView.phase = SyncPhase::adopting;
    mView.message = "Saving the modem's settings as modem-terminal's...";
    mView.can_use_pc = false;
    mView.can_use_modem = false;
    return {SyncStep::Kind::adopt_on_pc, *mModem, mPc.has_value(), {}};
}

SyncStep SettingsSync::apply_finished(const SyncApplyResult& result)
{
    if (mView.phase != SyncPhase::applying)
    {
        return {};
    }
    if (result.completed)
    {
        mView.phase = SyncPhase::resolved;
        mView.message = "The modem now runs modem-terminal's settings, saved on the modem.";
        mView.can_use_pc = false;
        mView.can_use_modem = false;
        if (mPcWithPolicy)
        {
            // The PC profile had no policy: it is saved with the one the modem now holds, so it is configured.
            mView.phase = SyncPhase::adopting;
            const auto record = *std::exchange(mPcWithPolicy, std::nullopt);
            return {SyncStep::Kind::adopt_on_pc, record, false,
                    "The modem now runs modem-terminal's settings, saved on the modem. modem-terminal's profile now has the modem's controller-loss policy."};
        }
        return {};
    }
    const bool was_empty = !mModem.has_value();
    std::string text;
    switch (result.status)
    {
    case station::Status::busy:
        text = "The modem is scanning or busy, so it kept its settings. Stop the scan, then choose again.";
        break;
    case station::Status::stale:
        // The modem's settings changed since they were read: read them again and compare again.
        mCompared = false;
        mNeedGeneration = mSeenGeneration + 1U;
        mView.phase = SyncPhase::waiting;
        mView.message = "The modem's settings changed while you were choosing. Comparing again...";
        mView.can_use_pc = false;
        mView.can_use_modem = false;
        return {};
    case station::Status::denied:
        text = "The modem refused modem-terminal's settings and kept its own";
        break;
    default:
        text = "The modem did not accept modem-terminal's settings and kept its own";
        break;
    }
    if (result.status != station::Status::busy)
    {
        if (!result.field_errors.empty())
        {
            text += ": " + result.field_errors + ".";
        }
        else if (!result.diagnostic.empty())
        {
            text += ": " + result.diagnostic;
        }
        else
        {
            text += ".";
        }
        text += " Nothing was changed on the modem.";
    }
    open_choice(was_empty ? SyncPhase::modem_empty : SyncPhase::differs, text);
    if (was_empty)
    {
        mView.can_use_modem = false;
    }
    return {};
}

void SettingsSync::adopt_finished(bool saved, const std::string& detail)
{
    if (mView.phase != SyncPhase::adopting)
    {
        return;
    }
    mView.can_use_pc = false;
    mView.can_use_modem = false;
    if (saved)
    {
        mView.phase = SyncPhase::resolved;
        mView.message = detail.empty() ? std::string{"modem-terminal now uses the modem's settings."} : detail;
        return;
    }
    // The modem's record could not be saved on the PC: both sides are as they were.
    open_choice(mPc ? SyncPhase::differs : SyncPhase::failed, "The modem's settings could not be saved on this PC; nothing was changed. " + detail);
}

} // namespace modem_app::terminal
