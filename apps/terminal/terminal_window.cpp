/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "terminal_window.hpp"

#include <QAction>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#if defined(MODEM_TERMINAL_OPERATOR)
#include "audio_setup_view.hpp"
#include "audio_workspace.hpp"
#include "logging_workspace.hpp"
#include "modem_radio_page.hpp"
#include "modem_workspace.hpp"
#include "module_setup_view.hpp"
#include "operator_controller.hpp"
#include "operator_workspace.hpp"
#include "platform/serial_port_discovery.hpp"
#include "radio_models.hpp"
#include "radio_settings_page.hpp"
#include "radio_workspace.hpp"
#include "recording_workspace.hpp"
#include "reporting_workspace.hpp"
#include "station_settings_dialog.hpp"

#include <QFile>
#include <QFileDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#endif

namespace modem_app
{
namespace
{

QString shell_text(const char* text)
{
    return QCoreApplication::translate("TerminalWindow", text);
}

constexpr auto kShellStyle = R"(
    QMainWindow, QWidget#terminalSurface, QDialog {
        background-color: #f3f6f8;
        color: #142b40;
    }
    QMenuBar, QMenu, QFrame#terminalHeader, QFrame#terminalWorkspace {
        background-color: #ffffff;
        color: #142b40;
    }
    QMenuBar, QFrame#terminalHeader {
        border-bottom: 1px solid #d4dee7;
    }
    QMenuBar::item {
        padding: 5px 9px;
        background: transparent;
    }
    QMenuBar::item:selected, QMenu::item:selected {
        background-color: #e0f1ee;
        color: #005952;
    }
    QFrame#terminalWorkspace {
        border: 1px solid #d4dee7;
        border-radius: 6px;
    }
    QLabel {
        color: #142b40;
    }
    QLabel#terminalTitle {
        font-size: 13pt;
        font-weight: 600;
    }
    QLabel#terminalEmpty {
        font-size: 16pt;
        font-weight: 600;
    }
    QLabel#terminalEmptyDetail, QLabel#terminalSettingsDetail {
        color: #496177;
    }
    QToolButton#terminalSettingsButton {
        background-color: #e0f1ee;
        color: #005952;
        border: 1px solid #9fc9c4;
        border-radius: 5px;
        padding: 6px 12px;
    }
    QToolButton#terminalSettingsButton:hover {
        background-color: #cfe9e4;
    }
    QToolButton#terminalSettingsButton:focus {
        border-color: #00766e;
    }
    QToolButton#terminalSettingsButton:pressed {
        background-color: #b9ddd7;
    }
    QTabWidget#terminalModuleTabs::pane {
        border: none;
        border-top: 1px solid #d4dee7;
        background-color: #f3f6f8;
    }
    QTabWidget#terminalModuleTabs > QStackedWidget {
        background-color: #f3f6f8;
    }
    QTabBar#terminalModuleTabBar::tab {
        background-color: #ffffff;
        color: #496177;
        border-bottom: 2px solid #d4dee7;
        min-width: 60px;
        padding: 5px 13px;
    }
    QTabBar#terminalModuleTabBar::tab:selected {
        background-color: #e0f1ee;
        color: #005952;
        border-bottom-color: #00766e;
    }
    QTabBar#terminalModuleTabBar::tab:focus {
        outline: 1px solid #00766e;
    }
    QWidget#loggingWorkspace QCheckBox { color: #142b40; }
    QWidget#loggingWorkspace QComboBox, QWidget#recordingWorkspace QComboBox, QWidget#recordingWorkspace QLineEdit {
        background: #ffffff; color: #142b40;
        border: 1px solid #b8c9d6; border-radius: 4px; padding: 5px;
    }
    QWidget#loggingWorkspace QComboBox QAbstractItemView, QTableWidget#loggingTable {
        background: #ffffff; color: #142b40; gridline-color: #d4dee7;
        selection-background-color: #e0f1ee; selection-color: #005952;
    }
    QTableWidget#loggingTable { border: 1px solid #d4dee7; }
    QTableWidget#loggingTable QHeaderView::section {
        background: #e9eef2; color: #142b40; border: 0;
        border-right: 1px solid #d4dee7; border-bottom: 1px solid #d4dee7; padding: 4px;
    }
    QWidget#recordingWorkspace QGroupBox {
        color: #142b40; background: #ffffff; border: 1px solid #d4dee7;
        border-radius: 6px; margin-top: 8px; padding: 8px;
    }
    QWidget#recordingWorkspace QGroupBox::title {
        color: #142b40; subcontrol-origin: margin; left: 8px; padding: 0 4px;
        font-weight: bold;
    }
    QWidget#recordingWorkspace QPushButton {
        background: #ffffff; color: #142b40;
        border: 1px solid #b8c9d6; border-radius: 4px; padding: 5px 12px;
    }
    QWidget#recordingWorkspace QPushButton#recordingStart:enabled {
        background: #00766e; color: #ffffff; border-color: #00766e;
    }
    QWidget#recordingWorkspace QPushButton:disabled {
        background: #e9eef2; color: #687c8c; border-color: #d4dee7;
    }
    QWidget#recordingWorkspace QPushButton:focus, QWidget#recordingWorkspace QLineEdit:focus {
        border: 1px solid #00766e;
    }
    QStatusBar {
        background-color: #f3f6f8;
        color: #496177;
        border-top: 1px solid #d4dee7;
    }
    QStatusBar::item {
        border: none;
    }
)";

