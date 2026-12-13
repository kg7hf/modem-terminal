/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QMainWindow>

#if defined(MODEM_TERMINAL_OPERATOR)
#include "ale_station_panel_contract.hpp"
#include "audio_panel_contract.hpp"
#include "operator_contract.hpp"
#include "radio_panel_contract.hpp"
#endif

class QCloseEvent;
class QDialog;
#if defined(MODEM_TERMINAL_OPERATOR)
class QAction;
class QLabel;
class QMessageBox;
class QStackedWidget;
class QTabWidget;
#endif

namespace modem_app
{

#if defined(MODEM_TERMINAL_OPERATOR)
namespace terminal
{
class AudioWorkspace;
class AudioSetupView;
class RadioSettingsPage;
class ModuleSetupView;
class OperatorWorkspace;
class OperatorController;
class ModemRadioPage;
class ModemWorkspace;
class RadioWorkspace;
class RecordingWorkspace;
class LoggingWorkspace;
class ReportingWorkspace;
class StationSettingsDialog;
}
#endif

class TerminalWindow final : public QMainWindow
{
public:
#if defined(MODEM_TERMINAL_OPERATOR)
    explicit TerminalWindow(terminal::OperatorController& controller);
#else
    TerminalWindow();
#endif

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void open_settings();

#if defined(MODEM_TERMINAL_OPERATOR)
    void open_replay();
    void refresh_operator();
    void refresh_operator_tools();
    void request_stop();
    void offer_close_retry();

    terminal::OperatorController& mController;
    std::array<QAction*, terminal::operator_action_count> mActions{};
    terminal::StationSettingsDialog* mSettingsDialog{};
    terminal::OperatorWorkspace* mAleWorkspace{};
    terminal::AudioWorkspace* mAudioWorkspace{};
    terminal::AudioSetupView* mAudioSetup{};
    terminal::RadioSettingsPage* mRadioSetup{};
    terminal::ModuleSetupView* mAudioPage{};
    terminal::ModuleSetupView* mRadioPage{};
    terminal::RadioWorkspace* mRadioWorkspace{};
    // The Radio tab: the PC's radio, or the modem's when the station runs on a modem.
    QStackedWidget* mRadioStack{};
    terminal::ModemRadioPage* mModemRadioPage{};
    terminal::ModemWorkspace* mModemWorkspace{};
    terminal::RecordingWorkspace* mRecordingWorkspace{};
    terminal::LoggingWorkspace* mLoggingWorkspace{};
    terminal::ReportingWorkspace* mReportingWorkspace{};
    QTabWidget* mModuleTabs{};
    QLabel* mProfileLabel{};
    QLabel* mProviderLabel{};
    QMessageBox* mCloseDialog{};
    std::optional<terminal::OperatorSnapshot> mSnapshot{};
    std::optional<terminal::AudioPanelSnapshot> mAudioSnapshot{};
    std::optional<terminal::StationPanelSnapshot> mStationSnapshot{};
    std::optional<terminal::RadioPanelSnapshot> mRadioSnapshot{};
    std::optional<std::uint64_t> mModemRadioRevision{};
    std::uint64_t mLoggingRevision{};
    std::uint64_t mReportingRevision{};
    std::uint64_t mRecordingRevision{};
    std::uint64_t mLocalLqaRevision{};
    std::uint64_t mExchangeRevision{};
    bool mClosePending{};
    bool mCloseRetryOffered{};
#else
    QDialog* const mSettingsDialog;
#endif
};

} // namespace modem_app
