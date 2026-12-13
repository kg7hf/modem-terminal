/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST06C: focused acceptance for the Radio tab and its Settings page alone. A
// simulated preview controller in this test produces each snapshot; nothing
// here loads a module or opens a serial port. With TERMINAL_RADIO_PREVIEW_DIR
// set, the test also saves labelled PNG previews of the simulated states.
#include "radio_models.hpp"
#include "radio_settings_page.hpp"
#include "radio_workspace.hpp"
#include "operator_controller.hpp"
#include "station_settings_dialog.hpp"
#include "terminal_window.hpp"
#include "platform/serial_port_discovery.hpp"

#include <QAction>
#include <QElapsedTimer>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

namespace
{

using namespace modem_app::terminal;

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

ActionState allowed()
{
    return {true, {}};
}

ActionState blocked(const char* reason)
{
    return {false, reason};
}

// The preview's only source of truth: snapshots built by hand, labelled simulated.
RadioPanelSnapshot simulated(RadioPanelState state)
{
    RadioPanelSnapshot snapshot;
    snapshot.revision = 1U;
    snapshot.simulated = true;
    snapshot.radio_type = "Icom IC-9100 (CI-V)";
    snapshot.setup.model_id = "icom-ic9100";
    snapshot.setup.device = "SIM-COM4";
    snapshot.state = state;
    const auto not_connected = blocked("Connect the radio first.");
    snapshot.actions = {allowed(), blocked("The radio is not connected."), not_connected, blocked("No failed Stop to retry.")};
    switch (state)
    {
    case RadioPanelState::receive_confirmed:
        snapshot.requested_hz = 7102000U;
        snapshot.confirmed_hz = 7102000U;
        snapshot.status = "Tuned and confirmed by read-back.";
        snapshot.actions = {blocked("Already connected."), allowed(), allowed(), blocked("No failed Stop to retry.")};
        break;
    case RadioPanelState::preparing_transmit:
        snapshot.requested_hz = 7102000U;
        snapshot.confirmed_hz = 7102000U;
        snapshot.status = "Waiting for checked radio readiness.";
        snapshot.actions = {blocked("Already connected."), blocked("The station owns TX preparation."), blocked("Wait for transmit preparation."), blocked("No failed Stop to retry.")};
        break;
    case RadioPanelState::transmit_confirmed:
        snapshot.requested_hz = 7102000U;
        snapshot.confirmed_hz = 7102000U;
        snapshot.status = "Keyed by the ALE station; transmit confirmed by read-back.";
        snapshot.actions = {blocked("Already connected."), blocked("The station is transmitting."), blocked("The station is transmitting."), blocked("No failed Stop to retry.")};
        break;
    case RadioPanelState::unknown:
        snapshot.requested_hz = 10145500U;
        snapshot.fault = "No acknowledgment from the radio; its frequency and mode are unproven.";
        snapshot.actions = {blocked("Already connected."), allowed(), blocked("Disconnect first: the radio state is unknown."), blocked("No failed Stop to retry.")};
        break;
    case RadioPanelState::stop_retry:
        snapshot.fault = "Unkey was not confirmed; the port stays held until Stop succeeds.";
        snapshot.actions = {blocked("Stop has not completed."), blocked("Stop has not completed."), blocked("Stop has not completed."), allowed()};
        break;
    case RadioPanelState::busy_elsewhere:
        snapshot.fault = "SIM-COM4 is held by another program.";
        break;
    default:
        break;
    }
    return snapshot;
}

// Two radios as a controller would describe them: the IC-9100 with what its
// current backend accepts, and a test-only generic radio with every option.
std::vector<RadioModelChoice> preview_models()
{
    RadioModelChoice icom{"icom-ic9100", "Icom IC-9100 (CI-V)", std::uint8_t{0x7CU}, {"USB", "ACC"}, {9600U, 19200U}, {SerialFraming::n81}, {SerialFlowControl::none}, {PttMethod::cat}, true, true};
    RadioModelChoice generic{"sim-generic",
                             "Simulated generic serial radio (test only)",
                             std::nullopt,
                             {},
                             {civ_baud_rates.begin(), civ_baud_rates.end()},
                             {SerialFraming::n81, SerialFraming::n82, SerialFraming::e71, SerialFraming::o71},
                             {SerialFlowControl::none, SerialFlowControl::rts_cts, SerialFlowControl::xon_xoff},
                             {PttMethod::vox, PttMethod::cat, PttMethod::rts, PttMethod::dtr}};
    RadioModelChoice fixed{"fixed-external",          "Fixed / External Control (no commands)",         std::nullopt, {}, {civ_baud_rates.begin(), civ_baud_rates.end()}, {SerialFraming::n81},
                           {SerialFlowControl::none}, {PttMethod::vox, PttMethod::rts, PttMethod::dtr}, false};
    return {icom, generic, fixed};
}

struct Harness
{
    std::vector<std::pair<RadioPanelAction, std::optional<std::uint64_t>>> submitted{};
    std::vector<RadioSetupDraft> applied{};
    ModuleStatus next_status{ModuleStatus::ok};

