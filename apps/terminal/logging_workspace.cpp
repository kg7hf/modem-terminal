/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "logging_workspace.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QString>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace modem_app::terminal
{
namespace
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticRecord;

[[nodiscard]] const char* level_name(DiagnosticLevel level) noexcept
{
    switch (level)
    {
    case DiagnosticLevel::error:
        return "error";
    case DiagnosticLevel::warning:
        return "warning";
    case DiagnosticLevel::info:
        return "info";
    case DiagnosticLevel::debug:
        return "debug";
    case DiagnosticLevel::trace:
        return "trace";
    case DiagnosticLevel::off:
        return "off";
    }
    return "?";
}

[[nodiscard]] const char* category_name(DiagnosticCategory category) noexcept
{
    switch (category)
    {
    case DiagnosticCategory::all:
        return "all";
    case DiagnosticCategory::host:
        return "host";
    case DiagnosticCategory::session:
        return "session";
    case DiagnosticCategory::audio:
        return "audio";
    case DiagnosticCategory::dte:
        return "dte";
    case DiagnosticCategory::module:
        return "module";
    case DiagnosticCategory::dsp:
        return "dsp";
    }
    return "?";
}

[[nodiscard]] QString record_message(const DiagnosticRecord& record)
{
    // The bounded fixed buffer, as plain text bytes: never HTML, never rich.
    const auto length = std::find(record.message.begin(), record.message.end(), '\0') - record.message.begin();
    return QString::fromUtf8(record.message.data(), static_cast<qsizetype>(length));
}

// Severity ordering for the DISPLAY filter only: error is the most severe.
[[nodiscard]] bool at_least(DiagnosticLevel level, DiagnosticLevel minimum) noexcept
{
    return static_cast<unsigned>(level) <= static_cast<unsigned>(minimum);
}

[[nodiscard]] QTableWidgetItem* plain_item(const QString& text)
{
    auto* item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

} // namespace

LoggingWorkspace::LoggingWorkspace(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("loggingWorkspace"));
    auto* column = new QVBoxLayout(this);
    column->setSpacing(4);

    auto* controls = new QHBoxLayout;
    mPause = new QCheckBox(QStringLiteral("Pause display"), this);
    mPause->setObjectName(QStringLiteral("loggingPause"));
    controls->addWidget(mPause);
    mMinimumLevel = new QComboBox(this);
    mMinimumLevel->setObjectName(QStringLiteral("loggingMinimumLevel"));
    for (const auto level : {DiagnosticLevel::error, DiagnosticLevel::warning, DiagnosticLevel::info, DiagnosticLevel::debug, DiagnosticLevel::trace})
    {
        mMinimumLevel->addItem(QString::fromUtf8(level_name(level)), static_cast<unsigned>(level));
    }
    mMinimumLevel->setCurrentIndex(4); // trace: show everything the host kept
    controls->addWidget(mMinimumLevel);
    controls->addStretch(1);
    column->addLayout(controls);

    mTable = new QTableWidget(this);
    mTable->setObjectName(QStringLiteral("loggingTable"));
    mTable->setColumnCount(5);
    mTable->setHorizontalHeaderLabels({QStringLiteral("Time (s)"), QStringLiteral("Level"), QStringLiteral("Category"), QStringLiteral("Session"), QStringLiteral("Message")});
    mTable->horizontalHeader()->setStretchLastSection(true);
    mTable->verticalHeader()->setVisible(false);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    column->addWidget(mTable, 1);

    mCounts = new QLabel(this);
    mCounts->setObjectName(QStringLiteral("loggingCounts"));
    mCounts->setTextFormat(Qt::PlainText);
    column->addWidget(mCounts);

    mFileState = new QLabel(this);
    mFileState->setObjectName(QStringLiteral("loggingFileState"));
    mFileState->setTextFormat(Qt::PlainText);
    mFileState->setWordWrap(true);
    column->addWidget(mFileState);

    // Display-only controls: they re-render this widget's copied snapshot and
    // touch nothing upstream.
    connect(mMinimumLevel, &QComboBox::currentIndexChanged, this, [this](int) { rebuild(); });
    connect(mPause, &QCheckBox::toggled, this,
            [this](bool paused)
            {
                if (!paused)
                {
                    mDisplayedRecords = mSnapshot.records;
                    rebuild(); // resuming shows the latest copied snapshot
                }
            });

    rebuild();
}

void LoggingWorkspace::apply_snapshot(const LoggingPanelSnapshot& snapshot)
{
    mSnapshot = snapshot; // an owned copy: the caller's snapshot may die now
    if (!mPause->isChecked())
    {
        mDisplayedRecords = mSnapshot.records;
        rebuild();
    }
    // Counts and file state stay truthful even while the table is paused.
    mCounts->setText(QStringLiteral("Admission dropped: %1 · Display dropped: %2 · File dropped: %3 · Written: %4")
        .arg(mSnapshot.contention_dropped).arg(mSnapshot.display_dropped).arg(mSnapshot.file_dropped).arg(mSnapshot.written));
    QString file_state;
    if (mSnapshot.starting)
    {
        file_state = QStringLiteral("Log file starting.");
    }
    else if (mSnapshot.stopping)
    {
        file_state = QStringLiteral("Log file stopping.");
    }
    else
    {
        file_state = mSnapshot.file_active ? QStringLiteral("Log file active.") : QStringLiteral("Log file off.");
    }
    if (!mSnapshot.status.empty())
    {
        file_state += QStringLiteral(" ") + QString::fromUtf8(mSnapshot.status);
    }
    if (!mSnapshot.error.empty())
    {
        file_state += QStringLiteral(" ") + QString::fromUtf8(mSnapshot.error);
    }
    mFileState->setText(file_state);
}

void LoggingWorkspace::rebuild()
{
    mTable->setRowCount(0);
    const auto minimum = static_cast<DiagnosticLevel>(mMinimumLevel->currentData().toUInt());
    int row = 0;
    for (const auto& record : mDisplayedRecords)
    {
        if (!at_least(record.level, minimum))
        {
            continue;
        }
        mTable->insertRow(row);
        mTable->setItem(row, 0, plain_item(QString::number(static_cast<double>(record.control_time_us) / 1'000'000.0, 'f', 3)));
        mTable->setItem(row, 1, plain_item(QString::fromUtf8(level_name(record.level))));
        mTable->setItem(row, 2, plain_item(QString::fromUtf8(category_name(record.category))));
        mTable->setItem(row, 3, plain_item(QString::number(record.session)));
        mTable->setItem(row, 4, plain_item(record_message(record)));
        ++row;
    }
}

} // namespace modem_app::terminal
