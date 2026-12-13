/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reporting_workspace.hpp"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QString>
#include <QTableWidget>
#include <QVBoxLayout>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] QString plain(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

[[nodiscard]] QTableWidgetItem* plain_item(const QString& text)
{
    auto* item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

} // namespace

ReportingWorkspace::ReportingWorkspace(ReportingPanelCommands& commands, QWidget* parent) : QWidget(parent), mCommands{commands}
{
    auto* column = new QVBoxLayout(this);
    column->setSpacing(4);

    mAutomaticSend = new QCheckBox(QStringLiteral("Automatically send new live reports to HFLINK"), this);
    mAutomaticSend->setObjectName(QStringLiteral("reportingAutomaticSend"));
    column->addWidget(mAutomaticSend);

    auto* automatic_help = new QLabel(QStringLiteral("Your choice is remembered. Earlier eligible reports can still be sent manually."), this);
    automatic_help->setTextFormat(Qt::PlainText);
    automatic_help->setWordWrap(true);
    column->addWidget(automatic_help);

    mTable = new QTableWidget(this);
    mTable->setObjectName(QStringLiteral("reportingTable"));
    mTable->setColumnCount(5);
    mTable->setHorizontalHeaderLabels({QStringLiteral("UTC"), QStringLiteral("Source"), QStringLiteral("Origin"), QStringLiteral("Frequency"), QStringLiteral("State")});
    mTable->horizontalHeader()->setStretchLastSection(true);
    mTable->verticalHeader()->setVisible(false);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setSelectionMode(QAbstractItemView::SingleSelection);
    column->addWidget(mTable, 1);
    connect(mTable, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) { selection_changed(); });

    // The selected report, exactly as the host carries it: the preview text
    // renders as plain text only, and provenance names the real reception.
    mPreview = new QPlainTextEdit(this);
    mPreview->setObjectName(QStringLiteral("reportingPreview"));
    mPreview->setReadOnly(true);
    mPreview->setMaximumBlockCount(64);
    column->addWidget(mPreview);
    mProvenance = new QLabel(this);
    mProvenance->setObjectName(QStringLiteral("reportingProvenance"));
    mProvenance->setTextFormat(Qt::PlainText);
    mProvenance->setWordWrap(true);
    column->addWidget(mProvenance);
    mRowState = new QLabel(this);
    mRowState->setObjectName(QStringLiteral("reportingRowState"));
    mRowState->setTextFormat(Qt::PlainText);
    mRowState->setWordWrap(true);
    column->addWidget(mRowState);

    mCounters = new QLabel(this);
    mCounters->setObjectName(QStringLiteral("reportingCounters"));
    mCounters->setTextFormat(Qt::PlainText);
    mCounters->setWordWrap(true);
    column->addWidget(mCounters);
    mTransport = new QLabel(this);
    mTransport->setObjectName(QStringLiteral("reportingTransport"));
    mTransport->setTextFormat(Qt::PlainText);
    column->addWidget(mTransport);
    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("reportingStatus"));
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(true);
    column->addWidget(mStatus);
    mError = new QLabel(this);
    mError->setObjectName(QStringLiteral("reportingError"));
    mError->setTextFormat(Qt::PlainText);
    mError->setWordWrap(true);
    mError->setVisible(false);
    column->addWidget(mError);

    auto* controls = new QHBoxLayout;
    mSendSelected = new QPushButton(QStringLiteral("Send selected report"), this);
    mSendSelected->setObjectName(QStringLiteral("reportingSendSelected"));
    mSendSelected->setAutoDefault(false);
    controls->addWidget(mSendSelected);
    mDisable = new QPushButton(QStringLiteral("Stop reporting for this session"), this);
    mDisable->setObjectName(QStringLiteral("reportingDisable"));
    mDisable->setAutoDefault(false);
    controls->addWidget(mDisable);
    mSendReason = new QLabel(this);
    mSendReason->setObjectName(QStringLiteral("reportingSendReason"));
    mSendReason->setTextFormat(Qt::PlainText);
    controls->addWidget(mSendReason, 1);
    column->addLayout(controls);

    connect(mAutomaticSend, &QCheckBox::clicked, this,
            [this](bool enabled)
            {
                const auto result = mCommands.set_automatic_send(enabled);
                if (result.applied)
                {
                    mSnapshot.settings.automatic_send = enabled;
                }
                mAutomaticSend->setChecked(mSnapshot.settings.automatic_send);
                mError->setText(plain(result.error));
                mError->setVisible(!result.applied && !result.error.empty());
            });
    connect(mSendSelected, &QPushButton::clicked, this,
            [this]
            {
                // The id is captured at the CLICK, so a refresh between click
                // and admission can never retarget the send.
                const auto* row = selected_row();
                if (row == nullptr)
                {
                    return;
                }
                const auto result = mCommands.send_one(row->id);
                mError->setText(plain(result.error));
                mError->setVisible(!result.applied && !result.error.empty());
            });
    connect(mDisable, &QPushButton::clicked, this,
            [this]
            {
                const auto result = mCommands.disable();
                mError->setText(plain(result.error));
                mError->setVisible(!result.applied && !result.error.empty());
            });

    refresh_controls();
}

