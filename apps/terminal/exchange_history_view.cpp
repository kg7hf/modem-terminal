/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "exchange_history_view.hpp"

#include <QDateTime>
#include <QHeaderView>
#include <QLabel>
#include <QString>
#include <QTableWidget>
#include <QTimeZone>
#include <QVBoxLayout>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] QTableWidgetItem* plain_item(const QString& text)
{
    auto* item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

[[nodiscard]] QString outcome_text(const ExchangeRecord& record)
{
    switch (record.outcome)
    {
    case StationExchangeOutcome::request_sent:
        return QStringLiteral("Request sent");
    case StationExchangeOutcome::linked:
        // A local protocol outcome: the handshake completed here, which is
        // not remote evidence beyond the frames that completed it.
        return QStringLiteral("Linked");
    case StationExchangeOutcome::peer_report_received:
        return QStringLiteral("Peer report received");
    case StationExchangeOutcome::no_response:
        return QStringLiteral("No response");
    case StationExchangeOutcome::cancelled:
        return QStringLiteral("Cancelled");
    case StationExchangeOutcome::failed:
        return QStringLiteral("Failed");
    case StationExchangeOutcome::unlinked:
        return QStringLiteral("Unlinked");
    }
    return QStringLiteral("Unknown");
}

[[nodiscard]] QString time_text(std::int64_t utc_ms)
{
    if (utc_ms == 0)
    {
        return QStringLiteral("unknown");
    }
    return QDateTime::fromMSecsSinceEpoch(utc_ms, QTimeZone{0}).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

[[nodiscard]] QString peer_report_text(const ExchangeRecord& record)
{
    if (!record.peer_report)
    {
        return QStringLiteral("none");
    }
    const auto& report = *record.peer_report;
    QString out;
    out += report.ber_code ? QStringLiteral("BER %1").arg(*report.ber_code) : QStringLiteral("BER not reported");
    out += report.sinad_db ? QStringLiteral(" · SINAD %1 dB").arg(*report.sinad_db) : QStringLiteral(" · SINAD not reported");
    if (report.multipath_ms)
    {
        out += QStringLiteral(" · MP %1 ms").arg(*report.multipath_ms);
    }
    return out;
}

[[nodiscard]] QString note_text(const ExchangeRecord& record)
{
    QString out;
    if (record.restored)
    {
        out = QStringLiteral("restored");
    }
    if (record.evidence_incomplete)
    {
        out += out.isEmpty() ? QStringLiteral("incomplete evidence") : QStringLiteral(" · incomplete evidence");
    }
    if (!record.detail.empty())
    {
        const auto detail = QString::fromUtf8(record.detail.data(), static_cast<qsizetype>(record.detail.size()));
        out += out.isEmpty() ? detail : QStringLiteral(" · ") + detail;
    }
    return out;
}

} // namespace

ExchangeHistoryView::ExchangeHistoryView(QWidget* parent) : QWidget(parent)
{
    auto* column = new QVBoxLayout(this);
    column->setSpacing(4);

    mNote = new QLabel(QStringLiteral("Directed calls and their outcomes, newest first. Restored rows are history from an "
                                      "earlier run: display only, never re-sent and never reported."),
                       this);
    mNote->setObjectName(QStringLiteral("exchangeHistoryNote"));
    mNote->setTextFormat(Qt::PlainText);
    mNote->setWordWrap(true);
    column->addWidget(mNote);

    mTable = new QTableWidget(this);
    mTable->setObjectName(QStringLiteral("exchangeHistoryTable"));
    // No local-SNR column: the runtime does not correlate an SNR estimate to
    // exchange events in this packet, and an empty column claiming capture
    // would be a lie. The record field exists for the follow-up correlation.
    mTable->setColumnCount(7);
    mTable->setHorizontalHeaderLabels({QStringLiteral("Started (UTC)"), QStringLiteral("Direction"), QStringLiteral("Peer"),
                                       QStringLiteral("MHz"), QStringLiteral("Outcome"),
                                       QStringLiteral("Peer report"), QStringLiteral("Notes")});
    mTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mTable->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    mTable->horizontalHeaderItem(4)->setToolTip(QStringLiteral("Linked and Unlinked are local protocol outcomes. No response "
                                                               "is a response timeout; an acknowledgment timeout shows as "
                                                               "Failed with the reason in Notes."));

    mTable->verticalHeader()->setVisible(false);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setSelectionMode(QAbstractItemView::SingleSelection);
    column->addWidget(mTable, 1);
    connect(mTable, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) { selection_changed(); });

    mEmpty = new QLabel(QStringLiteral("No directed exchanges yet."), this);
    mEmpty->setObjectName(QStringLiteral("exchangeHistoryEmpty"));
    mEmpty->setTextFormat(Qt::PlainText);
    column->addWidget(mEmpty);

    mCounts = new QLabel(this);
    mCounts->setObjectName(QStringLiteral("exchangeHistoryCounts"));
    mCounts->setTextFormat(Qt::PlainText);
    column->addWidget(mCounts);
}