#if defined(MODEM_TERMINAL_OPERATOR)
using terminal::AudioPanelAction;
using terminal::OperatorAction;
using terminal::OperatorPhase;
using terminal::ProviderState;

constexpr std::size_t index(OperatorAction action)
{
    return static_cast<std::size_t>(action);
}

QString provider_text(ProviderState state)
{
    switch (state)
    {
        case ProviderState::none: return shell_text("No Audio or ALE source loaded");
        case ProviderState::loading: return shell_text("Loading modules");
        case ProviderState::file_input: return shell_text("File Audio");
        case ProviderState::replay_pair: return shell_text("File Audio + 2G ALE");
        case ProviderState::native_audio: return shell_text("Native Audio");
        case ProviderState::cleanup_pending: return shell_text("Module cleanup pending");
    }
    return {};
}
#endif

} // namespace

#if defined(MODEM_TERMINAL_OPERATOR)
TerminalWindow::TerminalWindow(terminal::OperatorController& controller) : mController(controller)
#else
TerminalWindow::TerminalWindow() : mSettingsDialog(new QDialog(this))
#endif
{
    setWindowTitle(shell_text("Modem Terminal"));
    setStyleSheet(QString::fromLatin1(kShellStyle));
    resize(960, 640);
    setMinimumSize(360, 260);

    auto* file_menu = menuBar()->addMenu(shell_text("&File"));
#if defined(MODEM_TERMINAL_OPERATOR)
    file_menu->setToolTipsVisible(true);
    auto prepare_action = [this](OperatorAction id, const char* label)
    {
        auto* action = new QAction(shell_text(label), this);
        mActions[index(id)] = action;
        return action;
    };
    auto* open = prepare_action(OperatorAction::open_replay, "&Open recording...");
    open->setShortcut(QKeySequence::Open);
    file_menu->addAction(open);
    file_menu->addSeparator();
    connect(open, &QAction::triggered, this, &TerminalWindow::open_replay);
#endif
    auto* exit_action = file_menu->addAction(shell_text("E&xit"));
    exit_action->setShortcut(QKeySequence::Quit);
    connect(exit_action, &QAction::triggered, this, &TerminalWindow::close);

#if defined(MODEM_TERMINAL_OPERATOR)
    auto* station_menu = menuBar()->addMenu(shell_text("&Station"));
    station_menu->setToolTipsVisible(true);
    auto* pause = prepare_action(OperatorAction::pause_resume, "&Pause replay");
    pause->setShortcut(QKeySequence(QKeyCombination(Qt::ControlModifier, Qt::Key_Space)));
    station_menu->addAction(pause);
    connect(pause, &QAction::triggered, this, [this] { (void)mController.pause_resume(); });
    auto* stop = prepare_action(OperatorAction::stop, "S&top replay");
    stop->setShortcut(QKeySequence(QKeyCombination(Qt::ControlModifier, Qt::Key_Period)));
    station_menu->addAction(stop);
    connect(stop, &QAction::triggered, this, &TerminalWindow::request_stop);
    station_menu->addSeparator();
    auto* route = prepare_action(OperatorAction::route_ale, "Enable ALE receive");
    station_menu->addAction(route);
    connect(route, &QAction::triggered, this,
            [this]
            {
                if (mController.embedded_modem())
                {
                    // The station is on the modem: receive is its command, not a PC route.
                    const auto result = mController.set_modem_receive(!mController.modem_snapshot().receiving);
                    if (result.status != terminal::ModuleStatus::ok)
                    {
                        statusBar()->showMessage(QString::fromStdString(result.detail), 5000);
                    }
                    return;
                }
                if (mAudioSnapshot && !mAudioSnapshot->subscribers.empty() && mSnapshot)
                {
                    const auto result = mController.route_subscriber(mAudioSnapshot->input.source, mAudioSnapshot->subscribers.front().id, !mSnapshot->ale_route_active);
                    if (result.status != terminal::ModuleStatus::ok)
                    {
                        statusBar()->showMessage(QString::fromStdString(result.detail), 5000);
                    }
                }
            });
    station_menu->addAction(prepare_action(OperatorAction::scan, "Scan"));
    station_menu->addAction(prepare_action(OperatorAction::sound, "Sound"));
    station_menu->addAction(prepare_action(OperatorAction::monitor_audio, "Monitor audio"));
    station_menu->addAction(prepare_action(OperatorAction::call, "Call"));
    station_menu->addAction(prepare_action(OperatorAction::send_message, "Send message"));

#endif

    auto* tools_menu = menuBar()->addMenu(shell_text("&Tools"));
#if defined(MODEM_TERMINAL_OPERATOR)
    auto* settings_action = prepare_action(OperatorAction::settings, "&Settings...");
    tools_menu->addAction(settings_action);
#else
    auto* settings_action = tools_menu->addAction(shell_text("&Settings..."));
#endif
    settings_action->setObjectName(QStringLiteral("terminalSettingsAction"));
#if defined(MODEM_TERMINAL_OPERATOR)
    settings_action->setIconText(QStringLiteral("\u2699 ") + shell_text("Settings"));
#else
    settings_action->setIconText(shell_text("Settings"));
#endif
    settings_action->setShortcut(QKeySequence(QKeyCombination(Qt::ControlModifier, Qt::Key_Comma)));
    connect(settings_action, &QAction::triggered, this, &TerminalWindow::open_settings);

    auto* surface = new QWidget(this);
    surface->setObjectName(QStringLiteral("terminalSurface"));
    auto* column = new QVBoxLayout(surface);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    setCentralWidget(surface);

    auto* header = new QFrame(surface);
    header->setObjectName(QStringLiteral("terminalHeader"));
    auto* header_row = new QHBoxLayout(header);
    header_row->setContentsMargins(20, 12, 20, 12);
    auto* title = new QLabel(shell_text("Modem Terminal"), header);
    title->setObjectName(QStringLiteral("terminalTitle"));
    auto* settings_button = new QToolButton(header);
    settings_button->setObjectName(QStringLiteral("terminalSettingsButton"));
    settings_button->setDefaultAction(settings_action);
    settings_button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    settings_button->setFocusPolicy(Qt::StrongFocus);
    header_row->addWidget(title);
    header_row->addStretch();
#if defined(MODEM_TERMINAL_OPERATOR)
    mProfileLabel = new QLabel(header);
    mProfileLabel->setTextFormat(Qt::PlainText);
    mProfileLabel->setObjectName(QStringLiteral("terminalProfile"));
    header_row->addWidget(mProfileLabel);
#endif
    header_row->addWidget(settings_button);
    column->addWidget(header);

#if defined(MODEM_TERMINAL_OPERATOR)
    resize(1210, 760);
    setMinimumSize(860, 540);
    mModuleTabs = new QTabWidget(surface);
    mModuleTabs->setObjectName(QStringLiteral("terminalModuleTabs"));
    mModuleTabs->setAccessibleName(shell_text("Module views"));
    mModuleTabs->tabBar()->setObjectName(QStringLiteral("terminalModuleTabBar"));
    mModuleTabs->tabBar()->setExpanding(false);
    mAleWorkspace = new terminal::OperatorWorkspace(
        mActions,
        [this](const std::string& address)
        {
            // The one explicit save-heard-station route: the normal Settings
            // opening (a no-op while the dialog is already up, so unapplied
            // drafts survive), then the central Contacts page prefilled.
            open_settings();
            mSettingsDialog->open_contacts_prefill(address);
        },
        mModuleTabs);
    // The controller IS the typed station command surface; binding it turns
    // the ALE page's typed strip live (scan/sound/call/unlink by snapshot
    // availability) and retires the legacy duplicates.
    mAleWorkspace->set_station_commands(&mController);
    mAleWorkspace->set_resume_command([this] { return mController.resume_modem(); });
    mAudioWorkspace = new terminal::AudioWorkspace(mActions, mController, mModuleTabs);
    mModuleTabs->addTab(mAleWorkspace, shell_text("ALE"));
    mAudioSetup = new terminal::AudioSetupView(mController, mModuleTabs);
    mAudioPage = new terminal::ModuleSetupView(shell_text("Setup: audio devices"), mAudioSetup, mAudioWorkspace, mModuleTabs);
    mAudioPage->setObjectName(QStringLiteral("audioModulePage"));
    mModuleTabs->addTab(mAudioPage, shell_text("Audio"));
    // The actual Radio tab: a thin view of the controller's copied radio
    // snapshot, dispatching through the controller's command surface.
    mRadioWorkspace = new terminal::RadioWorkspace(mController.radio_commands(), mModuleTabs);
    mRadioSetup = new terminal::RadioSettingsPage(mController.radio_commands().apply_setup, mModuleTabs);
    mRadioSetup->set_models(terminal::supported_radio_models());
    mRadioPage = new terminal::ModuleSetupView(shell_text("Setup: radio connection"), mRadioSetup, mRadioWorkspace, mModuleTabs,
                                               [this]
                                               {
                                                   const auto ports = discover_serial_ports();
                                                   mRadioSetup->set_available_ports(ports ? ports.value() : std::vector<std::string>{}, ports ? std::string{} : std::string{ports.error().message});
                                               });
    mRadioPage->setObjectName(QStringLiteral("radioNativePage"));
    // The Radio tab shows the radio of the station that runs: this PC's radio
    // module, or the radio of the embedded modem. The modem's page has no
    // radio module, port or audio device of this PC behind it; its two
    // commands go to the modem's station. The PC's page and its saved setup
    // are untouched while the modem's page is shown.
    mModemRadioPage = new terminal::ModemRadioPage({.refresh = [this] { mController.refresh_modem_radio(); },
                                                    .apply = [this](const station::RadioSetup& setup, std::uint64_t edit_scope) { return mController.apply_modem_radio(setup, edit_scope); }},
                                                   mModuleTabs);
    mRadioStack = new QStackedWidget(mModuleTabs);
    mRadioStack->setObjectName(QStringLiteral("radioModulePage"));
    mRadioStack->addWidget(mRadioPage);
    mRadioStack->addWidget(mModemRadioPage);
    mModuleTabs->addTab(mRadioStack, shell_text("Radio"));
    // Where the ALE station runs, and for an embedded modem its COM port and connection.
    mModemWorkspace = new terminal::ModemWorkspace({.remember = [this](const terminal::ModemBackendSettings& settings) { return mController.remember_modem_backend(settings); },
                                                    .connect = [this](std::string_view port) { return mController.connect_modem(port); },
                                                    .disconnect = [this] { return mController.disconnect_modem(); },
                                                    .set_receive = [this](bool enabled) { return mController.set_modem_receive(enabled); },
                                                    .resume = [this] { return mController.resume_modem(); },
                                                    .switch_now = [this] { return mController.switch_modem_backend(); },
                                                    .use_pc_settings = [this](std::uint8_t loss_policy) { return mController.use_pc_settings(loss_policy); },
                                                    .keep_modem_settings = [this] { return mController.keep_modem_settings(); },
                                                    .list_ports =
                                                        []
                                                    {
                                                        std::vector<std::string> names;
                                                        if (const auto ports = discover_serial_ports(); ports)
                                                        {
                                                            names = ports.value();
                                                        }
                                                        return names;
                                                    }},
                                                   mModuleTabs);
    mModuleTabs->addTab(mModemWorkspace, shell_text("Modem"));
    mRecordingWorkspace = new terminal::RecordingWorkspace(
        {.start = [this](const terminal::RecordingStartRequest& request) { return mController.start_recording(request); },
         .stop = [this] { return mController.stop_recording(); },
         .set_direction = [this](terminal::RecordingDirection direction) { return mController.set_recording_direction(direction); }},
        mModuleTabs);
    mModuleTabs->addTab(mRecordingWorkspace, shell_text("Recording"));
    mLoggingWorkspace = new terminal::LoggingWorkspace(mModuleTabs);
    mModuleTabs->addTab(mLoggingWorkspace, shell_text("Logging"));
    mReportingWorkspace = new terminal::ReportingWorkspace(mController, mModuleTabs);
    mModuleTabs->addTab(mReportingWorkspace, shell_text("Reporting"));
    column->addWidget(mModuleTabs, 1);
    mSettingsDialog = new terminal::StationSettingsDialog([this](const terminal::StationDraft& draft) { return mController.apply_settings(draft); }, this, nullptr, &mController, {},
                                                          [this](const std::vector<terminal::AleContact>& draft)
                                                          {
                                                              auto result = mController.apply_contacts(draft);
                                                              if (result.applied)
                                                              {
                                                                  refresh_operator_tools();
                                                              }
                                                              return result;
                                                          },
                                                          [this](const std::vector<terminal::AmdPreset>& draft)
                                                          {
                                                              auto result = mController.apply_amd_presets(draft);
                                                              if (result.applied)
                                                              {
                                                                  refresh_operator_tools();
                                                              }
                                                              return result;
                                                          },
                                                          [this](const terminal::LoggingSettingsDraft& draft) { return mController.apply_logging_settings(draft); },
                                                          [this](const terminal::ReportingSettingsDraft& draft) { return mController.apply_settings(draft); },
                                                          [this](const terminal::AnswerPolicyDraft& draft) { return mController.apply_answer_policy(draft); }, true);
    refresh_operator_tools();
    mProviderLabel = new QLabel(statusBar());
    mProviderLabel->setObjectName(QStringLiteral("terminalProviderState"));
    statusBar()->addPermanentWidget(mProviderLabel);
    auto* refresh = new QTimer(this);
    connect(refresh, &QTimer::timeout, this, &TerminalWindow::refresh_operator);
    refresh_operator();
    refresh->start(100);
#else
    auto* workspace = new QFrame(surface);
    workspace->setObjectName(QStringLiteral("terminalWorkspace"));
    auto* workspace_column = new QVBoxLayout(workspace);
    workspace_column->setContentsMargins(22, 18, 22, 18);
    workspace_column->setSpacing(6);

    auto* empty = new QLabel(shell_text("No modules loaded"), workspace);
    empty->setObjectName(QStringLiteral("terminalEmpty"));
    empty->setAlignment(Qt::AlignCenter);
    empty->setWordWrap(true);
    auto* detail = new QLabel(shell_text("Module settings and commands are unavailable."), workspace);
    detail->setObjectName(QStringLiteral("terminalEmptyDetail"));
    detail->setAlignment(Qt::AlignCenter);
    detail->setWordWrap(true);

    workspace_column->addStretch();
    workspace_column->addWidget(empty);
    workspace_column->addWidget(detail);
    workspace_column->addStretch();
    auto* workspace_margin = new QVBoxLayout;
    workspace_margin->setContentsMargins(16, 16, 16, 16);
    workspace_margin->addWidget(workspace);
    column->addLayout(workspace_margin, 1);

    statusBar()->showMessage(shell_text("Idle"));

    mSettingsDialog->setObjectName(QStringLiteral("terminalSettingsDialog"));
    mSettingsDialog->setWindowTitle(shell_text("Application Settings"));
    mSettingsDialog->setWindowModality(Qt::WindowModal);
    auto* settings_column = new QVBoxLayout(mSettingsDialog);
    settings_column->setContentsMargins(20, 20, 20, 16);
    settings_column->setSpacing(16);
    auto* settings_detail = new QLabel(shell_text("Module settings are unavailable because no modules are loaded."), mSettingsDialog);
    settings_detail->setObjectName(QStringLiteral("terminalSettingsDetail"));
    settings_detail->setWordWrap(true);
    settings_column->addWidget(settings_detail);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, mSettingsDialog);
    connect(buttons, &QDialogButtonBox::rejected, mSettingsDialog, &QDialog::reject);
    settings_column->addWidget(buttons);
    mSettingsDialog->resize(400, mSettingsDialog->sizeHint().height());