void ReportingWorkspace::apply_snapshot(const ReportingPanelSnapshot& snapshot)
{
    mSnapshot = snapshot; // an owned copy
    mAutomaticSend->setChecked(mSnapshot.settings.automatic_send);

    // Truthful counters: an HTTP acceptance is exactly that - never published.
    auto counters = QStringLiteral("Queued: %1 · HTTP accepted (not published): %2 · Rejected: %3 · Unknown: %4")
                        .arg(mSnapshot.queued).arg(mSnapshot.sent_http).arg(mSnapshot.rejected).arg(mSnapshot.unknown);
    if (mSnapshot.automatic_skipped != 0U)
    {
        counters += QStringLiteral(" · Automatic reports skipped: %1").arg(mSnapshot.automatic_skipped);
    }
    mCounters->setText(counters);
    mTransport->setText(mSnapshot.transport_loaded ? QStringLiteral("Reporting transport loaded.") : QStringLiteral("Reporting transport is not loaded."));
    mStatus->setText(plain(mSnapshot.status));
    mStatus->setVisible(!mSnapshot.status.empty());
    mError->setText(plain(mSnapshot.error));
    mError->setVisible(!mSnapshot.error.empty());

    rebuild();
}

void ReportingWorkspace::rebuild()
{
    // The selection survives a refresh BY ID, not by row position.
    const auto keep = mSelectedId;
    mTable->setRowCount(0);
    int select_row = -1;
    for (std::size_t index = 0U; index < mSnapshot.rows.size(); ++index)
    {
        const auto& row = mSnapshot.rows[index];
        const auto position = static_cast<int>(index);
        mTable->insertRow(position);
        mTable->setItem(position, 0, plain_item(plain(row.utc)));
        mTable->setItem(position, 1, plain_item(plain(row.source)));
        mTable->setItem(position, 2, plain_item(plain(row.origin)));
        mTable->setItem(position, 3, plain_item(plain(row.frequency)));
        mTable->setItem(position, 4, plain_item(plain(row.state)));
        if (keep && row.id == *keep)
        {
            select_row = position;
        }
    }
    if (select_row >= 0)
    {
        mTable->setCurrentCell(select_row, 0);
    }
    else
    {
        mSelectedId.reset();
        mTable->setCurrentCell(-1, -1);
    }
    selection_changed();
}

void ReportingWorkspace::selection_changed()
{
    const auto row_index = mTable->currentRow();
    if (row_index >= 0 && static_cast<std::size_t>(row_index) < mSnapshot.rows.size())
    {
        mSelectedId = mSnapshot.rows[static_cast<std::size_t>(row_index)].id;
    }
    else
    {
        mSelectedId.reset();
    }

    const auto* row = selected_row();
    mPreview->setPlainText(row != nullptr ? plain(row->preview) : QString{});
    mProvenance->setText(row != nullptr ? QStringLiteral("Heard %1 from %2 on %3 at %4 UTC").arg(plain(row->source), plain(row->origin), plain(row->frequency), plain(row->utc)) : QString{});
    mRowState->setText(row != nullptr ? plain(row->state) + (row->detail.empty() ? QString{} : QStringLiteral(" · ") + plain(row->detail)) : QString{});
    refresh_controls();
}

void ReportingWorkspace::refresh_controls()
{
    const auto* row = selected_row();
    const bool eligible = row != nullptr && row->live_eligible;
    mSendSelected->setEnabled(mSnapshot.can_send_one && eligible);
    mDisable->setEnabled(mSnapshot.can_disable);
    // The host's own gating reason, verbatim, whenever sending is blocked.
    const bool blocked = !mSnapshot.can_send_one || !eligible;
    mSendReason->setText(blocked ? plain(mSnapshot.send_reason) : QString{});
}

const ReportRow* ReportingWorkspace::selected_row() const
{
    if (!mSelectedId)
    {
        return nullptr;
    }
    for (const auto& row : mSnapshot.rows)
    {
        if (row.id == *mSelectedId)
        {
            return &row;
        }
    }
    return nullptr;
}

} // namespace modem_app::terminal
