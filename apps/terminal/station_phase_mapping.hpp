/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_station_panel_contract.hpp"
#include "shared/station/ale_contract.hpp"

namespace modem_app::terminal
{
// Named domain-to-presentation mappings. No default case: a new domain phase
// must be handled explicitly. Invalid numeric input fails closed for display.
[[nodiscard]] constexpr StationScanPhase panel_phase(station::ScanPhase value) noexcept
{
    switch (value)
    {
    case station::ScanPhase::stopped: return StationScanPhase::stopped;
    case station::ScanPhase::tuning: return StationScanPhase::tuning;
    case station::ScanPhase::settling: return StationScanPhase::settling;
    case station::ScanPhase::scanning: return StationScanPhase::scanning;
    case station::ScanPhase::signal_hold: return StationScanPhase::signal_hold;
    case station::ScanPhase::manual_hold: return StationScanPhase::manual_hold;
    case station::ScanPhase::faulted: return StationScanPhase::faulted;
    }
    return StationScanPhase::faulted;
}

[[nodiscard]] constexpr StationLinkPhase panel_phase(station::LinkPhase value) noexcept
{
    switch (value)
    {
    case station::LinkPhase::idle: return StationLinkPhase::idle;
    case station::LinkPhase::calling: return StationLinkPhase::calling;
    case station::LinkPhase::waiting_response: return StationLinkPhase::waiting_for_response;
    case station::LinkPhase::responding: return StationLinkPhase::responding;
    case station::LinkPhase::waiting_ack: return StationLinkPhase::waiting_for_ack;
    case station::LinkPhase::linked: return StationLinkPhase::linked;
    case station::LinkPhase::retiring: return StationLinkPhase::retiring;
    case station::LinkPhase::faulted: return StationLinkPhase::faulted;
    }
    return StationLinkPhase::faulted;
}

[[nodiscard]] constexpr StationMessagePhase panel_phase(station::MessagePhase value) noexcept
{
    switch (value)
    {
    case station::MessagePhase::idle: return StationMessagePhase::idle;
    case station::MessagePhase::pending: return StationMessagePhase::pending;
    case station::MessagePhase::cancelling: return StationMessagePhase::cancelling;
    case station::MessagePhase::transmitted: return StationMessagePhase::transmitted;
    case station::MessagePhase::failed: return StationMessagePhase::failed;
    case station::MessagePhase::cancelled: return StationMessagePhase::cancelled;
    }
    return StationMessagePhase::failed;
}

} // namespace modem_app::terminal