#endif
}

#if defined(MODEM_TERMINAL_OPERATOR)
namespace
{

// The controller accepts a radio setup only at its checked stopped boundary
// and revalidates at Apply; the Settings page mirrors that boundary here so
// its Apply eligibility states the same truth with its reason.
[[nodiscard]] terminal::ActionState radio_apply_state(const terminal::RadioPanelSnapshot& snapshot)
{
    switch (snapshot.state)
    {
    case terminal::RadioPanelState::no_module:
    case terminal::RadioPanelState::disconnected:
        return {true, {}};
    default:
        return {false, "Disconnect the radio before changing its setup."};
    }
}

} // namespace

void TerminalWindow::open_replay()
{
    const auto path = QFileDialog::getOpenFileName(this, shell_text("Open recording"), {},
        shell_text("PCM recordings (*.wav);;All files (*)"));
    if (path.isEmpty())
    {
        return;
    }
#if defined(_WIN32)
    const auto result = mController.open_file(std::filesystem::path{path.toStdWString()});
#else
    const auto result = mController.open_file(std::filesystem::path{QFile::encodeName(path).toStdString()});
#endif
    if (result.status == terminal::ModuleStatus::ok)
    {
        mModuleTabs->setCurrentWidget(mAudioPage);
        refresh_operator();
    }
    else
    {
        statusBar()->showMessage(QString::fromStdString(result.detail), 5000);
    }
}

