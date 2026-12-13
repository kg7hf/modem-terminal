/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_station_panel_contract.hpp"
#include "modem_panel_contract.hpp"

#include <QWidget>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class QComboBox;
class QGroupBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QShowEvent;

namespace modem_app::terminal
{

// What the Modem tab calls. The controller implements all of it; a test supplies its own.
struct ModemPanelCommands
{
    // Remembers where the station runs, for this start and the next. Empty when saved, else why not.
    std::function<std::string(const ModemBackendSettings&)> remember{};
    std::function<StationCommandResult(std::string_view)> connect{};
    std::function<StationCommandResult()> disconnect{};
    std::function<StationCommandResult(bool)> set_receive{};
    std::function<StationCommandResult()> resume{};
    // Moves the station to where the saved choice says, without a restart; refused with
    // the reason when the station is not idle.
    std::function<StationCommandResult()> switch_now{};
    // The operator's answer when the modem's settings differ from modem-terminal's.
    std::function<StationCommandResult(std::uint8_t)> use_pc_settings{}; // The controller-loss policy picked, 0 for none.
    std::function<StationCommandResult()> keep_modem_settings{};
    // The COM ports the OS lists, never opened here.
    std::function<std::vector<std::string>()> list_ports{};
};

// The Modem tab: where the ALE station runs and, for an embedded modem, its COM port,
// Connect and Disconnect, the modem's identity and state, and the receive switch.
// Everything shown is drawn from a copied snapshot; the tab keeps nothing of the
// modem's. Choosing where the station runs is saved and takes effect at once when the
// station is idle (ALE receive off on this PC, or the modem disconnected); otherwise the
// tab says what to stop first and offers Switch now. Children are Qt parent owned.
class ModemWorkspace final : public QWidget
{
public:
    explicit ModemWorkspace(ModemPanelCommands commands, QWidget* parent = nullptr);

    void set_snapshot(const ModemPanelSnapshot& snapshot);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void render();
    void fill_ports();
    void choose_backend();
    void press_connect();
    void press_receive();
    void switch_now();
    void press_settings_choice(bool use_pc);
    void offer_settings_choice();
    void say(const QString& text);

    ModemPanelCommands mCommands;
    ModemPanelSnapshot mSnapshot{};
    bool mHaveSnapshot{};
    bool mPortChosen{};
    std::uint64_t mPopupSerial{}; // The last difference the operator was asked about.

    QComboBox* mBackend{};
    QLabel* mBackendNote{};
    QLabel* mSettingsWarning{};
    QComboBox* mPort{};
    QPushButton* mRefreshPorts{};
    QPushButton* mConnect{};
    QPushButton* mDisconnect{};
    QPushButton* mReceive{};
    QPushButton* mResume{};
    QPushButton* mSwitch{};
    QGroupBox* mSettingsGroup{};
    QLabel* mSettingsMessage{};
    QLabel* mSettingsPc{};
    QLabel* mSettingsModem{};
    QLabel* mLossPolicyLabel{};
    QComboBox* mLossPolicy{};
    QPushButton* mUsePc{};
    QPushButton* mKeepModem{};
    QLabel* mReason{};
    QLabel* mSummary{};
    QLabel* mFeedback{};
    QPlainTextEdit* mDetails{};
};

} // namespace modem_app::terminal