    [[nodiscard]] RadioPanelCommands commands()
    {
        RadioPanelCommands commands;
        commands.submit = [this](RadioPanelAction action, std::optional<std::uint64_t> frequency)
        {
            submitted.emplace_back(action, frequency);
            return next_status;
        };
        commands.apply_setup = [this](const RadioSetupDraft& draft)
        {
            applied.push_back(draft);
            return SettingsResult{true, {}};
        };
        return commands;
    }
};

template <typename Widget> Widget* child(QWidget& root, const char* name)
{
    return root.findChild<Widget*>(QLatin1String(name));
}

void save_preview(QWidget& widget, const char* name)
{
    const auto folder = qEnvironmentVariable("TERMINAL_RADIO_PREVIEW_DIR");
    if (!folder.isEmpty())
    {
        static_cast<void>(widget.grab().save(QDir{folder}.filePath(QLatin1String(name))));
    }
}

int workspace_cases()
{
    Harness harness;
    RadioWorkspace view{harness.commands()};
    view.resize(560, 640);
    view.show();

    // Startup: no module, nothing to act on, no simulated banner.
    if (child<QLabel>(view, "radioSimulated")->isVisible() || child<QToolButton>(view, "radioTune")->isEnabled() ||
        !child<QLabel>(view, "radioStateValue")->text().contains(QStringLiteral("No radio module")))
    {
        return fail("The empty Radio tab claimed a module, a banner or an action.");
    }

    view.set_snapshot(simulated(RadioPanelState::disconnected));
    if (!child<QLabel>(view, "radioSimulated")->isVisible() || !child<QToolButton>(view, "radioConnect")->isEnabled() || child<QToolButton>(view, "radioTune")->isEnabled() ||
        child<QLineEdit>(view, "radioFrequencyEntry")->isEnabled())
    {
        return fail("A disconnected simulated radio did not show its banner and connect-only actions.");
    }
    save_preview(view, "radio-disconnected-simulated.png");
    child<QToolButton>(view, "radioConnect")->click();
    if (harness.submitted.size() != 1U || harness.submitted.back().first != RadioPanelAction::connect || harness.submitted.back().second)
    {
        return fail("Connect did not submit exactly one connect command.");
    }

    view.set_snapshot(simulated(RadioPanelState::receive_confirmed));
    if (child<QLabel>(view, "radioConfirmedValue")->text() != QStringLiteral("7.102000 MHz") || !child<QLabel>(view, "radioModeValue")->text().contains(QStringLiteral("USB")))
    {
        return fail("A confirmed tune did not show the read-back frequency and USB.");
    }
    save_preview(view, "radio-confirmed-simulated.png");

    auto* entry = child<QLineEdit>(view, "radioFrequencyEntry");
    entry->setText(QStringLiteral("10.1455"));
    child<QToolButton>(view, "radioTune")->click();
    if (harness.submitted.size() != 2U || harness.submitted.back().first != RadioPanelAction::tune || harness.submitted.back().second != std::optional<std::uint64_t>{10145500U})
    {
        return fail("Tune did not submit the entered frequency as exact hertz.");
    }
    for (const auto* text : {"7,102", "abc", "7.1234567", ""})
    {
        entry->setText(QLatin1String(text));
        child<QToolButton>(view, "radioTune")->click();
    }
    if (harness.submitted.size() != 2U)
    {
        return fail("A malformed frequency reached the controller.");
    }

    harness.next_status = ModuleStatus::busy;
    entry->setText(QStringLiteral("14.109"));
    child<QToolButton>(view, "radioTune")->click();
    if (!child<QLabel>(view, "radioActionReason")->text().contains(QStringLiteral("previous request")))
    {
        return fail("A rejected request did not explain itself.");
    }

    view.set_snapshot(simulated(RadioPanelState::preparing_transmit));
    if (!child<QLabel>(view, "radioStateValue")->text().contains(QStringLiteral("Preparing transmit")) ||
        child<QLabel>(view, "radioStateValue")->text().contains(QStringLiteral("TX confirmed")) ||
        child<QLabel>(view, "radioModeValue")->text().contains(QStringLiteral("transmitting")) || child<QToolButton>(view, "radioTune")->isEnabled())
    {
        return fail("Transmit preparation was reported as confirmed payload TX or allowed tuning.");
    }
    save_preview(view, "radio-preparing-transmit-simulated.png");

    // A keyed radio says so, and offers no tuning while it transmits.
    view.set_snapshot(simulated(RadioPanelState::transmit_confirmed));
    if (!child<QLabel>(view, "radioStateValue")->text().contains(QStringLiteral("Transmitting")) || !child<QLabel>(view, "radioModeValue")->text().contains(QStringLiteral("transmitting")) ||
        child<QToolButton>(view, "radioTune")->isEnabled() || child<QLabel>(view, "radioConfirmedValue")->text() != QStringLiteral("7.102000 MHz"))
    {
        return fail("A transmit-confirmed radio was not shown as transmitting, or still offered tuning.");
    }
    save_preview(view, "radio-transmit-simulated.png");

    view.set_snapshot(simulated(RadioPanelState::unknown));
    if (child<QToolButton>(view, "radioTune")->isEnabled() || child<QLabel>(view, "radioConfirmedValue")->text() != QStringLiteral("Not confirmed") || !child<QLabel>(view, "radioFault")->isVisible())
    {
        return fail("An unknown radio state kept tuning available or showed a stale confirmation.");
    }
    save_preview(view, "radio-unknown-simulated.png");

    view.set_snapshot(simulated(RadioPanelState::stop_retry));
    if (!child<QToolButton>(view, "radioRetryStop")->isEnabled() || child<QToolButton>(view, "radioConnect")->isEnabled())
    {
        return fail("A failed Stop did not offer Retry Stop alone.");
    }
    save_preview(view, "radio-stop-retry-simulated.png");
    return 0;
}

int settings_cases()
{
    Harness harness;
    RadioSettingsPage page{harness.commands().apply_setup};
    page.show();
    auto* apply = child<QPushButton>(page, "radioSettingsApply");
    if (apply->isEnabled())
    {
        return fail("Apply was offered with no radio models available.");
    }

    page.set_models(preview_models());
    page.set_available_ports({"COM3", "COM4"});
    RadioSetupDraft applied;
    applied.model_id = "icom-ic9100";
    applied.device = "COM4";
    page.open_draft(applied, allowed());
    auto* model = child<QComboBox>(page, "radioSettingsModel");
    auto* device = child<QComboBox>(page, "radioSettingsDevice");
    auto* baud = child<QComboBox>(page, "radioSettingsBaud");
    auto* framing = child<QComboBox>(page, "radioSettingsFraming");
    auto* ptt = child<QComboBox>(page, "radioSettingsPtt");

    // The IC-9100 offers only what its backend accepts.
    if (model->currentText() != QStringLiteral("Icom IC-9100 (CI-V)") || baud->count() != 2 || baud->currentText() != QStringLiteral("19200") || framing->count() != 1 || ptt->count() != 1 ||
        device->count() != 2 || device->currentText() != QStringLiteral("COM4"))
    {
        return fail("The IC-9100 setup did not load with its own limited choices.");
    }
    // Port inventory is independent of profile and never absorbs typed names.
    if (device->insertPolicy() != QComboBox::NoInsert || child<QComboBox>(page, "radioSettingsPttDevice")->insertPolicy() != QComboBox::NoInsert)
    {
        return fail("Typed names could be mistaken for detected serial ports.");
    }
    device->setCurrentText(QStringLiteral("COM99"));
    page.set_available_ports({"COM2", "COM3", "COM4", "COM5", "COM8"});
    if (device->count() != 5 || device->currentText() != QStringLiteral("COM99") ||
        !child<QLabel>(page, "radioSettingsPortStatus")->text().contains(QStringLiteral("COM99")))
    {
        return fail("Port refresh filtered devices or replaced a missing saved port.");
    }
    model->setCurrentIndex(model->findData(QStringLiteral("sim-generic")));
    if (device->count() != 5 || device->currentText() != QStringLiteral("COM99"))
    {
        return fail("Changing radio profile changed the independent serial inventory.");
    }
    page.set_available_ports({}, "Inventory query failed");
    if (device->currentText() != QStringLiteral("COM99") ||
        child<QLabel>(page, "radioSettingsPortStatus")->text() != QStringLiteral("Inventory query failed"))
    {
        return fail("Discovery failure replaced the draft or hid its error.");
    }
    page.set_available_ports({"COM3", "COM4"});
    page.open_draft(applied, allowed());
    auto* address = child<QLineEdit>(page, "radioSettingsCivAddress");
    auto* data_input = child<QComboBox>(page, "radioSettingsDataInput");
    if (!address->isVisible() || address->text() != QStringLiteral("7C") || !data_input->isVisible() || data_input->count() != 2 || !child<QCheckBox>(page, "radioSettingsTuner")->isVisible() ||
        child<QComboBox>(page, "radioSettingsPttDevice")->isVisible())
    {
        return fail("The IC-9100 did not show its CI-V address, data inputs and tuner control, with no PTT device for CAT.");
    }

    page.resize(460, 420);
    save_preview(page, "radio-settings-ic9100-simulated.png");
    device->setCurrentText(QStringLiteral("COM 7"));
    apply->click();
    if (!harness.applied.empty())
    {
        return fail("An invalid port name reached the controller.");
    }

    // Choosing another radio widens every list and keeps choices it still allows.
    model->setCurrentIndex(model->findData(QStringLiteral("sim-generic")));
    if (baud->count() != static_cast<int>(civ_baud_rates.size()) || baud->currentText() != QStringLiteral("19200") || framing->count() != 4 || ptt->count() != 4)
    {
        return fail("Choosing a different radio did not offer its own settings.");
    }
    if (address->isVisible() || data_input->isVisible())
    {
        return fail("A radio without a CI-V address or data input still showed those rows.");
    }
    device->setCurrentText(QStringLiteral("COM7"));
    baud->setCurrentIndex(baud->findText(QStringLiteral("115200")));
    framing->setCurrentIndex(framing->findText(QStringLiteral("8N2")));
    ptt->setCurrentIndex(ptt->findText(QStringLiteral("RTS")));
    save_preview(page, "radio-settings-generic-simulated.png");
    apply->click();
    RadioSetupDraft expected;
    expected.model_id = "sim-generic";
    expected.device = "COM7";
    expected.baud = 115200U;
    expected.framing = SerialFraming::n82;
    expected.ptt = PttMethod::rts;
    if (harness.applied.size() != 1U || !(harness.applied.back() == expected))
    {
        return fail("Apply did not hand the chosen radio and serial setup to the controller.");
    }

    // Fixed / External Control: no commands, keyed by VOX or an RTS/DTR line.
    model->setCurrentIndex(model->findData(QStringLiteral("fixed-external")));
    auto* ptt_device = child<QComboBox>(page, "radioSettingsPttDevice");
    if (ptt->count() != 3 || ptt->itemText(0) != QStringLiteral("VOX") || !child<QLabel>(page, "radioSettingsLineKeyedNote")->isVisible() || child<QCheckBox>(page, "radioSettingsTuner")->isVisible())
    {
        return fail("The fixed radio did not offer VOX/RTS/DTR keying with its no-commands note and no tuner.");
    }
    ptt->setCurrentIndex(ptt->findText(QStringLiteral("RTS")));
    if (!ptt_device->isVisible())
    {
        return fail("RTS keying did not offer a separate PTT device.");
    }
    ptt_device->setCurrentText(QStringLiteral("COM9"));
    save_preview(page, "radio-settings-fixed-rts-simulated.png");
    // A fixed radio keyed on a separate PTT device sends nothing on a radio
    // port, so it needs none.
    device->setCurrentText(QString{});
    apply->click();
    if (harness.applied.size() != 2U || !harness.applied.back().device.empty() || harness.applied.back().ptt != PttMethod::rts || harness.applied.back().ptt_device != "COM9")
    {
        return fail("A fixed radio keyed by RTS on a separate PTT device was not applied without a radio port.");
    }
    // Keyed on the radio port itself, the line needs that port.
    ptt_device->setCurrentText(QString{});
    apply->click();
    if (harness.applied.size() != 2U)
    {
        return fail("RTS keying on the radio port was applied without a port.");
    }
    // With VOX the fixed radio needs no port at all.
    ptt->setCurrentIndex(ptt->findText(QStringLiteral("VOX")));
    apply->click();
    if (ptt_device->isVisible() || harness.applied.size() != 3U || !harness.applied.back().device.empty() || harness.applied.back().ptt != PttMethod::vox || !harness.applied.back().ptt_device.empty())
    {
        return fail("A fixed radio keyed by VOX was not applied without a port.");
    }
    // Restore the earlier applied radio for the checks below.
    device->setCurrentText(QStringLiteral("COM7"));
    page.open_draft(expected, allowed());
    harness.applied.pop_back();
    harness.applied.pop_back();
    model->setCurrentIndex(model->findData(QStringLiteral("sim-generic")));

    // Back to the IC-9100: 115200 is not allowed there, so the list falls back.
    model->setCurrentIndex(model->findData(QStringLiteral("icom-ic9100")));
    if (baud->count() != 2 || baud->findText(QStringLiteral("115200")) >= 0 || baud->currentText() != QStringLiteral("19200"))
    {
        return fail("The IC-9100 still offered a speed it does not accept.");
    }

    child<QPushButton>(page, "radioSettingsCancel")->click();
    if (model->currentData().toString() != QStringLiteral("sim-generic") || device->currentText() != QStringLiteral("COM7") || baud->currentText() != QStringLiteral("115200"))
    {
        return fail("Cancel did not restore the applied radio setup.");
    }

    page.set_apply_state(blocked("Disconnect the radio before changing its port."));
    apply->click();
    if (harness.applied.size() != 1U || apply->isEnabled())
    {
        return fail("Apply ran while the controller reported it unavailable.");
    }

    // A radio that lists no allowed speed cannot be configured or applied.
    page.set_models({RadioModelChoice{"empty", "Radio without serial settings", std::nullopt, {}, {}, {SerialFraming::n81}, {SerialFlowControl::none}, {PttMethod::cat}}});
    page.set_apply_state(allowed());
    device->setCurrentText(QStringLiteral("COM7"));
    apply->click();
    if (harness.applied.size() != 1U || apply->isEnabled() || baud->count() != 0)
    {
        return fail("A radio with no allowed speed could still be applied.");
    }
    return 0;
}

// Actual production Settings action: OS metadata only, no loaded providers.
int production_discovery_case()
{
    OperatorController controller({});
    modem_app::TerminalWindow window(controller);
    auto* action = child<QAction>(window, "terminalSettingsAction");
    QElapsedTimer deadline;
    deadline.start();
    while (!action->isEnabled() && deadline.elapsed() < 2000)
    {
        QCoreApplication::processEvents();
    }
    if (!action->isEnabled())
    {
        return fail("The production Settings action did not become available.");
    }
    const auto expected = modem_app::discover_serial_ports();
    auto* page = child<QWidget>(window, "radioModulePage");
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("terminalModuleTabs"));
    auto* setup = child<QWidget>(*page, "radioSettingsPage");
    auto* toggle = child<QToolButton>(*page, "moduleSetupToggle");
    window.show();
    tabs->setCurrentWidget(page);
    for (unsigned opening = 0; opening != 2U; ++opening)
    {
        toggle->setChecked(true);
        action->trigger();
        auto* dialog = static_cast<StationSettingsDialog*>(window.findChild<QDialog*>(QStringLiteral("terminalSettingsDialog")));
        auto* device = child<QComboBox>(window, "radioSettingsDevice");
        if (dialog == nullptr || device == nullptr || dialog->findChild<QComboBox*>(QStringLiteral("radioSettingsDevice")) ||
            dialog->findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureDevice")))
        {
            return fail("Device setup must be owned by its module tab, not duplicated in global Settings.");
        }
        if (expected)
        {
            if (device->count() != static_cast<int>(expected.value().size()))
            {
                return fail("Expanding Radio Setup did not refresh the complete native port inventory.");
            }
            for (int index = 0; index < device->count(); ++index)
            {
                if (device->itemText(index).toStdString() != expected.value()[static_cast<std::size_t>(index)])
                {
                    return fail("The production radio port list differs from the native inventory.");
                }
            }
        }
        else if (device->count() != 0 || child<QLabel>(window, "radioSettingsPortStatus")->text().isEmpty())
        {
            return fail("Unavailable native discovery fabricated ports or hid its explanation.");
        }
        dialog->reject();
        auto* editor = static_cast<RadioSettingsPage*>(setup);
        device->setEditText(QStringLiteral("COM-DRAFT"));
        editor->set_available_ports({"SIM-STALE"});
        toggle->setChecked(false); // expanding must refresh inventory without replacing edits
        if (device->currentText() != QStringLiteral("COM-DRAFT"))
        {
            return fail("Collapsing or refreshing Radio setup discarded its unsaved draft.");
        }
    }
    return 0;
}

// The radios the package can actually drive offer only what their provider
// applies: nothing a backend would ignore can be edited or saved.
int supported_model_cases()
{
    Harness harness;
    RadioSettingsPage page{harness.commands().apply_setup};
    page.show();
    auto models = supported_radio_models();
    RadioModelChoice switched{"sim-antenna", "Simulated radio with an antenna switch (test only)", std::nullopt, {}, {19200U}, {SerialFraming::n81}, {SerialFlowControl::none}, {PttMethod::cat}};
    switched.antenna_switch = true;
    models.push_back(switched);
    page.set_models(models);
    page.set_available_ports({"COM4"});
    RadioSetupDraft saved;
    saved.model_id = icom_ic9100_model_id;
    saved.device = "COM4";
    // A setup saved by an older build may hold an address and an antenna
    // switch; the fixed backend uses neither, so neither may come back.
    saved.civ_address = std::uint8_t{0x94U};
    saved.antenna_switch = true;
    page.open_draft(saved, allowed());

    auto* model = child<QComboBox>(page, "radioSettingsModel");
    auto* address = child<QLineEdit>(page, "radioSettingsCivAddress");
    auto* antenna = child<QCheckBox>(page, "radioSettingsAntennaSwitch");
    auto* tuner = child<QCheckBox>(page, "radioSettingsTuner");
    if (!tuner->isVisible() || tuner->text() != QStringLiteral("Use tuner") || tuner->isChecked() ||
        page.findChild<QWidget*>(QStringLiteral("radioSettingsTunerSettle")))
    {
        return fail("Use tuner did not expose the supported provider's disabled default without a duration control.");
    }
    tuner->setChecked(true);
    if (!harness.applied.empty())
    {
        return fail("Checking Use tuner applied it implicitly.");
    }
    child<QPushButton>(page, "radioSettingsCancel")->click();
    if (tuner->isChecked())
    {
        return fail("Cancel did not restore the tuner preference.");
    }
    tuner->setChecked(true);
    page.set_apply_state(blocked("Disconnect before changing setup."));
    if (tuner->isEnabled() || !tuner->isChecked())
    {
        return fail("Busy Radio tuner control remained editable or discarded its draft.");
    }
    page.set_apply_state(allowed());
    if (model->count() != 3 || child<QComboBox>(page, "radioSettingsBaud")->count() != 2 || child<QComboBox>(page, "radioSettingsFraming")->count() != 1 ||
        child<QComboBox>(page, "radioSettingsFlow")->count() != 1 || child<QComboBox>(page, "radioSettingsPtt")->count() != 1 ||
        child<QComboBox>(page, "radioSettingsPtt")->currentText() != QStringLiteral("CAT"))
    {
        return fail("The IC-9100 offered serial or PTT choices its provider does not apply.");
    }
    if (!address->isVisible() || !address->isReadOnly() || address->text() != QStringLiteral("7C") || antenna->isVisible() ||
        !tuner->isVisible() || child<QComboBox>(page, "radioSettingsDataInput")->isVisible() ||
        child<QComboBox>(page, "radioSettingsPttDevice")->isVisible())
    {
        return fail("The IC-9100 showed an editable address or an option its provider does not apply.");
    }
    save_preview(page, "radio-settings-ic9100-supported.png");
    child<QPushButton>(page, "radioSettingsApply")->click();
    if (harness.applied.size() != 1U || harness.applied.back().civ_address != std::uint8_t{0x7CU} || harness.applied.back().antenna_switch ||
        harness.applied.back().ptt != PttMethod::cat || harness.applied.back().baud != 19200U ||
        !harness.applied.back().tuner_control)
    {
        return fail("Apply saved an address or antenna switch the IC-9100 provider does not use.");
    }
    if (child<QLabel>(page, "radioSettingsFeedback")->text().contains(QStringLiteral("applied")))
    {
        return fail("Saving the setup claimed it was applied to the radio.");
    }

    page.open_draft(harness.applied.back(), allowed());
    tuner->setChecked(false);
    child<QPushButton>(page, "radioSettingsCancel")->click();
    if (!tuner->isChecked() || harness.applied.size() != 1U)
    {
        return fail("Reopening and Cancel did not retain the applied tuner preference.");
    }

    // A radio that can drive the switch offers it, and only then is it saved.
    model->setCurrentIndex(model->findData(QStringLiteral("sim-antenna")));
    if (!antenna->isVisible())
    {
        return fail("A radio with an antenna switch did not offer it.");
    }
    antenna->setChecked(true);
    child<QPushButton>(page, "radioSettingsApply")->click();
    if (harness.applied.size() != 2U || !harness.applied.back().antenna_switch)
    {
        return fail("The antenna switch was not saved for a radio that drives one.");
    }
    model->setCurrentIndex(model->findData(QString::fromLatin1(icom_ic9100_model_id)));
    if (antenna->isVisible() || antenna->isChecked())
    {
        return fail("Switching back to the IC-9100 kept the antenna switch.");
    }

    // The FT-817 has no bus address and no tuner, three speeds and two audio paths,
    // and only what it offers is saved.
    model->setCurrentIndex(model->findData(QString::fromLatin1(yaesu_ft817_model_id)));
    auto* baud = child<QComboBox>(page, "radioSettingsBaud");
    auto* data_input = child<QComboBox>(page, "radioSettingsDataInput");
    if (baud->count() != 3 || baud->itemText(0) != QStringLiteral("4800") || address->isVisible() || tuner->isVisible() || antenna->isVisible() || !data_input->isVisible() ||
        data_input->count() != 2 || child<QComboBox>(page, "radioSettingsFraming")->count() != 1 || child<QComboBox>(page, "radioSettingsPtt")->count() != 1)
    {
        return fail("The FT-817 offered an option its provider does not apply, or hid one it does.");
    }
    data_input->setCurrentIndex(1);
    child<QPushButton>(page, "radioSettingsApply")->click();
    if (harness.applied.size() != 3U || harness.applied.back().model_id != yaesu_ft817_model_id || harness.applied.back().baud != 4800U ||
        harness.applied.back().data_input != ft817_microphone_input || harness.applied.back().tuner_control || harness.applied.back().civ_address || harness.applied.back().antenna_switch)
    {
        return fail("Apply did not save the FT-817's speed and audio path.");
    }
    return 0;
}

} // namespace