void TerminalWindow::refresh_operator()
{
    mAudioWorkspace->set_audio_supervision(mController.audio_supervision_snapshot());
    const bool station_saving = mController.station_settings_saving();
    if (auto snapshot = mController.snapshot_after(mSnapshot ? mSnapshot->revision : 0U))
    {
        mSnapshot = std::move(snapshot);
        const auto& view = *mSnapshot;
        mActions[index(OperatorAction::pause_resume)]->setText(view.phase == OperatorPhase::paused
            ? shell_text("&Resume replay") : shell_text("&Pause replay"));
        mActions[index(OperatorAction::route_ale)]->setText(view.ale_route_active ? shell_text("Disable ALE receive") : shell_text("Enable ALE receive"));
        mActions[index(OperatorAction::stop)]->setText(view.phase == OperatorPhase::stop_retry
            ? shell_text("&Retry Stop") : shell_text("S&top replay"));
        for (std::size_t i = 0; i < mActions.size(); ++i)
        {
            if (i == index(OperatorAction::send_message))
            {
                continue; // The typed composer owns this menu action and its button.
            }
            mActions[i]->setEnabled(view.actions[i].available);
            const auto reason = QString::fromStdString(view.actions[i].reason);
            mActions[i]->setStatusTip(reason);
            mActions[i]->setToolTip(reason.isEmpty() ? mActions[i]->text() : reason);
        }
        mProfileLabel->setText(shell_text("Profile  %1").arg(QString::fromStdString(view.station.profile_name)));
        mProviderLabel->setText(view.station_on_modem ? QString::fromStdString(view.station_detail) : provider_text(view.providers) + shell_text("  |  Script unavailable"));
        auto status = QString::fromStdString(view.status);
        if (view.station_on_modem)
        {
            status.clear(); // The PC's audio status says nothing about the modem's station.
        }
        else if (view.providers == ProviderState::replay_pair || view.providers == ProviderState::file_input || view.providers == ProviderState::native_audio || view.phase == OperatorPhase::completed)
        {
            status += QStringLiteral("  |  ") + QString::fromStdString(view.input_name);
            status += shell_text("  |  %1 frames").arg(view.processed_frames);
        }
        if (view.dropped_observations != 0U)
        {
            status += shell_text("  |  %1 observations dropped").arg(view.dropped_observations);
        }
        statusBar()->showMessage(status);
        statusBar()->setToolTip(view.fault.empty() || (view.station_on_modem && view.fault_is_local_input)
                                    ? QString{}
                                    : QStringLiteral("<qt>") + QString::fromStdString(view.fault).toHtmlEscaped() + QStringLiteral("</qt>"));
        mSettingsDialog->set_apply_state(view.apply_settings);
        mAleWorkspace->set_snapshot(view);
        mAudioWorkspace->set_snapshot(view);
    }
    // Saving can finish without a new screen snapshot. Poll completion every tick,
    // preserving the open dialog's edits while its submitted copies are settled.
    mSettingsDialog->update_station_save(station_saving, mSnapshot ? mSnapshot->station_settings_warning : std::string{}, mController.answer_policy_fault());
    if (auto audio = mController.audio_snapshot_after(mAudioSnapshot ? mAudioSnapshot->revision : 0U))
    {
        mAudioSetup->update_snapshot(*audio);
        mAudioSnapshot = std::move(audio);
        mAudioWorkspace->set_audio_snapshot(*mAudioSnapshot);
    }
    if (auto recording = mController.recording_snapshot_after(mRecordingRevision))
    {
        mRecordingRevision = recording->revision;
        mRecordingWorkspace->apply_snapshot(*recording);
    }
    const auto modem = mController.modem_snapshot();
    mModemWorkspace->set_snapshot(modem);
    mAleWorkspace->set_modem_snapshot(modem);
    mAudioPage->set_embedded(modem.running == terminal::ModemBackend::embedded);
    mRadioPage->set_embedded(modem.running == terminal::ModemBackend::embedded);
    if (const auto revision = mController.modem_radio_revision(); mModemRadioRevision != revision)
    {
        const auto modem_radio = mController.modem_radio_snapshot();
        mModemRadioRevision = modem_radio.revision;
        mModemRadioPage->set_snapshot(modem_radio);
    }
    if (auto* shown = modem.running == terminal::ModemBackend::embedded ? static_cast<QWidget*>(mModemRadioPage) : static_cast<QWidget*>(mRadioPage); mRadioStack->currentWidget() != shown)
    {
        mRadioStack->setCurrentWidget(shown);
    }
    if (auto radio = mController.radio_snapshot_after(mRadioSnapshot ? mRadioSnapshot->revision : 0U))
    {
        if (!mRadioSnapshot)
        {
            mRadioSetup->open_draft(radio->setup, radio_apply_state(*radio));
        }
        mRadioSnapshot = std::move(radio);
        mRadioWorkspace->set_snapshot(*mRadioSnapshot);
        // Update eligibility without replacing the tab-owned unsaved draft.
        mRadioSetup->set_apply_state(radio_apply_state(*mRadioSnapshot));
    }
    if (auto station = mController.station_snapshot_after(mStationSnapshot ? mStationSnapshot->revision : 0U))
    {
        mStationSnapshot = std::move(station);
        mAleWorkspace->set_station_snapshot(*mStationSnapshot);
        mSettingsDialog->refresh_station_plan(*mStationSnapshot);
    }
    if (const auto history = mController.local_lqa_snapshot_after(mLocalLqaRevision))
    {
        mLocalLqaRevision = history->revision;
        mAleWorkspace->set_local_lqa_snapshot(history->history);
    }
    if (const auto exchanges = mController.exchange_snapshot_after(mExchangeRevision))
    {
        mExchangeRevision = exchanges->revision;
        mAleWorkspace->set_exchange_snapshot(exchanges->history);
    }
    if (const auto logging = mController.logging_snapshot_after(mLoggingRevision))
    {
        mLoggingRevision = logging->revision;
        mLoggingWorkspace->apply_snapshot(*logging);
        mSettingsDialog->update_logging_availability(*logging);
    }
    if (const auto reporting = mController.reporting_snapshot_after(mReportingRevision))
    {
        mReportingRevision = reporting->revision;
        mReportingWorkspace->apply_snapshot(*reporting);
    }
    if (mAudioSnapshot)
    {
        auto* open = mActions[index(OperatorAction::open_replay)];
        const auto& availability = mAudioSnapshot->action(AudioPanelAction::open_file);
        const auto reason = QString::fromStdString(availability.reason);
        open->setEnabled(availability.available);
        open->setStatusTip(reason);
        open->setToolTip(reason.isEmpty() ? open->text() : reason);
    }
    if (mClosePending)
    {
        if (mController.close_ready())
        {
            close();
        }
        else if (mSnapshot && mSnapshot->phase == OperatorPhase::stop_retry && !mCloseRetryOffered)
        {
            offer_close_retry();
        }
    }
}

