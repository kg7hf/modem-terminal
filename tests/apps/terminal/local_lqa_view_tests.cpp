/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// F32 focused Qt checks: the local receive quality table renders real copied
// values newest first, states unknowns instead of inventing quality, keeps
// the selection by station + frequency across a refresh, and says its empty
// state and counters honestly. Read-only: no actions exist to test.
#include "local_lqa_workspace.hpp"

#include <QApplication>
#include <QLabel>
#include <QTableWidget>
#include <QTimer>

#include <cstdio>
#include <cstring>
#include <memory>

namespace
{

using modem_app::terminal::LocalLqaEntry;
using modem_app::terminal::LocalLqaHistorySnapshot;
using modem_app::terminal::LocalLqaKey;
using modem_app::terminal::LocalLqaWorkspace;

int fail(const char* message)
{
    std::fprintf(stderr, "FAIL: %s\n", message);
    return 1;
}

[[nodiscard]] LocalLqaEntry entry(const char* peer, std::uint64_t hz, std::size_t votes, std::size_t words, std::uint64_t receptions, std::int64_t utc_ms)
{
    LocalLqaEntry made{};
    std::snprintf(made.key.peer.data(), made.key.peer.size(), "%s", peer);
    made.key.frequency_hz = hz;
    made.mean_vote_disagreements = votes;
    made.word_count = words;
    made.reception_count = receptions;
    made.last_observed_utc_ms = utc_ms;
    return made;
}

int check_view()
{
    LocalLqaWorkspace view{};
    auto* heading = view.findChild<QLabel*>(QStringLiteral("localLqaHeading"));
    auto* note = view.findChild<QLabel*>(QStringLiteral("localLqaNote"));
    auto* table = view.findChild<QTableWidget*>(QStringLiteral("localLqaTable"));
    auto* empty = view.findChild<QLabel*>(QStringLiteral("localLqaEmpty"));
    auto* counts = view.findChild<QLabel*>(QStringLiteral("localLqaCounts"));
    if (!heading || !note || !table || !empty || !counts)
    {
        return fail("Local LQA widgets were not found by object name.");
    }
    if (heading->text() != QStringLiteral("Local receive quality") || !note->text().contains(QStringLiteral("Peer-reported LQA is separate")) ||
        !note->text().contains(QStringLiteral("estimated SNR in the ALE tone bands")))
    {
        return fail("The heading or the honesty note is wrong.");
    }
    if (!empty->isVisibleTo(&view))
    {
        return fail("The empty state did not show before any measurement.");
    }

    // Real copied values render newest first; the caller's snapshot dies
    // before the assertions.
    {
        auto snapshot = std::make_unique<LocalLqaHistorySnapshot>();
        auto measured = entry("BRAVO", 7'102'000U, 4U, 96U, 3U, 1'795'000'000'000LL);
        measured.estimated_snr = ::modem_app::AleEstimatedSnr{-3.2, 86U, 32U};
        snapshot->entries.push_back(measured);
        snapshot->entries.push_back(entry("NORTH", 7'185'500U, 0U, 0U, 1U, 1'795'000'600'000LL)); // heard, never measured
        snapshot->evictions = 2U;
        snapshot->rejected = 5U;
        view.apply_snapshot(*snapshot);
    }
    if (table->rowCount() != 2 || table->item(0, 0)->text() != QStringLiteral("NORTH") || table->item(1, 0)->text() != QStringLiteral("BRAVO"))
    {
        return fail("Entries did not render newest first.");
    }
    if (table->item(1, 1)->text() != QStringLiteral("7.1020") || table->item(1, 2)->text() != QStringLiteral("4/48") || table->item(1, 3)->text() != QStringLiteral("96") ||
        table->item(1, 4)->text() != QStringLiteral("3"))
    {
        return fail("The measured row did not carry the real copied values.");
    }
    if (table->item(0, 2)->text() != QStringLiteral("not measured") || table->item(0, 6)->text() != QStringLiteral("unavailable") ||
        table->item(1, 6)->text() != QStringLiteral("-3"))
    {
        return fail("Expected a signed estimated SNR only for the measured entry.");
    }
    if (!table->item(1, 5)->text().startsWith(QStringLiteral("2026-")))
    {
        return fail("The last-observed column is not a UTC timestamp.");
    }
    if (empty->isVisibleTo(&view) || counts->text() != QStringLiteral("Evicted: 2 · Rejected: 5"))
    {
        return fail("The empty state or the counters were not honest.");
    }

    // The selection follows station + frequency across a reordered refresh.
    table->setCurrentCell(1, 0); // BRAVO @ 7.1020
    LocalLqaHistorySnapshot refreshed{};
    refreshed.entries.push_back(entry("MIKE", 10'145'000U, 9U, 24U, 1U, 1'795'000'900'000LL));
    refreshed.entries.push_back(entry("BRAVO", 7'102'000U, 3U, 144U, 4U, 1'795'000'700'000LL));
    view.apply_snapshot(refreshed);
    if (table->currentRow() != 1 || table->item(table->currentRow(), 0)->text() != QStringLiteral("BRAVO") || table->item(1, 2)->text() != QStringLiteral("3/48"))
    {
        return fail("The refresh did not preserve the selection by station and frequency.");
    }

    // A vanished key clears the selection honestly; emptying says so.
    LocalLqaHistorySnapshot gone{};
    gone.entries.push_back(entry("MIKE", 10'145'000U, 9U, 24U, 1U, 1'795'000'900'000LL));
    view.apply_snapshot(gone);
    if (table->currentRow() >= 0)
    {
        return fail("A vanished key kept a stale selection.");
    }
    view.apply_snapshot(LocalLqaHistorySnapshot{});
    if (table->rowCount() != 0 || !empty->isVisibleTo(&view) || counts->text() != QStringLiteral("Evicted: 0 · Rejected: 0"))
    {
        return fail("Emptying did not restore the honest empty state.");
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
                           app.exit(result);
                       });
    static_cast<void>(app.exec());
    return result;
}
