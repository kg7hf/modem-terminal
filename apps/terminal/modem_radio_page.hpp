/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_station_panel_contract.hpp"
#include "modem_radio_panel.hpp"

#include <QWidget>

#include <cstdint>
#include <functional>
#include <string>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QShowEvent;

namespace modem_app::terminal
{

// What the page calls. The controller implements both; a test supplies its own.
struct ModemRadioCommands
{
    // Asks for the modem's radio records afresh. Requests are coalesced: one
    // read at a time, however often this is called.
    std::function<void()> refresh{};
    // Hands the setup, drawn up on the records of the given edit scope, to the
    // modem's station. Refused at once with the reason when it cannot go now.
    std::function<StationCommandResult(const station::RadioSetup&, std::uint64_t)> apply{};
};

// The Radio tab while the ALE station runs on an embedded modem: the board
// spoken to, what that board has saved, what it did with it, and a setup to
// send, chosen only among what the board's firmware lists.
//
// Everything shown is drawn from a copied snapshot. The fields come from the
// ModemRadioEditor: the allowed values are the catalog entry's, and a model
// or value this version has no name for is shown by its number. The page has
// no radio port, no audio device and no radio module of this PC behind it:
// its two commands go to the modem's station, and nothing else leaves it.
// Children are Qt parent owned.
class ModemRadioPage final : public QWidget
{
public:
    explicit ModemRadioPage(ModemRadioCommands commands, QWidget* parent = nullptr);

    void set_snapshot(const ModemRadioPanelSnapshot& snapshot);

protected:
    // Opening the page asks for the records afresh.
    void showEvent(QShowEvent* event) override;

private:
    void fill();   // The fields, from the draft and the catalog.
    void render(); // The words, and what may be pressed.
    void choose_model();
    void edit_address();
    void press_apply();
    void edited();

    ModemRadioCommands mCommands;
    ModemRadioPanelSnapshot mSnapshot{};
    ModemRadioEditor mEditor{};
    std::uint64_t mInfoSerial{};
    bool mAddressBad{};
    std::string mRefusal{};        // Why the last press of Apply went nowhere.
    std::string mRefusalMessage{}; // The modem's last message when that was said.

    QLabel* mTarget{};
    QLabel* mStatus{};
    QGroupBox* mOnModem{};
    QLabel* mSaved{};
    QLabel* mBinding{};
    QGroupBox* mSetup{};
    QComboBox* mModel{};
    QLabel* mBaudLabel{};
    QComboBox* mBaud{};
    QLabel* mStopBitsLabel{};
    QComboBox* mStopBits{};
    QLabel* mPttLabel{};
    QComboBox* mPtt{};
    QLabel* mAddressLabel{};
    QLineEdit* mAddress{};
    QCheckBox* mTuner{};
    QLabel* mAudioPathLabel{};
    QComboBox* mAudioPath{};
    QLabel* mDraft{};
    QLabel* mApplyReason{};
    QLabel* mFeedback{};
    QPushButton* mRefresh{};
    QPushButton* mRevert{};
    QPushButton* mApply{};
};

} // namespace modem_app::terminal
