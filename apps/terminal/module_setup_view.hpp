/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <functional>
namespace modem_app::terminal
{
// A single tab owns setup and operation for its entire lifetime. Hiding setup
// changes visibility only: drafts and asynchronous completion handling survive.
class ModuleSetupView final : public QWidget
{
public:
    ModuleSetupView(const QString& title, QWidget* editor, QWidget* workspace, QWidget* parent = nullptr, std::function<void()> refresh = {}) : QWidget(parent)
    {
        setStyleSheet(QStringLiteral("QToolButton#moduleSetupToggle, QPushButton#moduleSetupRefresh {"
                                     " background: #e0f1ee; color: #005952; border: 1px solid #99ccc5; border-radius: 4px; padding: 7px 12px; }"
                                     "QToolButton#moduleSetupToggle:focus, QPushButton#moduleSetupRefresh:focus { border: 2px solid #005952; }"
                                     "QLabel#moduleSetupOwnership { color: #496177; }"));
        auto* column = new QVBoxLayout(this);
        column->setContentsMargins(8, 4, 8, 0);
        auto* row = new QHBoxLayout;
        mToggle = new QToolButton(this);
        mToggle->setObjectName(QStringLiteral("moduleSetupToggle"));
        mToggle->setText(title);
        mToggle->setCheckable(true);
        mToggle->setArrowType(Qt::RightArrow);
        mToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        row->addWidget(mToggle);
        if (refresh)
        {
            auto* button = new QPushButton(QStringLiteral("Refresh ports"), this);
            button->setObjectName(QStringLiteral("moduleSetupRefresh"));
            connect(button, &QPushButton::clicked, this, [refresh] { refresh(); });
            row->addWidget(button);
        }
        mOwnership = new QLabel(this);
        mOwnership->setObjectName(QStringLiteral("moduleSetupOwnership"));
        mOwnership->setWordWrap(true);
        mOwnership->setTextFormat(Qt::PlainText);
        row->addWidget(mOwnership, 1);
        column->addLayout(row);
        editor->setMinimumHeight(260);
        editor->setMaximumHeight(360);
        column->addWidget(editor);
        column->addWidget(workspace, 1);
        editor->hide();
        connect(mToggle, &QToolButton::toggled, this,
                [this, editor, refresh](bool expanded)
                {
                    mToggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
                    editor->setVisible(expanded);
                    if (expanded && refresh)
                    {
                        refresh();
                    }
                });
    }
    void set_embedded(bool embedded)
    {
        mOwnership->setText(embedded ? QStringLiteral("PC device setup. The embedded ALE modem manages its own audio and radio.") : QString{});
        mOwnership->setVisible(embedded);
    }
    void show_setup() { mToggle->setChecked(true); }

private:
    QToolButton* mToggle{};
    QLabel* mOwnership{};
};
} // namespace modem_app::terminal
