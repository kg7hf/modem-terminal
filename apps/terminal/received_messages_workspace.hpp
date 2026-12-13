/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "received_message_history.hpp"

#include <QWidget>

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

namespace modem_app::terminal
{

// Read-only searchable received messages, built for the narrow detail pane:
// a compact list of messages with a plain-text full-message viewer beneath it
// carrying the true origin, destination, time or sample offset, source and
// validity - partial and invalid are said, never hidden. Search (station or
// message, case-insensitive) and the All/Live/Replay source filter are
// DISPLAY state only; selection is held by the stable message key, a refresh
// never loses the search or silently selects another message, and a filtered
// or vanished selection clears. No send, reply, copy, contact, transmit,
// export or gear - this widget only shows what was heard.
class ReceivedMessagesWorkspace final : public QWidget
{
public:
    explicit ReceivedMessagesWorkspace(QWidget* parent = nullptr);

    void apply_snapshot(ReceivedMessageHistorySnapshot const& snapshot);

    // Session-only unread: a message never seen this session is unread until
    // the operator explicitly selects it or presses Mark all read. The SEEN
    // set is separate from the unread set, so a snapshot refresh never
    // clears unread and never re-marks a read message; a key evicted with
    // the bounded history leaves both sets. Nothing persists across runs.
    [[nodiscard]] std::size_t unread_count() const noexcept;
    // Fires with the new count whenever it CHANGES - a new arrival, an
    // explicit selection, Mark all read - and once on registration, so a
    // host badge is right immediately, never only on the next snapshot.
    void set_unread_listener(std::function<void(std::size_t)> listener);

private:
    void rebuild();
    void selection_changed();
    void mark_read(const ReceivedMessageKey& key);
    void mark_all_read();
    [[nodiscard]] bool is_unread(const ReceivedMessageKey& key) const;
    void refresh_row_markers();
    void unread_changed();
    [[nodiscard]] const ReceivedMessageRow* selected_row() const;

    ReceivedMessageHistorySnapshot mSnapshot{}; // an owned copy
    std::vector<std::size_t> mVisible{};        // snapshot indices behind the list rows
    std::optional<ReceivedMessageKey> mSelectedKey{};
    std::vector<ReceivedMessageKey> mSeen{};   // sorted; every key this session, read or not
    std::vector<ReceivedMessageKey> mUnread{}; // sorted subset of mSeen: never explicitly read
    std::function<void(std::size_t)> mUnreadListener{};
    // Selection restored or cleared by a rebuild is PROGRAMMATIC and never
    // reads a message; only the operator's own selection does.
    bool mRestoring{};

    QLineEdit* mSearch{};
    QComboBox* mSourceFilter{};
    QPushButton* mMarkAllRead{};
    QListWidget* mList{};
    QLabel* mEmpty{};
    QPlainTextEdit* mText{};
    QLabel* mMeta{};
    QLabel* mOmitted{};
};

} // namespace modem_app::terminal
