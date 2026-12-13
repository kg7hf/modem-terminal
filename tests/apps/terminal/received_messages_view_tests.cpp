/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// F53 focused Qt checks: search and source filtering are display-only, the
// selection is held by the stable key, a refresh keeps the search and never
// selects another message, a filtered-out or vanished selection clears the
// detail fully, invalid and partial are said as DECODED validity (never
// delivery), AMD spaces survive the plain-text detail, and time or frequency
// render only copied data - no wall clock, no radio fallback.
#include "received_messages_workspace.hpp"

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>

#include <cstddef>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{

using modem_app::terminal::AudioSourceKind;
using modem_app::terminal::ReceivedMessageHistorySnapshot;
using modem_app::terminal::ReceivedMessageRow;
using modem_app::terminal::ReceivedMessagesWorkspace;

int fail(const char* message)
{
    std::fprintf(stderr, "FAIL: %s\n", message);
    return 1;
}

[[nodiscard]] ReceivedMessageRow row(std::uint64_t sequence, AudioSourceKind source, const char* origin, const char* destination, const char* text)
{
    ReceivedMessageRow made{};
    made.key.session = {7U, 2U};
    made.key.sequence = sequence;
    made.key.command_index = 0U;
    made.source_kind = source;
    made.sample_index = sequence * 48'000U;
    made.origin = origin;
    made.destination = destination;
    made.text = text;
    made.origin_complete = true;
    made.destination_complete = true;
    made.command_valid = true;
    made.frame_complete = true;
    return made;
}