void ExchangeHistoryView::apply_snapshot(const ExchangeHistorySnapshot& snapshot)
{
    mSnapshot = snapshot; // an owned copy: the caller's snapshot may die now

    const auto keep = mSelected;
    mTable->setRowCount(0);
    int restore = -1;
    for (std::size_t index = 0U; index < mSnapshot.exchanges.size(); ++index)
    {
        const auto& exchange = mSnapshot.exchanges[index];
        const auto position = static_cast<int>(index);
        mTable->insertRow(position);
        mTable->setItem(position, 0, plain_item(time_text(exchange.started_utc_ms)));
        mTable->setItem(position, 1, plain_item(exchange.local_origin ? QStringLiteral("We called") : QStringLiteral("Peer called")));
        mTable->setItem(position, 2, plain_item(QString::fromUtf8(exchange.peer.data(), static_cast<qsizetype>(exchange.peer.size()))));
        mTable->setItem(position, 3,
                        plain_item(exchange.confirmed_frequency_hz
                                       ? QString::number(static_cast<double>(*exchange.confirmed_frequency_hz) / 1'000'000.0, 'f', 4)
                                       : QStringLiteral("unknown")));
        mTable->setItem(position, 4, plain_item(outcome_text(exchange)));
        mTable->setItem(position, 5, plain_item(peer_report_text(exchange)));
        mTable->setItem(position, 6, plain_item(note_text(exchange)));
        if (keep && SelectedExchange{exchange.exchange_id, exchange.restored} == *keep)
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
        mSelected.reset();
        mTable->setCurrentCell(-1, -1);
    }

    mEmpty->setVisible(mSnapshot.exchanges.empty());
    // The DISK truth, never implied by an onscreen row: queued, written,
    // failed and a rejected-and-preserved file all say what they are.
    QString persisted;
    switch (mSnapshot.persistence.phase)
    {
    case ExchangePersistPhase::disabled:
        persisted = QStringLiteral("not saved (no file configured)");
        break;
    case ExchangePersistPhase::loaded:
        persisted = QStringLiteral("loaded");
        break;
    case ExchangePersistPhase::load_failed:
        persisted = QStringLiteral("saved file rejected and preserved; not saving this run");
        break;
    case ExchangePersistPhase::queued:
        persisted = QStringLiteral("save queued");
        break;
    case ExchangePersistPhase::written:
        persisted = QStringLiteral("saved");
        break;
    case ExchangePersistPhase::write_failed:
        persisted = QStringLiteral("save FAILED");
        break;
    }
    if (!mSnapshot.persistence.detail.empty())
    {
        persisted += QStringLiteral(" - ") + QString::fromUtf8(mSnapshot.persistence.detail.data(),
                                                               static_cast<qsizetype>(mSnapshot.persistence.detail.size()));
    }
    mCounts->setText(QStringLiteral("Evicted: %1 · Rejected events: %2 · Disk: %3")
                         .arg(mSnapshot.evictions)
                         .arg(mSnapshot.rejected)
                         .arg(persisted));
    selection_changed();
}

void ExchangeHistoryView::selection_changed()
{
    const auto row = mTable->currentRow();
    if (row >= 0 && static_cast<std::size_t>(row) < mSnapshot.exchanges.size())
    {
        const auto& exchange = mSnapshot.exchanges[static_cast<std::size_t>(row)];
        mSelected = SelectedExchange{exchange.exchange_id, exchange.restored};
    }
    else
    {
        mSelected.reset();
    }
}

} // namespace modem_app::terminal
