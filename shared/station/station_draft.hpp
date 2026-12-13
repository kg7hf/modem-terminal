/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/m141/modulation/ale_tx_render.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace modem_app::terminal
{

// The link inactivity timeout's default and longest value, in seconds: the
// settings record's own (shared/station/ale_contract.hpp), named here so the
// draft does not depend on the contract's header.
inline constexpr std::uint32_t station_default_link_timeout_s = 30U;
inline constexpr std::uint32_t station_max_link_timeout_s = 3600U;

// The portable station draft: the exact value the operator contract exposes,
// shared here so persistence never depends on the UI headers.
struct StationDraft
{
    std::string profile_name{"Session"};
    std::string own_address{};
    std::optional<std::uint64_t> declared_frequency_hz{};
    std::uint32_t sounding_duration_s{::modem::m141::ale_default_sounding_duration_s};
    std::uint32_t call_scan_duration_s{::modem::m141::ale_default_call_scan_duration_s};
    // A link with no ALE traffic for this long is ended: 0 for no timeout, else
    // 1 to 3600 s. The value is a field of the station's settings record and of
    // nothing else. The profile file of an earlier version has no such value,
    // so a draft read from that file has the default.
    std::uint32_t link_timeout_s{station_default_link_timeout_s};
    friend bool operator==(const StationDraft&, const StationDraft&) = default;
};

} // namespace modem_app::terminal
