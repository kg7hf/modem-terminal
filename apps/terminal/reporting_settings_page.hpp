/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "reporting_panel_contract.hpp"

#include <QWidget>

#include <functional>
#include <string_view>

class QLabel;
class QLineEdit;
class QPushButton;

namespace modem_app::terminal
{

// The Reporting page for the framework's single Settings tree: reporter and
// marker edit an in-memory draft; the endpoint shows READ-ONLY and there is
// no credential field and no invented identity. Apply hands the draft to the
// host's callback and a refusal keeps the draft with the reason verbatim;
// Cancel restores the copy last opened or applied. The posting arm is
// transient host policy: nothing on this page persists or enables it.
class ReportingSettingsPage final : public QWidget
{
public:
    explicit ReportingSettingsPage(std::function<SettingsResult(const ReportingSettingsDraft&)> apply, QWidget* parent = nullptr);

    void open_draft(const ReportingSettingsDraft& saved);
    void cancel_draft();
    [[nodiscard]] ReportingSettingsDraft draft() const;

private:
    void load(const ReportingSettingsDraft& settings);
    void apply_draft();
    void show_error(std::string_view reason);

    std::function<SettingsResult(const ReportingSettingsDraft&)> mApply;
    ReportingSettingsDraft mOpened{};

    QLineEdit* mReporter{};
    QLineEdit* mMarker{};
    QLabel* mEndpoint{};
    QLabel* mError{};
    QPushButton* mApplyButton{};
    QPushButton* mCancelButton{};
};

} // namespace modem_app::terminal
