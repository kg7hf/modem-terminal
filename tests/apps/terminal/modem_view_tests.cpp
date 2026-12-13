/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Modem tab alone, against the frozen ModemPanelSnapshot and its commands: what it
// enables, what it asks the controller for and what it shows. The commands object is a
// test presenter; no controller, module or port is involved.
#include "modem_workspace.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QMessageBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>

#include <cstdio>
#include <string>
#include <vector>

namespace
{

using namespace modem_app::terminal;

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

struct Calls
{
    std::vector<std::string> log{};
    std::string save_error{};
};

ModemPanelSnapshot connected_snapshot()
{
    ModemPanelSnapshot panel{};
    panel.revision = 7U;
    panel.saved = {ModemBackend::embedded, "COM9"};
    panel.running = ModemBackend::embedded;
    panel.embedded_offered = true;
    panel.phase = RemoteLinkPhase::connected;
    panel.port = "COM9";
    panel.utc_synchronized = true;
    panel.have_modem = true;
    panel.device_id = "490036001551383438323836";
    panel.firmware = "modem-firmware-full Nov 28 2026 07:52:44";
    panel.station_revision = "receive-scan";
    panel.operations = {"Read settings", "Receive on and off", "Scan, hold, resume and stop"};
    panel.have_state = true;
    panel.state_lines = {"Receive: stopped, scan: stopped, link: idle", "The modem is holding: stopped after the controller was lost"};
    panel.holding = true;
    panel.connect = {false, "Already connected, or connecting."};
    panel.disconnect = {true, {}};
    panel.set_receive = {false, "The modem is holding after it lost its controller. Use Resume on the Modem tab."};
    panel.resume = {true, {}};
    panel.summary = "Modem: connected on COM9 · receive off";
    return panel;
}

template <typename T> T* child(QWidget& parent, const char* name)
{
    return parent.findChild<T*>(QString::fromLatin1(name));
}

int check_port_entry()
{
    unsigned discoveries = 0;
    std::vector<std::string> inventory{"COM3", "COM9"};
    ModemPanelCommands commands;
    commands.list_ports = [&]
    {
        ++discoveries;
        return inventory;
    };
    ModemWorkspace workspace(commands);
    auto* port = child<QComboBox>(workspace, "modemPort");
    auto* refresh = child<QPushButton>(workspace, "modemRefreshPorts");
    workspace.show(); // first enumeration can precede preferences loading
    QCoreApplication::processEvents();
    auto saved = connected_snapshot();
    workspace.set_snapshot(saved);
    if (!port || !refresh || discoveries != 1 || port->count() != 2 || port->currentText() != QStringLiteral("COM9"))
    {
        return fail("Modem entry must enumerate and restore the saved port after discovery.");
    }
    workspace.hide();
    inventory = {"COM3", "COM11"}; // saved device temporarily missing
    workspace.show();
    QCoreApplication::processEvents();
    if (discoveries != 2 || port->count() != 2 || port->currentText() != QStringLiteral("COM9"))
    {
        return fail("Reentering Modem must refresh ports without forgetting a missing saved device.");
    }
    port->setEditText(QStringLiteral("COM11"));
    refresh->click();
    saved.revision++;
    workspace.set_snapshot(saved);
    if (port->currentText() != QStringLiteral("COM11"))
    {
        return fail("Refresh or a tick replaced a newly selected port.");
    }
    port->setEditText(QString{});
    refresh->click();
    if (!port->currentText().isEmpty())
    {
        return fail("Refresh replaced an explicitly cleared port.");
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    if (const auto result = check_port_entry(); result != 0)
    {
        return result;
    }
    Calls calls;
    ModemPanelCommands commands;
    commands.remember = [&calls](const ModemBackendSettings& settings)
    {
        calls.log.push_back(std::string{"remember "} + (settings.backend == ModemBackend::embedded ? "embedded " : "local ") + settings.port);
        return calls.save_error;
    };
    commands.connect = [&calls](std::string_view port)
    {
        calls.log.push_back("connect " + std::string{port});
        return StationCommandResult{ModuleStatus::ok, {}};
    };
    commands.disconnect = [&calls]
    {
        calls.log.push_back("disconnect");
        return StationCommandResult{ModuleStatus::ok, {}};
    };
    commands.set_receive = [&calls](bool enabled)
    {
        calls.log.push_back(enabled ? "receive on" : "receive off");
        return StationCommandResult{ModuleStatus::ok, {}};
    };
    commands.resume = [&calls]
    {
        calls.log.push_back("resume");
        return StationCommandResult{ModuleStatus::ok, {}};
    };
    commands.switch_now = [&calls]
    {
        calls.log.push_back("switch");
        return StationCommandResult{ModuleStatus::ok, {}};
    };
    commands.use_pc_settings = [&calls](std::uint8_t policy)
    {
        calls.log.push_back("use pc settings " + std::to_string(static_cast<unsigned>(policy)));
        return StationCommandResult{ModuleStatus::ok, {}};
    };
    commands.keep_modem_settings = [&calls]
    {
        calls.log.push_back("keep modem settings");
        return StationCommandResult{ModuleStatus::ok, {}};
    };
    commands.list_ports = [] { return std::vector<std::string>{"COM3", "COM9"}; };

    ModemWorkspace workspace(commands);
    workspace.resize(760, 560);
    auto* backend = child<QComboBox>(workspace, "modemBackend");
    auto* port = child<QComboBox>(workspace, "modemPort");
    auto* connect = child<QPushButton>(workspace, "modemConnect");
    auto* disconnect = child<QPushButton>(workspace, "modemDisconnect");
    auto* receive = child<QPushButton>(workspace, "modemReceive");
    auto* resume = child<QPushButton>(workspace, "modemResume");
    auto* details = child<QPlainTextEdit>(workspace, "modemDetails");
    if (backend == nullptr || port == nullptr || connect == nullptr || disconnect == nullptr || receive == nullptr || resume == nullptr || details == nullptr)
    {
        return fail("The Modem tab is missing a control.");
    }

    // A run on this PC: the modem controls are off, with the reason shown.
    ModemPanelSnapshot local{};
    local.revision = 1U;
    local.embedded_offered = true;
    local.connect = {false, "This run uses the station on this PC. Select Embedded modem, then restart."};
    local.summary = "Station: this PC";
    workspace.set_snapshot(local);
    if (connect->isEnabled() || disconnect->isEnabled() || receive->isEnabled() || resume->isEnabled() || port->isEnabled())
    {
        return fail("The modem controls must be off for a run on this PC.");
    }
    if (backend->currentData().toInt() != static_cast<int>(ModemBackend::local))
    {
        return fail("The backend choice should show this PC.");
    }
    // Choosing the modem is saved for the next start, and the tab says so.
    backend->setCurrentIndex(backend->findData(static_cast<int>(ModemBackend::embedded)));
    QMetaObject::invokeMethod(backend, "activated", Q_ARG(int, backend->currentIndex()));
    if (calls.log.size() < 2U || calls.log[calls.log.size() - 2U] != "remember embedded " || calls.log.back() != "switch")
    {
        return fail("Choosing the modem must be remembered and the station switched at once.");
    }

    // The choice differs from what runs (the switch was refused or is pending): Switch now tries again.
    auto* switch_button = child<QPushButton>(workspace, "modemSwitch");
    if (switch_button == nullptr || switch_button->isHidden())
    {
        return fail("A changed choice that is not yet in use must offer Switch now.");
    }
    switch_button->click();
    if (calls.log.back() != "switch")
    {
        return fail("Switch now must ask the controller to switch.");
    }

    // An embedded run, not yet connected: Connect is on and asks for the chosen port.
    ModemPanelSnapshot idle{};
    idle.revision = 2U;
    idle.saved = {ModemBackend::embedded, "COM9"};
    idle.running = ModemBackend::embedded;
    idle.embedded_offered = true;
    idle.connect = {true, {}};
    idle.disconnect = {false, "There is no modem connection."};
    idle.set_receive = {false, "Connect to the modem first."};
    idle.resume = {false, "Connect to the modem first."};
    idle.summary = "Modem: not connected";
    workspace.set_snapshot(idle);
    if (!connect->isEnabled() || disconnect->isEnabled() || receive->isEnabled() || resume->isEnabled() || !port->isEnabled())
    {
        return fail("An unconnected embedded run offers Connect only.");
    }
    if (!switch_button->isHidden())
    {
        return fail("Nothing to switch when the saved choice is the running one.");
    }
    port->setEditText(QStringLiteral("COM9"));
    connect->click();
    if (calls.log.back() != "remember embedded COM9" || calls.log[calls.log.size() - 2U] != "connect COM9")
    {
        return fail("Connect must ask for the chosen port and remember it.");
    }

    // Connected, with the modem holding after losing its controller: Resume is the way on.
    workspace.set_snapshot(connected_snapshot());
    if (connect->isEnabled() || !disconnect->isEnabled() || receive->isEnabled() || !resume->isEnabled())
    {
        return fail("A held modem offers Disconnect and Resume, not receive.");
    }
    const auto text = details->toPlainText();
    for (const char* wanted : {"Connected on COM9", "synchronised", "490036001551383438323836", "modem-firmware-full Nov 28 2026 07:52:44", "Receive on and off", "holding"})
    {
        if (!text.contains(QString::fromLatin1(wanted)))
        {
            std::fprintf(stderr, "Missing from the details: %s\n", wanted);
            return 1;
        }
    }
    resume->click();
    if (calls.log.back() != "resume")
    {
        return fail("Resume must ask the controller to resume.");
    }

    // The modem's settings differ from modem-terminal's: the question is asked once per
    // difference, closing it changes nothing, and the Settings box keeps both choices.
    auto differing = connected_snapshot();
    differing.revision = 20U;
    differing.sync.phase = SyncPhase::differs;
    differing.sync.serial = 1U;
    differing.sync.message = "The embedded modem's settings differ from modem-terminal's. Which do you want to use?";
    differing.sync.pc_summary = "Field list · own address KG7HF · 12 channels, 0 groups";
    differing.sync.modem_summary = "Bench test · own address N0CALL · 3 channels, 0 groups";
    differing.sync.can_use_pc = true;
    differing.sync.can_use_modem = true;
    const auto before = calls.log.size();
    workspace.set_snapshot(differing);
    auto* popup = workspace.findChild<QMessageBox*>(QStringLiteral("modemSettingsPopup"));
    if (popup == nullptr || !popup->informativeText().contains(QStringLiteral("Field list")) || !popup->informativeText().contains(QStringLiteral("Bench test")))
    {
        return fail("A difference must ask which settings to keep, naming both.");
    }
    QAbstractButton* later = nullptr;
    QAbstractButton* use_pc = nullptr;
    for (auto* button : popup->buttons())
    {
        if (button->text() == QStringLiteral("Decide later"))
        {
            later = button;
        }
        else if (button->text() == QStringLiteral("Use modem-terminal's settings"))
        {
            use_pc = button;
        }
    }
    if (later == nullptr || use_pc == nullptr || popup->defaultButton() != use_pc)
    {
        return fail("The question needs both choices, modem-terminal's as the default, and a way to decide later.");
    }
    later->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    if (calls.log.size() != before)
    {
        return fail("Closing the question without choosing must change nothing.");
    }
    // The same difference is not asked again; the Settings box offers the choices.
    auto again = differing;
    again.revision = 21U;
    workspace.set_snapshot(again);
    if (workspace.findChild<QMessageBox*>(QStringLiteral("modemSettingsPopup")) != nullptr)
    {
        return fail("The same difference must not be asked about twice.");
    }
    auto* use_button = child<QPushButton>(workspace, "modemUsePcSettings");
    auto* keep_button = child<QPushButton>(workspace, "modemKeepSettings");
    if (use_button == nullptr || keep_button == nullptr || !use_button->isEnabled() || !keep_button->isEnabled())
    {
        return fail("The Settings box must keep both choices while the settings differ.");
    }
    keep_button->click();
    if (calls.log.back() != "keep modem settings")
    {
        return fail("Keep the modem's settings must ask the controller to keep them.");
    }
    use_button->click();
    if (calls.log.back() != "use pc settings 0")
    {
        return fail("Use modem-terminal's settings must ask the controller to send them, with no policy picked.");
    }
    // Neither side has a controller-loss policy: the picker shows and its choice goes with the request.
    auto* policy = child<QComboBox>(workspace, "modemLossPolicy");
    if (policy == nullptr || !policy->isHidden())
    {
        return fail("The policy picker is for the case where neither side has a policy only.");
    }
    auto unchosen = differing;
    unchosen.revision = 30U;
    unchosen.sync.needs_loss_policy = true;
    workspace.set_snapshot(unchosen);
    if (policy->isHidden())
    {
        return fail("The policy picker must show when neither side has a policy.");
    }
    policy->setCurrentIndex(policy->findData(2));
    use_button->click();
    if (calls.log.back() != "use pc settings 2")
    {
        return fail("The picked policy must go with the request.");
    }
    // A new difference (another connection) is asked about again; matching settings ask nothing.
    auto next = differing;
    next.revision = 22U;
    next.sync.serial = 2U;
    workspace.set_snapshot(next);
    popup = workspace.findChild<QMessageBox*>(QStringLiteral("modemSettingsPopup"));
    if (popup == nullptr)
    {
        return fail("A new difference must be asked about.");
    }
    popup->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    auto matching = connected_snapshot();
    matching.revision = 23U;
    matching.sync.phase = SyncPhase::in_sync;
    matching.sync.serial = 2U;
    matching.sync.message = "The modem's settings match modem-terminal's.";
    workspace.set_snapshot(matching);
    if (workspace.findChild<QMessageBox*>(QStringLiteral("modemSettingsPopup")) != nullptr || use_button->isEnabled() || keep_button->isEnabled())
    {
        return fail("Matching settings ask nothing and offer no choice.");
    }
    workspace.set_snapshot(connected_snapshot());

    // After Resume the receive switch is on, and it turns receive on, then off.
    auto resumed = connected_snapshot();
    resumed.revision = 8U;
    resumed.holding = false;
    resumed.resume = {false, "The modem is not holding after losing its controller."};
    resumed.set_receive = {true, {}};
    workspace.set_snapshot(resumed);
    if (!receive->isEnabled() || receive->text() != QStringLiteral("Enable ALE receive"))
    {
        return fail("The receive switch should offer Enable.");
    }
    receive->click();
    if (calls.log.back() != "receive on")
    {
        return fail("The receive switch must ask for receive on.");
    }
    auto receiving = resumed;
    receiving.revision = 9U;
    receiving.receiving = true;
    workspace.set_snapshot(receiving);
    if (receive->text() != QStringLiteral("Disable ALE receive"))
    {
        return fail("The receive switch should offer Disable while receiving.");
    }
    receive->click();
    if (calls.log.back() != "receive off")
    {
        return fail("The receive switch must ask for receive off.");
    }

    // A lost connection says so, and the controls fall back to Connect.
    ModemPanelSnapshot lost = idle;
    lost.revision = 10U;
    lost.phase = RemoteLinkPhase::failed;
    lost.port = "COM9";
    lost.diagnostic = "The modem stopped answering.";
    lost.summary = "Modem: connection lost";
    workspace.set_snapshot(lost);
    if (!connect->isEnabled() || !details->toPlainText().contains(QStringLiteral("The modem stopped answering.")))
    {
        return fail("A lost connection must say why and offer Connect.");
    }

    // Persistence feedback is independent of connection state and snapshot revision.
    auto warning = local;
    warning.settings_error = "Saved modem choice could not be loaded.";
    workspace.set_snapshot(warning);
    auto* settings_warning = child<QLabel>(workspace, "modemSettingsWarning");
    auto* feedback = child<QLabel>(workspace, "modemFeedback");
    if (settings_warning == nullptr || feedback == nullptr || settings_warning->text().isEmpty())
    {
        return fail("A load failure must be visible even when running locally.");
    }
    calls.save_error = "The file could not be saved.";
    calls.log.clear();
    backend->setCurrentIndex(backend->findData(static_cast<int>(ModemBackend::embedded)));
    QMetaObject::invokeMethod(backend, "activated", Q_ARG(int, backend->currentIndex()));
    if (calls.log.size() != 1U || backend->currentData().toInt() != static_cast<int>(ModemBackend::local) || feedback->text().isEmpty())
    {
        return fail("A failed backend save must keep the old choice, report failure and never switch.");
    }
    workspace.set_snapshot(idle);
    connect->click();
    if (!feedback->text().contains(QStringLiteral("port was not saved")))
    {
        return fail("An accepted connection must not hide failure to remember its port.");
    }
    auto repaired = idle;
    repaired.settings_error = "Still not saved.";
    workspace.set_snapshot(repaired);
    repaired.settings_error.clear(); // Same revision: the warning must still clear.
    workspace.set_snapshot(repaired);
    if (!settings_warning->text().isEmpty())
    {
        return fail("A successful save must clear the persistence warning.");
    }

    if (qEnvironmentVariableIsSet("TERMINAL_MODEM_VIEW_PNG"))
    {
        workspace.set_snapshot(connected_snapshot());
        workspace.grab().save(qEnvironmentVariable("TERMINAL_MODEM_VIEW_PNG"));
    }
    return 0;
}