// Test-only interactive preview: `terminal_radio_workspace_tests --interactive`
// opens the Radio tab and its Settings page against a simulated controller so
// a person can click through the states. It never loads a module or opens a
// port, and it is not the product app or an operator-ready Radio page.
struct InteractivePreview
{
    RadioPanelSnapshot snapshot{simulated(RadioPanelState::disconnected)};
    RadioWorkspace* view{};
    RadioSettingsPage* settings{};

    void publish()
    {
        ++snapshot.revision;
        view->set_snapshot(snapshot);
        settings->set_apply_state(snapshot.state == RadioPanelState::disconnected ? allowed() : blocked("Disconnect the radio before changing its port."));
    }

    void become(RadioPanelState state)
    {
        const auto setup = snapshot.setup;
        const auto type = snapshot.radio_type;
        const auto requested = snapshot.requested_hz;
        snapshot = simulated(state);
        snapshot.setup = setup;
        snapshot.radio_type = type;
        if (state == RadioPanelState::unknown)
        {
            snapshot.requested_hz = requested;
        }
        publish();
    }

    ModuleStatus submit(RadioPanelAction action, std::optional<std::uint64_t> frequency)
    {
        switch (action)
        {
        case RadioPanelAction::connect:
            become(RadioPanelState::receive_confirmed);
            snapshot.requested_hz.reset();
            snapshot.confirmed_hz.reset();
            snapshot.status = "Connected to the simulated radio; receive confirmed.";
            publish();
            break;
        case RadioPanelAction::tune:
            snapshot.requested_hz = frequency;
            snapshot.confirmed_hz = frequency;
            snapshot.status = "Simulated read-back confirmed the frequency in USB.";
            publish();
            break;
        case RadioPanelAction::disconnect:
        case RadioPanelAction::retry_stop:
            become(RadioPanelState::disconnected);
            break;
        case RadioPanelAction::count:
            break;
        }
        return ModuleStatus::ok;
    }
};

