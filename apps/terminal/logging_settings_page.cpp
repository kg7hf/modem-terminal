/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "logging_settings_page.hpp"
#include "settings_page_layout.hpp"

#include <QCheckBox>
#include <QFile>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <utility>

namespace modem_app::terminal
{
namespace
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticLevel;

struct LevelChoice
{
    DiagnosticLevel level;
    const char* name;
};

struct CategoryChoice
{
    DiagnosticCategory category;
    const char* name;
};

constexpr LevelChoice level_choices[]{{DiagnosticLevel::off, "off"},   {DiagnosticLevel::error, "error"}, {DiagnosticLevel::warning, "warning"},
                                      {DiagnosticLevel::info, "info"}, {DiagnosticLevel::debug, "debug"}, {DiagnosticLevel::trace, "trace"}};
constexpr CategoryChoice category_choices[]{{DiagnosticCategory::all, "all"}, {DiagnosticCategory::host, "host"},     {DiagnosticCategory::session, "session"}, {DiagnosticCategory::audio, "audio"},
                                            {DiagnosticCategory::dte, "dte"}, {DiagnosticCategory::module, "module"}, {DiagnosticCategory::dsp, "dsp"}};

} // namespace

LoggingSettingsPage::LoggingSettingsPage(std::function<SettingsResult(const LoggingSettingsDraft&)> apply, QWidget* parent) : QWidget(parent), mApply{std::move(apply)}
{
    SettingsPageLayout page_layout{this};
    auto* column = page_layout.content;
    column->setSpacing(4);
    auto* form = new QFormLayout;

    mLevel = new QComboBox(this);
    mLevel->setObjectName(QStringLiteral("loggingSettingsLevel"));
    for (const auto& choice : level_choices)
    {
        mLevel->addItem(QString::fromUtf8(choice.name), static_cast<unsigned>(choice.level));
    }
    form->addRow(QStringLiteral("Severity"), mLevel);

    mCategory = new QComboBox(this);
    mCategory->setObjectName(QStringLiteral("loggingSettingsCategory"));
    for (const auto& choice : category_choices)
    {
        mCategory->addItem(QString::fromUtf8(choice.name), static_cast<unsigned>(choice.category));
    }
    form->addRow(QStringLiteral("Category"), mCategory);

    mFileEnabled = new QCheckBox(QStringLiteral("Write a log file"), this);
    mFileEnabled->setObjectName(QStringLiteral("loggingSettingsFileEnabled"));
    mPath = new QLineEdit(this);
    mPath->setObjectName(QStringLiteral("loggingSettingsPath"));
    mPath->setPlaceholderText(QStringLiteral("Log file path"));
    mPath->setEnabled(false);
    form->addRow(mFileEnabled, mPath);
    connect(mFileEnabled, &QCheckBox::toggled, mPath, &QLineEdit::setEnabled);

    mCapNote = new QLabel(QStringLiteral("The log file is capped at 64 MiB and keeps one backup."), this);
    mCapNote->setObjectName(QStringLiteral("loggingSettingsCapNote"));
    mCapNote->setTextFormat(Qt::PlainText);
    form->addRow(mCapNote);
    column->addLayout(form);

    mApplyReasonLabel = new QLabel(this);
    mApplyReasonLabel->setObjectName(QStringLiteral("loggingSettingsApplyReason"));
    mApplyReasonLabel->setTextFormat(Qt::PlainText);
    mApplyReasonLabel->setWordWrap(true);
    mApplyReasonLabel->setVisible(false);
    page_layout.footer->addWidget(mApplyReasonLabel);

    mError = new QLabel(this);
    mError->setObjectName(QStringLiteral("loggingSettingsError"));
    mError->setTextFormat(Qt::PlainText);
    mError->setWordWrap(true);
    mError->setVisible(false);
    page_layout.footer->addWidget(mError);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    mApplyButton = new QPushButton(QStringLiteral("Apply"), this);
    mApplyButton->setObjectName(QStringLiteral("loggingSettingsApply"));
    mApplyButton->setAutoDefault(false);
    connect(mApplyButton, &QPushButton::clicked, this, [this] { apply_draft(); });
    buttons->addWidget(mApplyButton);
    mCancelButton = new QPushButton(QStringLiteral("Cancel"), this);
    mCancelButton->setObjectName(QStringLiteral("loggingSettingsCancel"));
    mCancelButton->setAutoDefault(false);
    connect(mCancelButton, &QPushButton::clicked, this, [this] { cancel_draft(); });
    buttons->addWidget(mCancelButton);
    page_layout.footer->addLayout(buttons);

    refresh_apply();
}

void LoggingSettingsPage::open_draft(const LoggingPanelSnapshot& snapshot)
{
    mOpened = snapshot.settings;
    mCanApply = snapshot.can_apply;
    mApplyReason = snapshot.apply_reason;
    show_error({});
    load(mOpened);
    refresh_apply();
}

void LoggingSettingsPage::update_apply_state(bool can_apply, std::string_view reason)
{
    mCanApply = can_apply;
    mApplyReason.assign(reason);
    refresh_apply();
}

void LoggingSettingsPage::cancel_draft()
{
    show_error({});
    load(mOpened);
}

LoggingSettingsDraft LoggingSettingsPage::draft() const
{
    LoggingSettingsDraft edited{};
    edited.level = static_cast<DiagnosticLevel>(mLevel->currentData().toUInt());
    edited.category = static_cast<DiagnosticCategory>(mCategory->currentData().toUInt());
    edited.file_enabled = mFileEnabled->isChecked();
#if defined(_WIN32)
    edited.path = mPath->text().toStdWString();
#else
    edited.path = QFile::encodeName(mPath->text()).toStdString();
#endif
    return edited;
}

void LoggingSettingsPage::load(const LoggingSettingsDraft& settings)
{
    mLevel->setCurrentIndex(mLevel->findData(static_cast<unsigned>(settings.level)));
    mCategory->setCurrentIndex(mCategory->findData(static_cast<unsigned>(settings.category)));
    mFileEnabled->setChecked(settings.file_enabled);
#if defined(_WIN32)
    mPath->setText(QString::fromStdWString(settings.path.native()));
#else
    mPath->setText(QFile::decodeName(settings.path.c_str()));
#endif
}

void LoggingSettingsPage::apply_draft()
{
    if (!mApply)
    {
        show_error("Logging commands are not bound; Apply is unavailable.");
        return;
    }
    const auto result = mApply(draft());
    if (!result.applied)
    {
        // The draft is KEPT so nothing chosen is lost; the host's reason shows.
        show_error(result.error.empty() ? "The logging settings were not applied." : result.error.c_str());
        return;
    }
    mOpened = draft();
    show_error({});
}

void LoggingSettingsPage::refresh_apply()
{
    mApplyButton->setEnabled(mCanApply);
    // The gate reason has its own line, so a kept apply-failure message is
    // never clobbered by a live availability change - and vice versa.
    mApplyReasonLabel->setText(QString::fromUtf8(mApplyReason.data(), static_cast<qsizetype>(mApplyReason.size())));
    mApplyReasonLabel->setVisible(!mCanApply && !mApplyReason.empty());
}

void LoggingSettingsPage::show_error(std::string_view reason)
{
    mError->setText(QString::fromUtf8(reason.data(), static_cast<qsizetype>(reason.size())));
    mError->setVisible(!reason.empty());
}

} // namespace modem_app::terminal
