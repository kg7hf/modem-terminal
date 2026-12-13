/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "operator_contract.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// The Radio panel's portable view contract. A controller owns the radio module
// and publishes copies of this snapshot; the Qt view renders them and submits
// commands back. Nothing here holds a module, a port or a Qt type.

enum class RadioPanelAction : std::uint8_t
{
    connect,
    disconnect,
    tune,
    retry_stop,
    count
};

inline constexpr auto radio_panel_action_count = static_cast<std::size_t>(RadioPanelAction::count);

// What the operator can rely on. receive_confirmed comes only from the radio's
// own read-back; unknown means a serial or acknowledgment fault left the radio
// state unproven, so tuning is refused until a checked unkey recovers it.
enum class RadioPanelState : std::uint8_t
{
    no_module,
    disconnected,
    connecting,
    receive_confirmed,
    preparing_transmit, // Checked Radio preparation; payload transmit is not ready yet.
    // The radio's own read-back says transmit: the ALE station keyed it
    // through this connection. Never shown as receive or unknown.
    transmit_confirmed,
    unknown,
    busy_elsewhere,
    stopping,
    stop_retry,
    faulted
};

// The CI-V speeds the page can offer. A radio choice lists only the
// intersection of what its provider's backend can set and what the model is
// known to support; this list promises neither.
inline constexpr std::array<std::uint32_t, 8U> civ_baud_rates{300U, 1200U, 4800U, 9600U, 19200U, 38400U, 57600U, 115200U};

enum class SerialFraming : std::uint8_t
{
    n81,
    n82,
    e71,
    o71
};

enum class SerialFlowControl : std::uint8_t
{
    none,
    rts_cts,
    xon_xoff
};

// How the transmit path keys the radio. VOX keys nothing: the radio's
// own voice operation does it. CAT sends key commands to the radio. RTS or DTR
// asserts that serial control line, on the radio's port or a separate PTT
// device, and sends no command at all. Stored as configuration only; the host
// separately admits each transmit request through the connected Radio owner.
enum class PttMethod : std::uint8_t
{
    vox,
    cat,
    rts,
    dtr
};

// One radio the user can choose, as the controller describes it. Each list is
// the intersection of provider support and the model's known capabilities; the
// page offers nothing else.
struct RadioModelChoice
{
    std::string id{};
    std::string name{};
    // Icom CI-V radios have a bus address (IC-9100 7Ch, IC-7300 94h; 00h answers
    // any radio). Absent for radios without one, such as Kenwood or Yaesu ASCII CAT.
    std::optional<std::uint8_t> default_civ_address{};
    // Which radio input carries the data audio, as the radio's own profiles name
    // it (for example "USB" or "ACC"). Empty when the radio has no such choice.
    std::vector<std::string> data_inputs{};
    std::vector<std::uint32_t> baud_rates{};
    std::vector<SerialFraming> framings{};
    std::vector<SerialFlowControl> flow_controls{};
    std::vector<PttMethod> ptt_methods{};
    // False for a generic or fixed radio: no commands go to it, so there is no
    // tuning or read-back, only VOX or an RTS or DTR line to key it.
    bool sends_commands{true};
    // The radio can switch its antenna tuner in or out of line on command.
    bool tuner_control{};
    // The package can drive an external antenna switch / PTT-out interface
    // with this radio. False hides the option rather than storing a setting
    // nothing would apply.
    bool antenna_switch{};
    // False when the provider always talks to default_civ_address: the page
    // shows the address read-only instead of storing one nothing would use.
    bool civ_address_editable{true};
};

// The user's radio setup: which radio, on which port, with which serial settings.
struct RadioSetupDraft
{
    std::string model_id{};
    std::string device{};
    std::optional<std::uint8_t> civ_address{};
    std::string data_input{};
    std::uint32_t baud{19200U};
    SerialFraming framing{SerialFraming::n81};
    SerialFlowControl flow_control{SerialFlowControl::none};
    PttMethod ptt{PttMethod::cat};
    // For RTS or DTR keying: a separate PTT device's port, or empty for the radio's own port.
    std::string ptt_device{};
    // Ask the Radio owner to prepare its tuner before reporting TX ready.
    bool tuner_control{};
    // An external antenna switch / PTT-out interface is enabled; its device is configured separately.
    bool antenna_switch{};
    friend bool operator==(const RadioSetupDraft&, const RadioSetupDraft&) = default;
};

[[nodiscard]] constexpr const char* framing_label(SerialFraming framing) noexcept
{
    switch (framing)
    {
    case SerialFraming::n81:
        return "8N1";
    case SerialFraming::n82:
        return "8N2";
    case SerialFraming::e71:
        return "7E1";
    case SerialFraming::o71:
        return "7O1";
    }
    return "?";
}

[[nodiscard]] constexpr const char* flow_label(SerialFlowControl flow) noexcept
{
    switch (flow)
    {
    case SerialFlowControl::none:
        return "None";
    case SerialFlowControl::rts_cts:
        return "RTS/CTS";
    case SerialFlowControl::xon_xoff:
        return "XON/XOFF";
    }
    return "?";
}

[[nodiscard]] constexpr const char* ptt_label(PttMethod ptt) noexcept
{
    switch (ptt)
    {
    case PttMethod::vox:
        return "VOX";
    case PttMethod::cat:
        return "CAT";
    case PttMethod::rts:
        return "RTS";
    case PttMethod::dtr:
        return "DTR";
    }
    return "?";
}

struct RadioPanelSnapshot
{
    std::uint64_t revision{};
    // A fake serial transport is loaded: the view must never look like a radio.
    bool simulated{};
    // The chosen radio's display name, such as "Icom IC-9100 (CI-V)"; empty when no module is loaded.
    std::string radio_type{};
    RadioSetupDraft setup{};
    RadioPanelState state{RadioPanelState::no_module};
    // The frequency last asked for, kept separate from what the radio confirmed.
    std::optional<std::uint64_t> requested_hz{};
    // Only a read-back sets this, and a confirmed tune implies USB. A failed tune clears it.
    std::optional<std::uint64_t> confirmed_hz{};
    std::string status{};
    std::string fault{};
    std::array<ActionState, radio_panel_action_count> actions{};

    [[nodiscard]] const ActionState& action(RadioPanelAction action) const noexcept { return actions[static_cast<std::size_t>(action)]; }
};

// Supplied by the controller that owns the radio. The view calls these on the
// GUI thread; the controller queues the work and answers with a later snapshot.
struct RadioPanelCommands
{
    std::function<ModuleStatus(RadioPanelAction, std::optional<std::uint64_t> frequency_hz)> submit{};
    std::function<SettingsResult(const RadioSetupDraft&)> apply_setup{};
};

} // namespace modem_app::terminal
