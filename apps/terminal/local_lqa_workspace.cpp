/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "local_lqa_workspace.hpp"

#include <QDateTime>
#include <QHeaderView>
#include <QLabel>
#include <QString>
#include <QTableWidget>
#include <QTimeZone>
#include <QVBoxLayout>

#include <algorithm>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] QString peer_text(const LocalLqaKey& key)
{
    const auto length = std::ranges::find(key.peer, '\0') - key.peer.begin();
    return QString::fromUtf8(key.peer.data(), static_cast<qsizetype>(length));
}

[[nodiscard]] QTableWidgetItem* plain_item(const QString& text)
{
    auto* item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

} // namespace

LocalLqaWorkspace::LocalLqaWorkspace(QWidget* parent) : QWidget(parent)
{
    auto* column = new QVBoxLayout(this);
    column->setSpacing(4);

    mHeading = new QLabel(QStringLiteral("Local receive quality"), this);
    mHeading->setObjectName(QStringLiteral("localLqaHeading"));
    mHeading->setTextFormat(Qt::PlainText);
    column->addWidget(mHeading);

    mNote = new QLabel(QStringLiteral("Local decoder votes and estimated SNR in the ALE tone bands, per station and channel. Peer-reported LQA is separate."), this);
    mNote->setObjectName(QStringLiteral("localLqaNote"));
    mNote->setTextFormat(Qt::PlainText);
    mNote->setWordWrap(true);
    column->addWidget(mNote);

    mTable = new QTableWidget(this);
    mTable->setObjectName(QStringLiteral("localLqaTable"));
    mTable->setColumnCount(7);
    mTable->setHorizontalHeaderLabels({QStringLiteral("Station"), QStringLiteral("MHz"), QStringLiteral("Local votes"),
                                       QStringLiteral("Words measured"), QStringLiteral("Receptions"), QStringLiteral("Last observed (UTC)"), QStringLiteral("Est. SNR (dB)")});
    mTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mTable->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    mTable->horizontalHeaderItem(2)->setToolTip(QStringLiteral("Mean vote disagreements out of 48; lower is better."));
    mTable->horizontalHeaderItem(6)->setToolTip(QStringLiteral("Estimated SNR in the ALE tone bands. A recent quiet baseline and usable signal measurement are required."));
    mTable->verticalHeader()->setVisible(false);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setSelectionMode(QAbstractItemView::SingleSelection);
    column->addWidget(mTable, 1);
    connect(mTable, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) { selection_changed(); });

    mEmpty = new QLabel(QStringLiteral("No local receive measurements yet."), this);
    mEmpty->setObjectName(QStringLiteral("localLqaEmpty"));
    mEmpty->setTextFormat(Qt::PlainText);
    column->addWidget(mEmpty);

    mCounts = new QLabel(this);
    mCounts->setObjectName(QStringLiteral("localLqaCounts"));
    mCounts->setTextFormat(Qt::PlainText);
    column->addWidget(mCounts);
}

void LocalLqaWorkspace::apply_snapshot(const LocalLqaHistorySnapshot& snapshot)
{
    mSnapshot = snapshot; // an owned copy: the caller's snapshot may die now
    // Newest first is DISPLAY order only; nothing is ranked or scored.
    std::stable_sort(mSnapshot.entries.begin(), mSnapshot.entries.end(), [](const LocalLqaEntry& a, const LocalLqaEntry& b) { return a.last_observed_utc_ms > b.last_observed_utc_ms; });

    const auto keep = mSelectedKey;
    mTable->setRowCount(0);
    int restore = -1;
    for (std::size_t index = 0U; index < mSnapshot.entries.size(); ++index)
    {
        const auto& entry = mSnapshot.entries[index];
        const auto position = static_cast<int>(index);
        mTable->insertRow(position);
        mTable->setItem(position, 0, plain_item(peer_text(entry.key)));
        mTable->setItem(position, 1, plain_item(QString::number(static_cast<double>(entry.key.frequency_hz) / 1'000'000.0, 'f', 4)));
        // An entry without measured words has NO vote figure; honesty over a
        // number that would mean nothing.
        mTable->setItem(position, 2, plain_item(entry.word_count != 0U ? QStringLiteral("%1/48").arg(entry.mean_vote_disagreements) : QStringLiteral("not measured")));
        mTable->setItem(position, 3, plain_item(QString::number(entry.word_count)));
        mTable->setItem(position, 4, plain_item(QString::number(entry.reception_count)));
        auto* observed = plain_item(QDateTime::fromMSecsSinceEpoch(entry.last_observed_utc_ms, QTimeZone{0}).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
        if (entry.last_utc_basis == AleRxUtcBasis::pc_receipt)
        {
            // The PC's clock at receipt, not a time the radio reported.
            observed->setText(observed->text() + QStringLiteral(" (PC receipt)"));
            observed->setToolTip(QStringLiteral("Time the PC received the report; the radio gave no UTC."));
        }
        mTable->setItem(position, 5, observed);
        mTable->setItem(position, 6, plain_item(entry.estimated_snr ? QString::number(entry.estimated_snr->db, 'f', 0) : QStringLiteral("unavailable")));
        if (keep && entry.key == *keep)
        {
            restore = position;
        }
    }
    if (restore >= 0)
    {
        mTable->setCurrentCell(restore, 0);
    }
    else
    {
        mSelectedKey.reset();
        mTable->setCurrentCell(-1, -1);
    }

    mEmpty->setVisible(mSnapshot.entries.empty());
    mCounts->setText(QStringLiteral("Evicted: %1 · Rejected: %2").arg(mSnapshot.evictions).arg(mSnapshot.rejected));
    selection_changed();
}

void LocalLqaWorkspace::selection_changed()
{
    const auto row = mTable->currentRow();
    if (row >= 0 && static_cast<std::size_t>(row) < mSnapshot.entries.size())
    {
        mSelectedKey = mSnapshot.entries[static_cast<std::size_t>(row)].key;
    }
    else
    {
        mSelectedKey.reset();
    }
}

} // namespace modem_app::terminal
