/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "reporting_panel_contract.hpp"

#include <QWidget>

#include <cstdint>
#include <optional>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;

namespace modem_app::terminal
{

// The HFLINK Reporting tab shows the host's recent reports and transport
// status, keeps selection by report id, and dispatches typed commands for
// manual sending, the remembered automatic preference, and session Stop.
class ReportingWorkspace final : public QWidget
{
public:
    explicit ReportingWorkspace(ReportingPanelCommands& commands, QWidget* parent = nullptr);

    void apply_snapshot(const ReportingPanelSnapshot& snapshot);

private:
    void rebuild();
    void selection_changed();
    void refresh_controls();
    [[nodiscard]] const ReportRow* selected_row() const;

    ReportingPanelCommands& mCommands;
    ReportingPanelSnapshot mSnapshot{};
    std::optional<std::uint64_t> mSelectedId{};

    QTableWidget* mTable{};
    QPlainTextEdit* mPreview{};
    QLabel* mProvenance{};
    QLabel* mRowState{};
    QLabel* mCounters{};
    QLabel* mTransport{};
    QLabel* mStatus{};
    QLabel* mError{};
    QLabel* mSendReason{};
    QCheckBox* mAutomaticSend{};
    QPushButton* mSendSelected{};
    QPushButton* mDisable{};
};

} // namespace modem_app::terminal
