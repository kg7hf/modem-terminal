/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reporting_settings_page.hpp"
#include "settings_page_layout.hpp"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <utility>

namespace modem_app::terminal
{

ReportingSettingsPage::ReportingSettingsPage(std::function<SettingsResult(const ReportingSettingsDraft&)> apply, QWidget* parent) : QWidget(parent), mApply{std::move(apply)}
{
    SettingsPageLayout page_layout{this};
    auto* column = page_layout.content;
    column->setSpacing(4);
    auto* form = new QFormLayout;

    mReporter = new QLineEdit(this);
    mReporter->setObjectName(QStringLiteral("reportingSettingsReporter"));
    mReporter->setPlaceholderText(QStringLiteral("Reporter callsign"));
    form->addRow(QStringLiteral("Reporter"), mReporter);

    mMarker = new QLineEdit(this);
    mMarker->setObjectName(QStringLiteral("reportingSettingsMarker"));
    mMarker->setPlaceholderText(QStringLiteral("Marker text"));
    form->addRow(QStringLiteral("Marker"), mMarker);

    // The endpoint is a fact, not a field: shown verbatim, never editable,
    // and no credential or identity input exists anywhere on this page.
    mEndpoint = new QLabel(QString::fromUtf8(reporting_endpoint_url.data(), static_cast<qsizetype>(reporting_endpoint_url.size())), this);
    mEndpoint->setObjectName(QStringLiteral("reportingSettingsEndpoint"));
    mEndpoint->setTextFormat(Qt::PlainText);
    form->addRow(QStringLiteral("Endpoint (fixed)"), mEndpoint);
    column->addLayout(form);
    auto* automatic_help = new QLabel(QStringLiteral("Set automatic sending on the Reporting tab."), this);
    automatic_help->setTextFormat(Qt::PlainText);
    automatic_help->setWordWrap(true);
    column->addWidget(automatic_help);

    mError = new QLabel(this);
    mError->setObjectName(QStringLiteral("reportingSettingsError"));
    mError->setTextFormat(Qt::PlainText);
    mError->setWordWrap(true);
    mError->setVisible(false);
    page_layout.footer->addWidget(mError);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    mApplyButton = new QPushButton(QStringLiteral("Apply"), this);
    mApplyButton->setObjectName(QStringLiteral("reportingSettingsApply"));
    mApplyButton->setAutoDefault(false);
    connect(mApplyButton, &QPushButton::clicked, this, [this] { apply_draft(); });
    buttons->addWidget(mApplyButton);
    mCancelButton = new QPushButton(QStringLiteral("Cancel"), this);
    mCancelButton->setObjectName(QStringLiteral("reportingSettingsCancel"));
    mCancelButton->setAutoDefault(false);
    connect(mCancelButton, &QPushButton::clicked, this, [this] { cancel_draft(); });
    buttons->addWidget(mCancelButton);
    page_layout.footer->addLayout(buttons);
}

void ReportingSettingsPage::open_draft(const ReportingSettingsDraft& saved)
{
    mOpened = {.reporter = saved.reporter, .marker = saved.marker};
    show_error({});
    load(mOpened);
}

void ReportingSettingsPage::cancel_draft()
{
    show_error({});
    load(mOpened);
}

ReportingSettingsDraft ReportingSettingsPage::draft() const
{
    return {.reporter = mReporter->text().toStdString(), .marker = mMarker->text().toStdString()};
}

void ReportingSettingsPage::load(const ReportingSettingsDraft& settings)
{
    mReporter->setText(QString::fromUtf8(settings.reporter));
    mMarker->setText(QString::fromUtf8(settings.marker));
}

void ReportingSettingsPage::apply_draft()
{
    if (!mApply)
    {
        show_error("Reporting commands are not bound; Apply is unavailable.");
        return;
    }
    const auto result = mApply(draft());
    if (!result.applied)
    {
        // The draft is KEPT so nothing typed is lost; the host's reason shows.
        show_error(result.error.empty() ? "The reporting settings were not applied." : result.error.c_str());
        return;
    }
    mOpened = draft();
    show_error({});
}

void ReportingSettingsPage::show_error(std::string_view reason)
{
    mError->setText(QString::fromUtf8(reason.data(), static_cast<qsizetype>(reason.size())));
    mError->setVisible(!reason.empty());
}

} // namespace modem_app::terminal
