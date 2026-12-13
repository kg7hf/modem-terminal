/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_phase_mapping.hpp"
#include <catch2/catch_test_macros.hpp>

namespace modem_app::terminal
{
TEST_CASE("Station presentation maps named phases without ordinal coupling", "[station][presentation]")
{
    CHECK(panel_phase(station::ScanPhase::stopped) == StationScanPhase::stopped);
    CHECK(panel_phase(station::ScanPhase::tuning) == StationScanPhase::tuning);
    CHECK(panel_phase(station::ScanPhase::settling) == StationScanPhase::settling);
    CHECK(panel_phase(station::ScanPhase::scanning) == StationScanPhase::scanning);
    CHECK(panel_phase(station::ScanPhase::signal_hold) == StationScanPhase::signal_hold);
    CHECK(panel_phase(station::ScanPhase::manual_hold) == StationScanPhase::manual_hold);
    CHECK(panel_phase(station::ScanPhase::faulted) == StationScanPhase::faulted);
    CHECK(panel_phase(static_cast<station::ScanPhase>(255U)) == StationScanPhase::faulted);
    CHECK(panel_phase(station::LinkPhase::idle) == StationLinkPhase::idle);
    CHECK(panel_phase(station::LinkPhase::calling) == StationLinkPhase::calling);
    CHECK(panel_phase(station::LinkPhase::waiting_response) == StationLinkPhase::waiting_for_response);
    CHECK(panel_phase(station::LinkPhase::responding) == StationLinkPhase::responding);
    CHECK(panel_phase(station::LinkPhase::waiting_ack) == StationLinkPhase::waiting_for_ack);
    CHECK(panel_phase(station::LinkPhase::linked) == StationLinkPhase::linked);
    CHECK(panel_phase(station::LinkPhase::retiring) == StationLinkPhase::retiring);
    CHECK(panel_phase(station::LinkPhase::faulted) == StationLinkPhase::faulted);
    CHECK(panel_phase(static_cast<station::LinkPhase>(255U)) == StationLinkPhase::faulted);
    CHECK(panel_phase(station::MessagePhase::idle) == StationMessagePhase::idle);
    CHECK(panel_phase(station::MessagePhase::pending) == StationMessagePhase::pending);
    CHECK(panel_phase(station::MessagePhase::cancelling) == StationMessagePhase::cancelling);
    CHECK(panel_phase(station::MessagePhase::transmitted) == StationMessagePhase::transmitted);
    CHECK(panel_phase(station::MessagePhase::failed) == StationMessagePhase::failed);
    CHECK(panel_phase(station::MessagePhase::cancelled) == StationMessagePhase::cancelled);
    CHECK(panel_phase(static_cast<station::MessagePhase>(255U)) == StationMessagePhase::failed);
}
} // namespace modem_app::terminal
