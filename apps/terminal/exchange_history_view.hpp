/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_exchange_history.hpp"

#include <QWidget>

#include <optional>

class QLabel;
class QTableWidget;

namespace modem_app::terminal
{

// Directed exchange history, read-only: who called whom, on which event-time
// confirmed frequency, when, how it ended, the event-time local quality and
// the peer's own LQA report when the link carried one. Newest first.
// Restored rows from an earlier run say so, incomplete evidence says so, and
// unknowns are stated rather than invented. Display only: nothing here can
// call, re-send, report or touch the protocol, and selection survives a
// refresh by exchange identity, never by row position.
class ExchangeHistoryView final : public QWidget
{
public:
    explicit ExchangeHistoryView(QWidget* parent = nullptr);

    void apply_snapshot(const ExchangeHistorySnapshot& snapshot);

private:
    struct SelectedExchange
    {
        std::uint64_t exchange_id{};
        bool restored{};
        friend bool operator==(const SelectedExchange&, const SelectedExchange&) = default;
    };

    void selection_changed();

    ExchangeHistorySnapshot mSnapshot{}; // an owned copy, newest first
    std::optional<SelectedExchange> mSelected{};

    QLabel* mNote{};
    QTableWidget* mTable{};
    QLabel* mEmpty{};
    QLabel* mCounts{};
};

} // namespace modem_app::terminal
