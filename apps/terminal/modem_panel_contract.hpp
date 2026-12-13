/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// What the Modem tab shows and asks for: where the ALE station runs, how the
// connection to an embedded modem stands, and what the modem says of itself.
//
// 50K view: the operator picks whether the ALE station runs on this PC (with the
// Audio and Radio tabs) or on an embedded modem on a COM port. For the modem, the
// tab connects and disconnects and shows the modem's identity, state and the
// operations it offers. Everything shown is copied text and values: the controller
// builds this from the station provider's own answers and the tab only draws it.
//
// Detailed view: the choice of where the station runs is saved in a small file, read at
// the next start, and acted on at once when the station is idle: the station that runs
// is retired through its checked close and the other kind is started in the same
// terminal. It is never moved while ALE receive is on here or a modem is connected.
// Nothing here sends a station command: connecting reads the modem, and the receive
// switch is the operator's own command.
//
// 5th-grade view: a little control panel with a switch for "radio box on this
// computer or on the cable", a Connect button and a list of what the box said.

#include "settings_sync.hpp"
#include "terminal/station_host.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace modem_app::terminal
{

enum class ModemBackend : std::uint8_t
{
    local,   // The station runs on this PC with its Audio and Radio.
    embedded // The station runs on the embedded modem on a COM port.
};

struct ModemBackendSettings
{
    ModemBackend backend{ModemBackend::local};
    std::string port{}; // The COM port last used for the embedded modem.
    friend bool operator==(const ModemBackendSettings&, const ModemBackendSettings&) = default;
};

struct ModemActionState
{
    bool available{};
    std::string reason{};
};

struct ModemPanelSnapshot
{
    std::uint64_t revision{};
    std::string settings_error{};             // PC persistence error, independent of connection status.
    ModemBackendSettings saved{};              // Where the next start will run the station.
    ModemBackend running{ModemBackend::local}; // Where this run does.
    bool embedded_offered{};                   // The package ships the embedded modem provider.
    // The connection (embedded only).
    RemoteLinkPhase phase{RemoteLinkPhase::idle};
    std::string port{};
    std::string diagnostic{};
    bool utc_synchronized{};
    // The modem, once it has answered.
    bool have_modem{};
    std::string device_id{};
    std::string firmware{};
    std::string station_revision{};
    std::string core_revision{};
    std::vector<std::string> operations{}; // The operations the modem offers, by name.
    // Its state, as last read; stale once the connection is not connected.
    bool have_state{};
    std::vector<std::string> state_lines{};
    bool receiving{};
    std::string receive_fault{};
    // What the operator may do now, each with its reason.
    ModemActionState connect{};
    ModemActionState disconnect{};
    ModemActionState set_receive{};
    ModemActionState resume{}; // Clear the hold after the modem lost its controller.
    bool holding{};            // The modem is holding after it lost its controller.
    // The first-connect comparison of the PC's settings with the modem's.
    SyncView sync{};
    // A one-line summary for the header and the ALE tab.
    std::string summary{};
};

} // namespace modem_app::terminal