int check_view()
{
    ReceivedMessagesWorkspace view{};
    auto* search = view.findChild<QLineEdit*>(QStringLiteral("receivedSearch"));
    auto* source = view.findChild<QComboBox*>(QStringLiteral("receivedSourceFilter"));
    auto* list = view.findChild<QListWidget*>(QStringLiteral("receivedList"));
    auto* empty = view.findChild<QLabel*>(QStringLiteral("receivedEmpty"));
    auto* text = view.findChild<QPlainTextEdit*>(QStringLiteral("receivedText"));
    auto* meta = view.findChild<QLabel*>(QStringLiteral("receivedMeta"));
    auto* omitted = view.findChild<QLabel*>(QStringLiteral("receivedOmitted"));
    if (!search || !source || !list || !empty || !text || !meta || !omitted)
    {
        return fail("Received-messages widgets were not found by object name.");
    }
    if (!empty->isVisibleTo(&view) || omitted->isVisibleTo(&view))
    {
        return fail("The initial empty state or the omitted line was wrong.");
    }

    // Three real copies: a good live message with UTC and frequency, a replay
    // message whose text FAILED decode validity and keeps its AMD spaces, and
    // a partial live group call with no UTC - only a sample offset.
    {
        auto snapshot = std::make_unique<ReceivedMessageHistorySnapshot>();
        auto good = row(1U, AudioSourceKind::device, "BRAVO", "NORTH", "MEET 7102 AT 0400 ");
        good.observed_utc_unix_milliseconds = 1'795'000'000'000LL;
        good.confirmed_frequency_hz = 7'102'000U;
        auto invalid = row(2U, AudioSourceKind::file, "KILO", "NORTH", "bad<b>&text</b>  ");
        invalid.command_valid = false;
        auto partial = row(3U, AudioSourceKind::device, "LIMA", "NET7", "CQ CQ");
        partial.group_call = true;
        partial.destination_complete = false;
        partial.frame_complete = false;
        partial.command_valid = false; // a legal text captured partway is unconfirmed too
        snapshot->rows = {good, invalid, partial};
        snapshot->omitted_observations = 9U;
        view.apply_snapshot(*snapshot);
    }
    if (list->count() != 3 || empty->isVisibleTo(&view) || !omitted->isVisibleTo(&view) || !omitted->text().contains(QStringLiteral("observations omitted: 9")))
    {
        return fail("Rows or the omitted-observations count did not render.");
    }

    // The good message: exact text WITH its trailing AMD space, copied UTC
    // and frequency - never a wall clock.
    list->setCurrentRow(0);
    if (text->toPlainText() != QStringLiteral("MEET 7102 AT 0400 ") || !meta->text().contains(QStringLiteral("From BRAVO to NORTH")) || !meta->text().contains(QStringLiteral("live")) ||
        !meta->text().contains(QStringLiteral("2026-")) || !meta->text().contains(QStringLiteral("7.1020 MHz")))
    {
        return fail("The good message's copied detail did not render exactly.");
    }

    // The invalid message: verbatim plain text (markup inert, spaces kept),
    // flagged as UNCONFIRMED decoded validity - no invented cause, nothing
    // about delivery or reading.
    list->setCurrentRow(1);
    if (text->toPlainText() != QStringLiteral("bad<b>&text</b>  ") || !meta->text().contains(QStringLiteral("validity not confirmed")) || !meta->text().contains(QStringLiteral("decoded")) ||
        meta->text().contains(QStringLiteral("deliver")) || meta->text().contains(QStringLiteral("read")))
    {
        return fail("Invalid text was trimmed, rendered rich, or claimed delivery semantics.");
    }

    // The partial group call (its legal text captured partway, so its valid
    // flag is false too): the COPIED destination stays beside the group and
    // incomplete marks, offset instead of a clock, no invented text-rule
    // diagnosis.
    list->setCurrentRow(2);
    if (!meta->text().contains(QStringLiteral("to NET7 (group) (incomplete)")) || !meta->text().contains(QStringLiteral("PARTIAL")) || !meta->text().contains(QStringLiteral("sample offset 144000")) ||
        !meta->text().contains(QStringLiteral("validity not confirmed")) || meta->text().contains(QStringLiteral("failed the AMD rules")))
    {
        return fail("The partial group call did not state its truth.");
    }

    // Search matches station or message, case-insensitively, display only.
    search->setText(QStringLiteral("meet"));
    if (list->count() != 1)
    {
        return fail("The message search did not filter case-insensitively.");
    }
    search->setText(QStringLiteral("kilo"));
    if (list->count() != 1)
    {
        return fail("The station search did not filter case-insensitively.");
    }
    search->clear();
    source->setCurrentIndex(1); // Live
    if (list->count() != 2)
    {
        return fail("The Live source filter did not hide replay rows.");
    }
    source->setCurrentIndex(0);

    // Selection by stable key across a reordered refresh, search untouched.
    list->setCurrentRow(1);               // KILO (sequence 2)
    search->setText(QStringLiteral("o")); // matches KILO and the NORTH rows, stays set
    {
        ReceivedMessageHistorySnapshot reordered{};
        auto partial = row(3U, AudioSourceKind::device, "LIMA", "", "CQ CQ");
        partial.group_call = true;
        partial.destination_complete = false;
        partial.frame_complete = false;
        auto invalid = row(2U, AudioSourceKind::file, "KILO", "NORTH", "bad<b>&text</b>  ");
        invalid.command_valid = false;
        reordered.rows = {partial, invalid, row(4U, AudioSourceKind::device, "MIKE", "NORTH", "QSL")};
        view.apply_snapshot(reordered);
    }
    // KILO moved to visible row 0 (LIMA no longer matches "o"): the key is
    // followed to its NEW position, never the old row index.
    if (search->text() != QStringLiteral("o") || list->currentRow() != 0 || text->toPlainText() != QStringLiteral("bad<b>&text</b>  "))
    {
        return fail("The refresh lost the search or the keyed selection.");
    }

    // Filtering the selection out clears the detail FULLY - no fallback to
    // the same row index, nothing silently selected.
    search->setText(QStringLiteral("mike"));
    if (list->count() != 1 || list->currentRow() >= 0 || !text->toPlainText().isEmpty() || !meta->text().isEmpty())
    {
        return fail("A filtered-out selection left detail or fell back by index.");
    }

    // A vanished key on a fresh snapshot clears likewise.
    search->clear();
    list->setCurrentRow(2); // MIKE (sequence 4)
    ReceivedMessageHistorySnapshot gone{};
    auto unaddressed = row(5U, AudioSourceKind::device, "OSCAR", "", "73");
    unaddressed.group_call = true;
    gone.rows = {unaddressed};
    view.apply_snapshot(gone);
    if (list->currentRow() >= 0 || !text->toPlainText().isEmpty() || !meta->text().isEmpty() || omitted->isVisibleTo(&view))
    {
        return fail("A vanished selection kept stale detail or a stale omitted line.");
    }

    // A group call whose copied destination is empty says so sensibly.
    list->setCurrentRow(0);
    if (!meta->text().contains(QStringLiteral("to (no address copied) (group)")))
    {
        return fail("An unaddressed group call did not state its empty destination.");
    }
    return 0;
}

