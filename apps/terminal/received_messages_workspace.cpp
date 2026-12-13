/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "received_messages_workspace.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QString>
#include <QTimeZone>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>

namespace modem_app::terminal
{
namespace
{

enum class SourceChoice : int
{
    all = 0,
    live = 1,
    replay = 2
};

[[nodiscard]] QString plain(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

// A strict order over the complete message identity, so the session's seen
// and unread sets stay sorted for binary-search membership while the bounded
// history refreshes.
[[nodiscard]] bool key_less(const ReceivedMessageKey& left, const ReceivedMessageKey& right) noexcept
{
    return std::tuple{left.session.session, left.session.generation, left.sequence, left.command_index} <
           std::tuple{right.session.session, right.session.generation, right.sequence, right.command_index};
}

// One compact list line for the narrow pane: an unread mark, who, a validity
// mark when the message cannot be trusted whole, and when (UTC or a sample
// offset).
[[nodiscard]] QString row_line(const ReceivedMessageRow& row, bool unread)
{
    QString line = unread ? QStringLiteral("● ") : QString{};
    line += plain(row.origin);
    if (row.group_call)
    {
        line += QStringLiteral(" → (group)");
    }
    else
    {
        line += QStringLiteral(" → ") + plain(row.destination);
    }
    if (!row.command_valid || !row.frame_complete || !row.origin_complete || !row.destination_complete)
    {
        line += QStringLiteral(" ⚠");
    }
    if (row.observed_utc_unix_milliseconds)
    {
        line += QStringLiteral(" · ") + QDateTime::fromMSecsSinceEpoch(*row.observed_utc_unix_milliseconds, QTimeZone{0}).toString(QStringLiteral("HH:mm:ss"));
        if (row.utc_basis == AleRxUtcBasis::pc_receipt)
        {
            line += QStringLiteral(" (PC)");
        }
    }
    return line;
}

} // namespace

ReceivedMessagesWorkspace::ReceivedMessagesWorkspace(QWidget* parent) : QWidget(parent)
{
    // Scoped light palette matching the operator's own tables; this widget
    // and its children only, never a global stylesheet. Without it the
    // list/edit/combo/text fields inherit the application's dark base
    // inside the light operator composition.
    setStyleSheet(QStringLiteral("QLineEdit#receivedSearch, QComboBox#receivedSourceFilter, QListWidget#receivedList, QPlainTextEdit#receivedText {"
                                 "  background-color: #ffffff; color: #142b40; border: 1px solid #d4dee7;"
                                 "  selection-background-color: #e0f1ee; selection-color: #005952; }"
                                 "QPushButton#receivedMarkAllRead { background-color: #ffffff; color: #142b40; border: 1px solid #d4dee7; padding: 2px 8px; }"
                                 "QPushButton#receivedMarkAllRead:disabled { color: #8aa0b0; }"
                                 "QListWidget#receivedList::item:selected { background-color: #e0f1ee; color: #005952; }"
                                 "QComboBox#receivedSourceFilter QAbstractItemView { background-color: #ffffff; color: #142b40;"
                                 "  selection-background-color: #e0f1ee; selection-color: #005952; }"
                                 "QLabel { color: #142b40; }"));

    auto* column = new QVBoxLayout(this);
    column->setSpacing(4);

    auto* controls = new QHBoxLayout;
    mSearch = new QLineEdit(this);
    mSearch->setObjectName(QStringLiteral("receivedSearch"));
    mSearch->setPlaceholderText(QStringLiteral("Search station or message"));
    controls->addWidget(mSearch, 1);
    mSourceFilter = new QComboBox(this);
    mSourceFilter->setObjectName(QStringLiteral("receivedSourceFilter"));
    mSourceFilter->addItem(QStringLiteral("All"));
    mSourceFilter->addItem(QStringLiteral("Live"));
    mSourceFilter->addItem(QStringLiteral("Replay"));
    controls->addWidget(mSourceFilter);
    mMarkAllRead = new QPushButton(QStringLiteral("Mark all read"), this);
    mMarkAllRead->setObjectName(QStringLiteral("receivedMarkAllRead"));
    mMarkAllRead->setEnabled(false);
    controls->addWidget(mMarkAllRead);
    column->addLayout(controls);
    connect(mSearch, &QLineEdit::textChanged, this, [this](const QString&) { rebuild(); });
    connect(mSourceFilter, &QComboBox::currentIndexChanged, this, [this](int) { rebuild(); });
    connect(mMarkAllRead, &QPushButton::clicked, this, [this] { mark_all_read(); });

    mList = new QListWidget(this);
    mList->setObjectName(QStringLiteral("receivedList"));
    // Compact heights: in the narrow detail pane the list must never crowd
    // the selected message and its metadata below the fold.
    mList->setMaximumHeight(120);
    mList->setMinimumHeight(48);
    column->addWidget(mList);
    connect(mList, &QListWidget::currentRowChanged, this, [this](int) { selection_changed(); });
    // A click on the ALREADY selected row fires no currentRowChanged; it is
    // still the operator's explicit act and reads the message.
    connect(mList, &QListWidget::itemClicked, this, [this](QListWidgetItem*) { selection_changed(); });

    mEmpty = new QLabel(QStringLiteral("No received messages."), this);
    mEmpty->setObjectName(QStringLiteral("receivedEmpty"));
    mEmpty->setTextFormat(Qt::PlainText);
    column->addWidget(mEmpty);

    // The full message, exactly as decoded, as PLAIN TEXT - never markup.
    mText = new QPlainTextEdit(this);
    mText->setObjectName(QStringLiteral("receivedText"));
    mText->setReadOnly(true);
    mText->setMaximumHeight(96);
    mText->setMinimumHeight(48);
    column->addWidget(mText, 1);

    mMeta = new QLabel(this);
    mMeta->setObjectName(QStringLiteral("receivedMeta"));
    mMeta->setTextFormat(Qt::PlainText);
    mMeta->setWordWrap(true);
    column->addWidget(mMeta);

    mOmitted = new QLabel(this);
    mOmitted->setObjectName(QStringLiteral("receivedOmitted"));
    mOmitted->setTextFormat(Qt::PlainText);
    mOmitted->setVisible(false);
    column->addWidget(mOmitted);
    // Any surplus height stays below the metadata, so the search, list,
    // message and key facts always sit together at the top of the pane.
    column->addStretch(1);
}

void ReceivedMessagesWorkspace::apply_snapshot(ReceivedMessageHistorySnapshot const& snapshot)
{
    mSnapshot = snapshot; // an owned copy: the caller's snapshot may die now
    const auto unread_before = mUnread.size();
    // Retention follows the bounded history: a key that left it leaves both
    // sets with it (an evicted sequence never returns, so forgetting it can
    // never re-mark anything).
    std::vector<ReceivedMessageKey> present{};
    present.reserve(mSnapshot.rows.size());
    for (const auto& row : mSnapshot.rows)
    {
        present.push_back(row.key);
    }
    std::ranges::sort(present, key_less);
    const auto evicted = [&present](const ReceivedMessageKey& key) { return !std::ranges::binary_search(present, key, key_less); };
    std::erase_if(mSeen, evicted);
    std::erase_if(mUnread, evicted);
    // A key never seen this session is NEW: unread until explicitly read. A
    // key already seen keeps its state, so a refresh never clears unread and
    // never re-marks a read message.
    for (const auto& key : present)
    {
        if (!std::ranges::binary_search(mSeen, key, key_less))
        {
            mSeen.insert(std::ranges::upper_bound(mSeen, key, key_less), key);
            mUnread.insert(std::ranges::upper_bound(mUnread, key, key_less), key);
        }
    }
    mOmitted->setText(QStringLiteral("Older observations omitted: %1").arg(mSnapshot.omitted_observations));
    mOmitted->setVisible(mSnapshot.omitted_observations != 0U);
    rebuild();
    if (mUnread.size() != unread_before)
    {
        unread_changed();
    }
}

std::size_t ReceivedMessagesWorkspace::unread_count() const noexcept
{
    return mUnread.size();
}

void ReceivedMessagesWorkspace::set_unread_listener(std::function<void(std::size_t)> listener)
{
    mUnreadListener = std::move(listener);
    unread_changed(); // the badge is right from registration on
}

bool ReceivedMessagesWorkspace::is_unread(const ReceivedMessageKey& key) const
{
    return std::ranges::binary_search(mUnread, key, key_less);
}

void ReceivedMessagesWorkspace::mark_read(const ReceivedMessageKey& key)
{
    const auto found = std::ranges::lower_bound(mUnread, key, key_less);
    if (found == mUnread.end() || !(*found == key))
    {
        return;
    }
    mUnread.erase(found);
    refresh_row_markers();
    unread_changed();
}

void ReceivedMessagesWorkspace::mark_all_read()
{
    if (mUnread.empty())
    {
        return;
    }
    mUnread.clear();
    refresh_row_markers();
    unread_changed();
}

void ReceivedMessagesWorkspace::refresh_row_markers()
{
    for (std::size_t visible = 0U; visible < mVisible.size(); ++visible)
    {
        const auto& row = mSnapshot.rows[mVisible[visible]];
        mList->item(static_cast<int>(visible))->setText(row_line(row, is_unread(row.key)));
    }
}

void ReceivedMessagesWorkspace::unread_changed()
{
    mMarkAllRead->setEnabled(!mUnread.empty());
    if (mUnreadListener)
    {
        mUnreadListener(mUnread.size());
    }
}

void ReceivedMessagesWorkspace::rebuild()
{
    // Search and the source filter are display-only; the snapshot stays whole
    // and the selection is held by the stable key, never a row position.
    const auto needle = mSearch->text();
    const auto source = static_cast<SourceChoice>(mSourceFilter->currentIndex());
    const auto keep = mSelectedKey;
    mRestoring = true; // a restored or cleared selection reads nothing
    mVisible.clear();
    mList->clear();
    int restore = -1;
    for (std::size_t index = 0U; index < mSnapshot.rows.size(); ++index)
    {
        const auto& row = mSnapshot.rows[index];
        const bool source_matches =
            source == SourceChoice::all || (source == SourceChoice::live && row.source_kind == AudioSourceKind::device) || (source == SourceChoice::replay && row.source_kind == AudioSourceKind::file);
        const bool text_matches = needle.isEmpty() || plain(row.origin).contains(needle, Qt::CaseInsensitive) || plain(row.destination).contains(needle, Qt::CaseInsensitive) ||
                                  plain(row.text).contains(needle, Qt::CaseInsensitive);
        if (!source_matches || !text_matches)
        {
            continue;
        }
        if (keep && row.key == *keep)
        {
            restore = static_cast<int>(mVisible.size());
        }
        mVisible.push_back(index);
        mList->addItem(row_line(row, is_unread(row.key)));
    }
    mEmpty->setVisible(mVisible.empty());
    if (restore >= 0)
    {
        mList->setCurrentRow(restore);
    }
    else
    {
        // A filtered-out or vanished selection CLEARS; nothing else is
        // silently selected in its place.
        mSelectedKey.reset();
        mList->setCurrentRow(-1);
    }
    selection_changed();
    mRestoring = false;
}

void ReceivedMessagesWorkspace::selection_changed()
{
    const auto row_index = mList->currentRow();
    if (row_index >= 0 && static_cast<std::size_t>(row_index) < mVisible.size())
    {
        mSelectedKey = mSnapshot.rows[mVisible[static_cast<std::size_t>(row_index)]].key;
    }
    else
    {
        mSelectedKey.reset();
    }

    // Only the operator's EXPLICIT selection reads a message; a selection a
    // rebuild restored (or cleared) is programmatic and marks nothing.
    if (!mRestoring && mSelectedKey && is_unread(*mSelectedKey))
    {
        mark_read(*mSelectedKey);
    }

    const auto* row = selected_row();
    if (row == nullptr)
    {
        mText->clear();
        mMeta->clear();
        return;
    }
    mText->setPlainText(plain(row->text));
    QString meta = QStringLiteral("From %1%2").arg(plain(row->origin), row->origin_complete ? QString{} : QStringLiteral(" (incomplete)"));
    // The copied destination is always shown; group and incomplete are marks
    // beside it, never a replacement for data the DTO carries.
    const auto destination = plain(row->destination);
    meta += QStringLiteral(" to %1").arg(destination.isEmpty() ? QStringLiteral("(no address copied)") : destination);
    if (row->group_call)
    {
        meta += QStringLiteral(" (group)");
    }
    if (!row->destination_complete)
    {
        meta += QStringLiteral(" (incomplete)");
    }
    meta += row->source_kind == AudioSourceKind::device ? QStringLiteral(" · live") : QStringLiteral(" · replay");
    if (row->observed_utc_unix_milliseconds)
    {
        meta += QStringLiteral(" · ") + QDateTime::fromMSecsSinceEpoch(*row->observed_utc_unix_milliseconds, QTimeZone{0}).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'"));
        if (row->utc_basis == AleRxUtcBasis::pc_receipt)
        {
            meta += QStringLiteral(" (PC receipt)");
        }
    }
    else
    {
        meta += QStringLiteral(" · sample offset %1").arg(row->sample_index);
    }
    if (row->confirmed_frequency_hz)
    {
        meta += QStringLiteral(" · %1 MHz").arg(QString::number(static_cast<double>(*row->confirmed_frequency_hz) / 1'000'000.0, 'f', 4));
    }
    if (!row->command_valid)
    {
        // The producer's valid flag folds frame completeness, element
        // completeness and the AMD text rule into one judgment, so no single
        // cause can honestly be named here.
        meta += QStringLiteral("\nDecoded message validity not confirmed; shown exactly as decoded.");
    }
    if (!row->frame_complete)
    {
        meta += QStringLiteral("\nFrame PARTIAL: the reception did not complete.");
    }
    mMeta->setText(meta);
}

const ReceivedMessageRow* ReceivedMessagesWorkspace::selected_row() const
{
    if (!mSelectedKey)
    {
        return nullptr;
    }
    for (const auto& row : mSnapshot.rows)
    {
        if (row.key == *mSelectedKey)
        {
            return &row;
        }
    }
    return nullptr;
}

} // namespace modem_app::terminal
