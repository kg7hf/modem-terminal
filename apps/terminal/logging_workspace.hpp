/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "logging_panel_contract.hpp"

#include <QWidget>

#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QTableWidget;

namespace modem_app::terminal
{

// The Logging tab: a chronological diagnostic table, the host's own counts
// and a truthful file state, all rendered from a COPIED bounded snapshot.
// Pause and the minimum-level filter act on this widget's display alone -
// they never reach a decoder, producer or sink, and the table is rebuilt from
// each snapshot so the widget accumulates nothing of its own (which is also
// why there is no Clear: cleared rows would simply return with the next
// bounded snapshot). Messages render
// as plain text only; nothing is interpreted as HTML or rich text.
class LoggingWorkspace final : public QWidget
{
public:
    explicit LoggingWorkspace(QWidget* parent = nullptr);

    void apply_snapshot(const LoggingPanelSnapshot& snapshot);

private:
    void rebuild();

    LoggingPanelSnapshot mSnapshot{};
    // What the table renders: refreshed from the snapshot only while not
    // paused, so a filter change while paused re-filters the FROZEN rows and
    // never resurrects or replaces them with newer ones.
    std::vector<::modem::common::DiagnosticRecord> mDisplayedRecords{};

    QTableWidget* mTable{};
    QComboBox* mMinimumLevel{};
    QCheckBox* mPause{};
    QLabel* mCounts{};
    QLabel* mFileState{};
};

} // namespace modem_app::terminal
