/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "logging_panel_contract.hpp"
#include "operator_contract.hpp"

#include <QWidget>

#include <functional>
#include <string>
#include <string_view>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace modem_app::terminal
{

// The Logging page for the framework's single Settings tree, in the existing
// Settings style: severity, category and the opt-in log file edit an
// in-memory DRAFT; Apply hands the draft to the host's callback and a refusal
// keeps the draft with the reason shown verbatim; Cancel restores the copy
// last opened or applied. The fixed file policy - 64 MiB cap, one backup - is
// stated visibly; nothing here opens a file, writes a byte or adds a sink.
class LoggingSettingsPage final : public QWidget
{
public:
    explicit LoggingSettingsPage(std::function<SettingsResult(const LoggingSettingsDraft&)> apply, QWidget* parent = nullptr);

    // Reset the draft from a copied snapshot: its settings, and its
    // can_apply/apply_reason gate for the Apply button.
    void open_draft(const LoggingPanelSnapshot& snapshot);
    // Live gate refresh while the page stays open: changes ONLY the Apply
    // availability and its reason, never the typed draft.
    void update_apply_state(bool can_apply, std::string_view reason);
    void cancel_draft();
    [[nodiscard]] LoggingSettingsDraft draft() const;

private:
    void load(const LoggingSettingsDraft& settings);
    void apply_draft();
    void refresh_apply();
    void show_error(std::string_view reason);

    std::function<SettingsResult(const LoggingSettingsDraft&)> mApply;
    LoggingSettingsDraft mOpened{};
    bool mCanApply{};
    std::string mApplyReason{};

    QComboBox* mLevel{};
    QComboBox* mCategory{};
    QCheckBox* mFileEnabled{};
    QLineEdit* mPath{};
    QLabel* mCapNote{};
    QLabel* mApplyReasonLabel{};
    QLabel* mError{};
    QPushButton* mApplyButton{};
    QPushButton* mCancelButton{};
};

} // namespace modem_app::terminal
