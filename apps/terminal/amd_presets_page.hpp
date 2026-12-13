/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "operator_contract.hpp"

#include "shared/station/amd_presets.hpp"

#include <QWidget>

#include <functional>
#include <string_view>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace modem_app::terminal
{

// The AMD preset editor for the framework's single Settings tree, following
// the existing Apply/Cancel draft pages. Everything is an in-memory draft:
// Apply hands the whole list to the host callback and shows its reason on
// refusal (the draft is kept), Cancel restores the list last opened or
// applied. The page never sends a message, starts a call or touches TX
// authority; it only edits the named texts the composer can insert later.
// Children are Qt parent owned.
class AmdPresetsPage final : public QWidget
{
public:
    explicit AmdPresetsPage(std::function<SettingsResult(const AmdPresets&)> apply, QWidget* parent = nullptr);

    // Loads the stored presets into the draft; a non-empty warning (for
    // example a preserved malformed file) is shown until the next open.
    void open_draft(const AmdPresets& presets, std::string_view warning = {});
    // Discards edits and restores the presets last opened or applied.
    void cancel_draft();

private:
    void load(const AmdPresets& presets);
    void select_row(int row);
    void add_preset();
    void remove_preset();
    void edit_selected();
    void apply_draft();
    void update_actions();

    std::function<SettingsResult(const AmdPresets&)> mApply;
    AmdPresets mApplied{};
    AmdPresets mDraft{};
    bool mLoading{};

    QListWidget* mList{};
    QLineEdit* mName{};
    QLineEdit* mText{};
    QPushButton* mAdd{};
    QPushButton* mRemove{};
    QLabel* mWarning{};
    QLabel* mFeedback{};
    QPushButton* mApplyButton{};
};

} // namespace modem_app::terminal