int interactive(QApplication& app)
{
    InteractivePreview preview;
    QWidget window;
    window.setWindowTitle(QStringLiteral("SIMULATED Radio preview - test only, no serial port"));
    auto* layout = new QHBoxLayout(&window);
    RadioPanelCommands commands;
    commands.submit = [&preview](RadioPanelAction action, std::optional<std::uint64_t> frequency) { return preview.submit(action, frequency); };
    const auto models = preview_models();
    commands.apply_setup = [&preview, models](const RadioSetupDraft& draft)
    {
        preview.snapshot.setup = draft;
        const auto chosen = std::ranges::find(models, draft.model_id, &RadioModelChoice::id);
        preview.snapshot.radio_type = chosen == models.end() ? std::string{} : chosen->name;
        preview.publish();
        return SettingsResult{true, {}};
    };
    preview.view = new RadioWorkspace(commands, &window);
    layout->addWidget(preview.view, 3);

    auto* side = new QVBoxLayout;
    preview.settings = new RadioSettingsPage(commands.apply_setup, &window);
    preview.settings->set_models(models);
    preview.settings->set_available_ports({"SIM-COM3", "SIM-COM4"});
    preview.settings->open_draft(preview.snapshot.setup, allowed());
    side->addWidget(preview.settings);
    auto* faults = new QLabel(QStringLiteral("Test-only fault injection:"), &window);
    side->addWidget(faults);
    auto* missed = new QPushButton(QStringLiteral("Simulate missed acknowledgment"), &window);
    QObject::connect(missed, &QPushButton::clicked, &window, [&preview] { preview.become(RadioPanelState::unknown); });
    side->addWidget(missed);
    auto* failed_stop = new QPushButton(QStringLiteral("Simulate failed Stop"), &window);
    QObject::connect(failed_stop, &QPushButton::clicked, &window, [&preview] { preview.become(RadioPanelState::stop_retry); });
    side->addWidget(failed_stop);
    auto* busy = new QPushButton(QStringLiteral("Simulate port in use"), &window);
    QObject::connect(busy, &QPushButton::clicked, &window, [&preview] { preview.become(RadioPanelState::busy_elsewhere); });
    side->addWidget(busy);
    side->addStretch();
    layout->addLayout(side, 2);

    preview.publish();
    window.resize(1000, 680);
    window.show();
    return app.exec();
}

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    if (argc > 1 && QLatin1String(argv[1]) == QLatin1String("--interactive"))
    {
        return interactive(app);
    }
    int result = 0;
    QTimer::singleShot(0, &app,
                       [&]
                       {
                           result = workspace_cases();
                           if (result == 0)
                           {
                               result = settings_cases();
                           }
                           if (result == 0)
                           {
                               result = supported_model_cases();
                           }
                           if (result == 0)
                           {
                               result = production_discovery_case();
                           }
                           app.quit();
                       });
    app.exec();
    return result;
}
