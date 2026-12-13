/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/station_profile_store.hpp"

#include "shared/ale/station_profile.hpp"

#include <algorithm>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

// The codec already enforces the identity-address and positive-metadata rules
// on every load and save; the draft only tightens the name to the controller's
// stricter 63-byte nonblank limit.
constexpr std::size_t profile_name_limit = 63U;

[[nodiscard]] Status validate_draft_name(const StationDraft& draft) noexcept
{
    const auto forbidden = [](unsigned char byte) noexcept { return byte < 0x20U || byte == 0x7FU; };
    const auto nonblank = [](char byte) noexcept { return byte != ' '; };
    if (draft.profile_name.empty() || draft.profile_name.size() > profile_name_limit || std::ranges::any_of(draft.profile_name, forbidden) || !std::ranges::any_of(draft.profile_name, nonblank))
    {
        return {StatusCode::invalid_configuration, "Enter a profile name from 1 to 63 UTF-8 bytes"};
    }
    return Status::success();
}

// Replay-safe means representable as a pure draft: nothing operational.
[[nodiscard]] bool replay_safe(const modem_app::AleStationProfile& profile) noexcept
{
    return profile.source_kind == modem_app::AleSourceKind::replay && profile.channels.empty() && profile.scan_lists.empty() && profile.input_identity.empty() && profile.radio_identity.empty() &&
           profile.selected_channel_id.empty() && profile.selected_scan_list_id.empty();
}

} // namespace

Result<StationDraft> load_station_draft(const std::filesystem::path& path) noexcept
{
    auto loaded = modem_app::load_ale_station_profile(path);
    if (!loaded)
    {
        return loaded.error();
    }
    if (!replay_safe(loaded.value()))
    {
        return Status{StatusCode::unavailable, "Profile holds operational station content; use the explicit legacy import"};
    }
    StationDraft draft{std::move(loaded.value().name), std::move(loaded.value().own_address), loaded.value().declared_frequency_hz,
                       loaded.value().sounding_duration_s.value_or(::modem::m141::ale_default_sounding_duration_s),
                       loaded.value().call_scan_duration_s.value_or(::modem::m141::ale_default_call_scan_duration_s)};
    if (const auto valid = validate_draft_name(draft); !valid.is_ok())
    {
        return valid;
    }
    return draft;
}

Status save_station_draft(const std::filesystem::path& path, const StationDraft& draft) noexcept
{
    if (const auto valid = validate_draft_name(draft); !valid.is_ok())
    {
        return valid;
    }
    modem_app::AleStationProfile profile{};
    profile.name = draft.profile_name;
    profile.own_address = draft.own_address;
    profile.source_kind = modem_app::AleSourceKind::replay;
    profile.declared_frequency_hz = draft.declared_frequency_hz;
    profile.sounding_duration_s = draft.sounding_duration_s;
    profile.call_scan_duration_s = draft.call_scan_duration_s;
    // The codec validates again and replaces the file atomically, so a failed
    // save of any kind leaves the previous valid profile in place.
    return modem_app::save_ale_station_profile(path, profile);
}

Result<StationDraft> import_legacy_station_draft(const std::filesystem::path& path) noexcept
{
    auto loaded = modem_app::load_ale_station_profile(path);
    if (!loaded)
    {
        return loaded.error();
    }
    // Only the identity survives the reduction: no bindings, channels, scan
    // lists, policies or declared frequency can restore authority.
    StationDraft draft{std::move(loaded.value().name), std::move(loaded.value().own_address), std::nullopt, ::modem::m141::ale_default_sounding_duration_s};
    if (const auto valid = validate_draft_name(draft); !valid.is_ok())
    {
        return valid;
    }
    return draft;
}

} // namespace modem_app::terminal
