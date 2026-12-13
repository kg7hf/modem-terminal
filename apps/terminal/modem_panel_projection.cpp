/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem_panel_projection.hpp"

#include <algorithm>
#include <utility>

namespace modem_app::terminal
{
namespace
{

// --- The Modem tab's words ---------------------------------------------------------------

std::string_view operation_name(station::Operation operation) noexcept
{
    using station::Operation;
    switch (operation)
    {
    case Operation::hello:
        return "Hello";
    case Operation::heartbeat:
        return "Heartbeat";
    case Operation::get_snapshot:
        return "Read state";
    case Operation::get_request_result:
        return "Read a command's result";
    case Operation::detach:
        return "Detach";
    case Operation::get_time:
        return "Read time";
    case Operation::set_utc:
        return "Set UTC";
    case Operation::read_settings:
        return "Read settings";
    case Operation::validate_settings:
        return "Check settings";
    case Operation::apply_settings:
        return "Apply settings";
    case Operation::save_settings:
        return "Save settings";
    case Operation::set_receive_enabled:
        return "Receive on and off";
    case Operation::scan:
        return "Scan, hold, resume and stop";
    case Operation::set_transmit_enabled:
        return "TX permission";
    case Operation::sound:
        return "Sound";
    case Operation::call:
        return "Call";
    case Operation::call_with_message:
        return "Call with message";
    case Operation::send_linked_message:
        return "Send linked message";
    case Operation::unlink:
        return "Unlink";
    case Operation::stop_ale:
        return "Stop ALE";
    case Operation::resume_after_controller_loss:
        return "Resume after loss";
    case Operation::read_events:
        return "Read events";
    case Operation::read_radio:
        return "Read the radio setup";
    case Operation::apply_radio:
        return "Apply a radio setup";
    }
    return "Unknown operation";
}

std::string_view receive_name(station::ReceivePhase phase) noexcept
{
    switch (phase)
    {
    case station::ReceivePhase::stopped:
        return "stopped";
    case station::ReceivePhase::starting:
        return "starting";
    case station::ReceivePhase::receiving:
        return "receiving";
    case station::ReceivePhase::stopping:
        return "stopping";
    case station::ReceivePhase::faulted:
        return "faulted";
    }
    return "unknown";
}

std::string_view scan_name(station::ScanPhase phase) noexcept
{
    switch (phase)
    {
    case station::ScanPhase::stopped:
        return "stopped";
    case station::ScanPhase::tuning:
        return "tuning";
    case station::ScanPhase::settling:
        return "settling";
    case station::ScanPhase::scanning:
        return "scanning";
    case station::ScanPhase::signal_hold:
        return "holding on a signal";
    case station::ScanPhase::manual_hold:
        return "held";
    case station::ScanPhase::faulted:
        return "faulted";
    }
    return "unknown";
}

std::string_view link_name(station::LinkPhase phase) noexcept
{
    switch (phase)
    {
    case station::LinkPhase::idle:
        return "idle";
    case station::LinkPhase::calling:
        return "calling";
    case station::LinkPhase::waiting_response:
        return "waiting for a response";
    case station::LinkPhase::responding:
        return "responding";
    case station::LinkPhase::waiting_ack:
        return "waiting for an acknowledgement";
    case station::LinkPhase::linked:
        return "linked";
    case station::LinkPhase::retiring:
        return "retiring";
    case station::LinkPhase::faulted:
        return "faulted";
    }
    return "unknown";
}

std::string_view policy_name(station::LossPolicy policy) noexcept
{
    switch (policy)
    {
    case station::LossPolicy::unconfigured:
        return "not chosen";
    case station::LossPolicy::continue_operation:
        return "continue operation";
    case station::LossPolicy::receive_scan_only:
        return "receive and scan only";
    case station::LossPolicy::stop_ale:
        return "stop ALE";
    }
    return "unknown";
}

std::string_view readiness_name(station::Readiness readiness) noexcept
{
    switch (readiness)
    {
    case station::Readiness::unavailable:
        return "unavailable";
    case station::Readiness::not_ready:
        return "not ready";
    case station::Readiness::ready:
        return "ready";
    case station::Readiness::faulted:
        return "faulted";
    }
    return "unknown";
}

std::string_view hold_name(station::HoldCause cause) noexcept
{
    switch (cause)
    {
    case station::HoldCause::none:
        return "";
    case station::HoldCause::policy_unconfigured:
        return "the controller-loss policy has not been chosen";
    case station::HoldCause::controller_receive_only:
        return "receive only after the controller was lost";
    case station::HoldCause::controller_stop:
        return "stopped after the controller was lost";
    case station::HoldCause::explicit_stop:
        return "stopped on request";
    case station::HoldCause::runtime_fault:
        return "a runtime fault";
    }
    return "unknown";
}

std::string hex_bytes(std::span<const std::uint8_t> bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2U);
    for (const auto byte : bytes)
    {
        out.push_back(digits[byte >> 4U]);
        out.push_back(digits[byte & 0x0FU]);
    }
    return out;
}

} // namespace