void TerminalWindow::request_stop()
{
    if (mController.request_stop() == terminal::ModuleStatus::ok)
    {
        mCloseRetryOffered = false;
    }
}

void TerminalWindow::offer_close_retry()
{
    if (mCloseDialog != nullptr)
    {
        return;
    }
    mCloseRetryOffered = true;
    // A retained exit is offered only when the controller can actually honor
    // it: with a potentially keyed radio it rightly refuses, and a button
    // that silently dismisses would be a lie — the dialog then offers retry
    // and inspection alone, saying why. No checked-shutdown step is weakened.
    const bool retained_exit_allowed = mController.can_exit_with_retained_cleanup();
    const auto explanation = retained_exit_allowed
        ? shell_text("Retry Stop, inspect the fault with close still pending, or exit and let the operating system release the retained resources.")
        : shell_text("Retry Stop or inspect the fault with close still pending. Exiting now is refused: the radio may still be keyed, so cleanup must finish first.");
    mCloseDialog = new QMessageBox(QMessageBox::Warning, shell_text("Module cleanup failed"),
        explanation + QStringLiteral("\n\n") + QString::fromStdString(mSnapshot->fault),
        QMessageBox::NoButton, this);
    mCloseDialog->setTextFormat(Qt::PlainText);
    auto* retry = mCloseDialog->addButton(QMessageBox::Retry);
    auto* keep = mCloseDialog->addButton(shell_text("Inspect Fault"), QMessageBox::RejectRole);
    auto* exit = retained_exit_allowed ? mCloseDialog->addButton(shell_text("Exit"), QMessageBox::DestructiveRole) : nullptr;
    mCloseDialog->setDefaultButton(retry);
    mCloseDialog->setEscapeButton(keep);
    connect(mCloseDialog, &QMessageBox::finished, this, [this, retry, exit]
    {
        auto* dialog = mCloseDialog;
        mCloseDialog = nullptr;
        if (dialog->clickedButton() == retry)
        {
            request_stop();
        }
        else if (exit != nullptr && dialog->clickedButton() == exit)
        {
            (void)mController.exit_with_retained_cleanup();
        }
        dialog->deleteLater();
    });
    mCloseDialog->setWindowModality(Qt::WindowModal);
    mCloseDialog->open();
}

