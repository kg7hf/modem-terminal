/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>

namespace modem_app::terminal
{

// Settings pages explicitly place editable content in the scroll area and
// action buttons / their feedback in its fixed sibling footer. Qt parents
// own every widget and layout; this construction helper owns no UI state.
struct SettingsPageLayout
{
    explicit SettingsPageLayout(QWidget* page)
    {
        auto* root = new QVBoxLayout(page);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);
        auto* scroll = new QScrollArea(page);
        scroll->setObjectName(QStringLiteral("settingsPageScroll"));
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->viewport()->setObjectName(QStringLiteral("settingsPageViewport"));
        scroll->viewport()->setAttribute(Qt::WA_StyledBackground, true);
        // Preserve the existing Settings light palette under a dark OS theme.
        scroll->setStyleSheet(QStringLiteral(
            "QScrollArea#settingsPageScroll, QWidget#settingsPageViewport, QWidget#settingsPageContent "
            "{ background-color: #f3f6f8; color: #142b40; }"));
        auto* body = new QWidget(scroll);
        body->setObjectName(QStringLiteral("settingsPageContent"));
        body->setAttribute(Qt::WA_StyledBackground, true);
        content = new QVBoxLayout(body);
        scroll->setWidget(body);
        root->addWidget(scroll, 1);

        auto* actions = new QWidget(page);
        actions->setObjectName(QStringLiteral("settingsPageFooter"));
        actions->setAttribute(Qt::WA_StyledBackground, true);
        actions->setStyleSheet(QStringLiteral(
            "QWidget#settingsPageFooter { background-color: #f3f6f8; color: #142b40; }"));
        footer = new QVBoxLayout(actions);
        footer->setContentsMargins(12, 8, 12, 8);
        footer->setSpacing(4);
        root->addWidget(actions);
    }

    QVBoxLayout* content{};
    QVBoxLayout* footer{};
};

} // namespace modem_app::terminal