// V1 session-only unread: a never-seen message is unread until explicitly
// selected or Mark all read; a refresh never clears unread AND never
// re-marks a read message (the seen set is separate); eviction with the
// bounded history drops the key; the listener fires on registration and on
// every change immediately, never only on the next snapshot.
int check_unread()
{
    ReceivedMessagesWorkspace view{};
    auto* list = view.findChild<QListWidget*>(QStringLiteral("receivedList"));
    auto* mark_all = view.findChild<QPushButton*>(QStringLiteral("receivedMarkAllRead"));
    if (!list || !mark_all)
    {
        return fail("The unread widgets were not found by object name.");
    }
    const auto marked = [&list](int index) { return list->item(index)->text().startsWith(QStringLiteral("●")); };

    std::vector<std::size_t> reported{};
    view.set_unread_listener([&reported](std::size_t unread) { reported.push_back(unread); });
    if (reported != std::vector<std::size_t>{0U} || mark_all->isEnabled() || view.unread_count() != 0U)
    {
        return fail("Registration did not report the empty unread state immediately.");
    }

    // Two incoming messages: both unread, marked in their rows, counted.
    ReceivedMessageHistorySnapshot two{};
    two.rows = {row(1U, AudioSourceKind::device, "BRAVO", "NORTH", "FIRST"), row(2U, AudioSourceKind::device, "KILO", "NORTH", "SECOND")};
    view.apply_snapshot(two);
    if (view.unread_count() != 2U || reported.back() != 2U || !mark_all->isEnabled() || !marked(0) || !marked(1))
    {
        return fail("Two new messages were not both unread with marked rows.");
    }

    // Explicitly selecting one reads exactly it, and the count changes
    // IMMEDIATELY - not on the next snapshot.
    list->setCurrentRow(0);
    if (view.unread_count() != 1U || reported.back() != 1U || marked(0) || !marked(1))
    {
        return fail("Explicit selection did not read exactly the selected message.");
    }

    // A refresh of the SAME snapshot keeps the other message unread, never
    // re-marks the read one, and keeps the selection without reading more.
    const auto fired = reported.size();
    view.apply_snapshot(two);
    if (view.unread_count() != 1U || reported.size() != fired || marked(0) || !marked(1) || list->currentRow() != 0)
    {
        return fail("A refresh changed the unread state or re-marked a read message.");
    }

    // A third message arrives: it alone joins the unread set.
    auto three = two;
    three.rows.push_back(row(3U, AudioSourceKind::device, "MIKE", "NORTH", "THIRD"));
    view.apply_snapshot(three);
    if (view.unread_count() != 2U || reported.back() != 2U || marked(0) || !marked(1) || !marked(2))
    {
        return fail("A new arrival disturbed the read state of older messages.");
    }

    // Mark all read clears everything at once, immediately; a refresh after
    // it re-marks nothing.
    mark_all->click();
    if (view.unread_count() != 0U || reported.back() != 0U || mark_all->isEnabled() || marked(0) || marked(1) || marked(2))
    {
        return fail("Mark all read did not clear the unread state immediately.");
    }
    view.apply_snapshot(three);
    if (view.unread_count() != 0U || marked(0) || marked(1) || marked(2))
    {
        return fail("A refresh after Mark all read re-marked read messages.");
    }

    // Eviction: the bounded history dropped the two oldest and a NEW message
    // arrived - only the new one is unread, the evicted keys left the sets.
    ReceivedMessageHistorySnapshot evicted{};
    evicted.rows = {row(3U, AudioSourceKind::device, "MIKE", "NORTH", "THIRD"), row(4U, AudioSourceKind::device, "OSCAR", "NORTH", "FOURTH")};
    view.apply_snapshot(evicted);
    if (view.unread_count() != 1U || reported.back() != 1U || marked(0) || !marked(1))
    {
        return fail("Eviction mis-counted the unread set.");
    }

    // Reading the one unread message empties the set and disables the button.
    list->setCurrentRow(1);
    if (view.unread_count() != 0U || reported.back() != 0U || mark_all->isEnabled() || marked(1))
    {
        return fail("Reading the last unread message did not empty the set.");
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    int result = 1;
    QTimer::singleShot(0,
                       [&app, &result]
                       {
                           result = check_view();
                           if (result == 0)
                           {
                               result = check_unread();
                           }
                           app.exit(result);
                       });
    static_cast<void>(app.exec());
    return result;
}
