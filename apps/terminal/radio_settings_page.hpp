/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "radio_panel_contract.hpp"

#include <QWidget>

#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace modem_app::terminal
{

// The radio page for the framework's single Settings tree. The page is generic:
// the user chooses the radio model, then the port and the serial settings, and
// serial settings follow the model; ports always come from the OS. Everything is an
// in-memory draft; Apply hands it to the controller, which accepts it only at
// its checked stopped boundary, and Cancel restores the applied setup. The page
// never opens or enumerates a port itself. Children are Qt parent owned.
class RadioSettingsPage final : public QWidget
{
public:
    explicit RadioSettingsPage(std::function<SettingsResult(const RadioSetupDraft&)> apply, QWidget* parent = nullptr);

    // The radios the controller can drive, each with the settings it accepts.
    void set_models(std::vector<RadioModelChoice> models);
    // OS port names, independent of the radio model; the user may also type one.
    void set_available_ports(const std::vector<std::string>& ports, const std::string& error = {});
    // Loads the applied setup into the draft and shows whether Apply is allowed now.
    void open_draft(const RadioSetupDraft& applied, const ActionState& apply_state);
    void set_apply_state(const ActionState& apply_state);
    // Discards edits and restores the setup last loaded or applied.
    void cancel_draft();

private:
    void apply_draft();
    void load(const RadioSetupDraft& setup);
    void refill_for_model();
    void update_ptt_rows();
    void update_tuner_controls();
    void update_port_status();
    [[nodiscard]] const RadioModelChoice* selected_model() const;

    std::function<SettingsResult(const RadioSetupDraft&)> mApply;
    std::vector<RadioModelChoice> mModels{};
    RadioSetupDraft mApplied{};
    ActionState mApplyState{};
    bool mPortsKnown{};
    std::string mPortError{};
    QLabel* mPortStatus{};

    QComboBox* mModel{};
    QComboBox* mDevice{};
    QComboBox* mBaud{};
    QComboBox* mFraming{};
    QComboBox* mFlow{};
    QComboBox* mPtt{};
    QLineEdit* mAddress{};
    QLabel* mAddressLabel{};
    QComboBox* mDataInput{};
    QLabel* mDataInputLabel{};
    QLabel* mLineKeyedNote{};
    QComboBox* mPttDevice{};
    QLabel* mPttDeviceLabel{};
    QCheckBox* mTuner{};
    QLabel* mTunerNote{};
    QCheckBox* mAntenna{};
    QLabel* mApplyReason{};
    QLabel* mFeedback{};
    QPushButton* mApplyButton{};
};

} // namespace modem_app::terminal
