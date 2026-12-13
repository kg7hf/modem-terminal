/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "local_lqa_history.hpp"

#include <QWidget>

#include <optional>

class QLabel;
class QTableWidget;

namespace modem_app::terminal
{

// Local receive quality, read-only: what OUR receiver measured per heard
// station and confirmed channel - the local vote metric, words measured,
// reception count and the last observation time, newest first. This is not
// the peer's reported LQA (that stays separate), there is no SINAD or SNR
// measurement to show, unknowns are stated rather than invented, and there
// are no ranking or transmit actions. Sol embeds this in the Link quality
// area; it brings no tab or gear of its own. Selection survives a snapshot
// refresh by station + frequency, never by row position.
class LocalLqaWorkspace final : public QWidget
{
public:
    explicit LocalLqaWorkspace(QWidget* parent = nullptr);

    void apply_snapshot(const LocalLqaHistorySnapshot& snapshot);

private:
    void selection_changed();

    LocalLqaHistorySnapshot mSnapshot{}; // an owned copy, newest first
    std::optional<LocalLqaKey> mSelectedKey{};

    QLabel* mHeading{};
    QLabel* mNote{};
    QTableWidget* mTable{};
    QLabel* mEmpty{};
    QLabel* mCounts{};
};

} // namespace modem_app::terminal