// The panel for the Modem tab from what the station provider last said.
ModemPanelSnapshot make_modem_panel(const std::optional<RemoteStationView>& remote, const ModemBackendSettings& saved, bool embedded, bool offered, std::string_view detail,
                                    std::string_view receive_fault)
{
    ModemPanelSnapshot panel{};
    panel.saved = saved;
    panel.running = embedded ? ModemBackend::embedded : ModemBackend::local;
    panel.embedded_offered = offered;
    if (!embedded)
    {
        panel.connect = {false, "This run uses the station on this PC. Choose Embedded modem on the Modem tab."};
        panel.disconnect = {false, "There is no modem connection."};
        panel.set_receive = {false, "This run uses the station on this PC."};
        panel.resume = {false, "This run uses the station on this PC."};
        panel.summary = "Station: this PC";
        return panel;
    }
    if (!remote)
    {
        panel.diagnostic = "The embedded modem provider could not be loaded.";
        panel.connect = {false, panel.diagnostic};
        panel.disconnect = {false, "There is no modem connection."};
        panel.set_receive = {false, "There is no modem connection."};
        panel.summary = "Modem: provider not loaded";
        return panel;
    }
    const auto& link = remote->link;
    panel.phase = link.phase;
    panel.port = link.port.data();
    panel.diagnostic = link.diagnostic.data();
    panel.utc_synchronized = link.utc_synchronized;
    const bool live = link.phase == RemoteLinkPhase::connecting || link.phase == RemoteLinkPhase::connected || link.phase == RemoteLinkPhase::ending;
    panel.connect = live ? ModemActionState{false, "Already connected, or connecting."} : ModemActionState{true, {}};
    panel.disconnect = link.phase == RemoteLinkPhase::connecting || link.phase == RemoteLinkPhase::connected ? ModemActionState{true, {}} : ModemActionState{false, "There is no modem connection."};
    if (remote->have_info)
    {
        const auto& info = remote->info;
        panel.have_modem = true;
        panel.device_id = hex_bytes(info.device_id.values());
        panel.firmware = std::string{info.firmware.view()};
        panel.station_revision = std::string{info.station_revision.view()};
        panel.core_revision = std::string{info.core_revision.view()};
        for (const auto& capability : info.capabilities.values())
        {
            // The session's own operations are not the operator's to use.
            if (station::is_station_command(capability.operation))
            {
                panel.operations.emplace_back(operation_name(capability.operation));
            }
        }
    }
    panel.set_receive = {false, "Connect to the modem first."};
    panel.resume = {false, "Connect to the modem first."};
    if (remote->have_snapshot)
    {
        const auto& snapshot = remote->snapshot;
        panel.have_state = true;
        panel.receiving = snapshot.receive == station::ReceivePhase::receiving;
        const bool connected = link.phase == RemoteLinkPhase::connected;
        auto add = [&panel](std::string line) { panel.state_lines.push_back(std::move(line)); };
        if (!connected)
        {
            add("Last state read before the connection ended; the modem's present state is not known.");
        }
        add("Receive: " + std::string{receive_name(snapshot.receive)} + ", scan: " + std::string{scan_name(snapshot.scan)} + ", link: " + std::string{link_name(snapshot.link)});
        add(std::string{"Transmit: permission "} + (snapshot.tx_preference ? "on" : "off") + ", effective " + (snapshot.tx_effective ? "yes" : "no") + "; receive " +
            std::string{readiness_name(snapshot.rx_readiness)} + ", transmit " + std::string{readiness_name(snapshot.tx_readiness)});
        add("Controller-loss policy: active " + std::string{policy_name(snapshot.active_loss_policy)} + ", saved " + std::string{policy_name(snapshot.saved_loss_policy)});
        if (snapshot.hold != station::HoldCause::none)
        {
            add("The modem is holding: " + std::string{hold_name(snapshot.hold)});
        }
        if (snapshot.inhibit != station::Inhibit::none)
        {
            add("Why TX is held: " + std::string{station_inhibit_text(snapshot.inhibit)});
        }
        add("Settings: active revision " + std::to_string(snapshot.scope.config_revision) + ", saved revision " + std::to_string(snapshot.saved_revision));
        add("Events: next " + std::to_string(snapshot.event_next) + ", oldest kept " + std::to_string(snapshot.event_first_retained) + ", dropped " + std::to_string(snapshot.event_dropped));
        if (!snapshot.diagnostic.empty())
        {
            add("The modem says: " + std::string{snapshot.diagnostic.view()});
        }
        if (connected)
        {
            panel.holding = snapshot.hold == station::HoldCause::controller_receive_only || snapshot.hold == station::HoldCause::controller_stop;
            const auto resume = std::ranges::find_if(snapshot.actions.values(),
                                                     [](const station::ActionState& action) { return action.operation == station::Operation::resume_after_controller_loss && action.variant == 0U; });
            if (!panel.holding)
            {
                panel.resume = {false, "The modem is not holding after losing its controller."};
            }
            else if (resume == snapshot.actions.values().end())
            {
                panel.resume = {false, "This modem does not offer Resume."};
            }
            else if (!resume->available)
            {
                panel.resume = {false, std::string{station_inhibit_text(resume->reason)}};
            }
            else
            {
                panel.resume = {true, {}};
            }
            const std::uint8_t variant = panel.receiving ? 0U : 1U;
            const auto found = std::ranges::find_if(snapshot.actions.values(),
                                                    [variant](const station::ActionState& action) { return action.operation == station::Operation::set_receive_enabled && action.variant == variant; });
            if (found == snapshot.actions.values().end())
            {
                panel.set_receive = {false, "This modem does not offer receive control."};
            }
            else if (!found->available)
            {
                const auto reason = station_inhibit_text(found->reason);
                panel.set_receive = {false, reason.empty() ? std::string{"The modem cannot do it now."} : std::string{reason}};
            }
            else
            {
                panel.set_receive = {true, {}};
            }
        }
    }
    panel.receive_fault = std::string{receive_fault};
    if (!detail.empty() && panel.diagnostic.empty())
    {
        panel.diagnostic = std::string{detail};
    }
    switch (link.phase)
    {
    case RemoteLinkPhase::idle:
        panel.summary = "Modem: not connected";
        break;
    case RemoteLinkPhase::connecting:
        panel.summary = "Modem: connecting on " + panel.port;
        break;
    case RemoteLinkPhase::connected:
        panel.summary = "Modem: connected on " + panel.port + " · receive " + (panel.receiving ? "on" : "off");
        break;
    case RemoteLinkPhase::ending:
        panel.summary = "Modem: disconnecting";
        break;
    case RemoteLinkPhase::closed:
        panel.summary = "Modem: disconnected";
        break;
    case RemoteLinkPhase::failed:
        panel.summary = "Modem: connection lost";
        break;
    }
    return panel;
}

// Whether anything the tab shows has changed since the last publication.
std::string modem_panel_key(const ModemPanelSnapshot& panel)
{
    std::string key = panel.summary;
    key += '|';
    key += panel.port;
    key += '|';
    key += std::to_string(static_cast<int>(panel.phase));
    key += '|';
    key += panel.diagnostic;
    key += panel.utc_synchronized ? "|u" : "|-";
    key += panel.receive_fault;
    for (const auto& line : panel.state_lines)
    {
        key += '|';
        key += line;
    }
    key += panel.connect.available ? "|c" : "|-";
    key += panel.disconnect.available ? "|d" : "|-";
    key += panel.set_receive.available ? "|r" : "|-";
    key += panel.set_receive.reason;
    key += panel.resume.available ? "|s" : "|-";
    key += panel.device_id;
    key += '|' + std::to_string(static_cast<int>(panel.sync.phase)) + '|' + std::to_string(panel.sync.serial) + '|' + panel.sync.message + '|' + panel.sync.pc_summary + '|' + panel.sync.modem_summary;
    key += panel.sync.can_use_pc ? "|p" : "|-";
    key += panel.sync.can_use_modem ? "|m" : "|-";
    return key;
}


} // namespace modem_app::terminal