void TerminalWindow::refresh_operator_tools()
{
    const auto tools = mController.ale_operator_tools();
    mAleWorkspace->set_operator_tools(tools.contacts, tools.presets);
}

void TerminalWindow::open_settings()
{
    if (!mSettingsDialog->isVisible())
    {
        const auto current = mController.snapshot_after(0U);
        if (current)
        {
            mSettingsDialog->open_draft(current->station, current->apply_settings, nullptr, current->station_settings_warning, current->link_timeout);
            const auto tools = mController.ale_operator_tools();
            mSettingsDialog->open_operator_tools(tools.contacts, tools.presets, tools.contact_warning, tools.preset_warning);
            // The channel plan and the radio setup open once per dialog
            // opening, from the saved state the controller reports; later
            // ticks adjust Apply eligibility only and never touch edits.
            if (const auto station = mController.station_snapshot_after(0U))
            {
                mSettingsDialog->open_station_plan(
                    station->plan, station->actions[static_cast<std::size_t>(terminal::StationAction::configure_channels)], station->plan_persistence);
            }
            else
            {
                mSettingsDialog->await_station_plan();
            }
            if (const auto logging = mController.logging_snapshot_after(0U))
            {
                mSettingsDialog->open_logging_draft(*logging);
            }
            if (const auto reporting = mController.reporting_snapshot_after(0U))
            {
                mSettingsDialog->open_reporting_draft(reporting->settings);
            }
            mSettingsDialog->open_answer_policy(mController.saved_answer_policy(), mController.answer_policy_fault());
        }
    }
}

void TerminalWindow::closeEvent(QCloseEvent* event)
{
    if (mController.close_ready())
    {
        if (mSettingsDialog->isVisible())
        {
            mSettingsDialog->reject();
        }
        QMainWindow::closeEvent(event);
        return;
    }
    event->ignore();
    if (!mClosePending)
    {
        mClosePending = true;
        mController.request_close();
    }
    else if (mSnapshot && mSnapshot->phase == OperatorPhase::stop_retry)
    {
        offer_close_retry();
    }
}
#else
void TerminalWindow::open_settings()
{
    if (!mSettingsDialog->isVisible())
    {
        mSettingsDialog->open();
    }
}

void TerminalWindow::closeEvent(QCloseEvent* event)
{
    QMainWindow::closeEvent(event);
    if (event->isAccepted() && mSettingsDialog->isVisible())
    {
        mSettingsDialog->reject();
    }
}

#endif

} // namespace modem_app
