/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "terminal_window.hpp"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>

#include <cstdio>

namespace
{

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

int check_lifecycle(modem_app::TerminalWindow& window)
{
    const auto* empty = window.findChild<QLabel*>(QStringLiteral("terminalEmpty"));
    auto* settings = window.findChild<QAction*>(QStringLiteral("terminalSettingsAction"));
    auto* button = window.findChild<QToolButton*>(QStringLiteral("terminalSettingsButton"));
    auto* dialog = window.findChild<QDialog*>(QStringLiteral("terminalSettingsDialog"));
    if (!empty || !empty->isVisible() || empty->text() != QStringLiteral("No modules loaded") || !settings || !button || !dialog || dialog->isVisible())
    {
        return fail("The empty shell did not start with an available Settings entry.");
    }

    button->click();
    auto* buttons = dialog->findChild<QDialogButtonBox*>();
    if (!dialog->isVisible() || !dialog->isModal() || !buttons || !buttons->button(QDialogButtonBox::Cancel))
    {
        return fail("The header button did not open cancellable, modal Settings.");
    }
    buttons->button(QDialogButtonBox::Cancel)->click();
    if (dialog->isVisible())
    {
        return fail("Cancel did not dismiss Settings.");
    }

    settings->trigger();
    settings->trigger();
    if (!dialog->isVisible() || window.findChildren<QDialog*>().size() != 1)
    {
        return fail("Settings did not reopen in the existing dialog.");
    }
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(dialog, &escape);
    if (dialog->isVisible() || !window.isVisible())
    {
        return fail("Escape did not dismiss Settings and return to the shell.");
    }

    window.resize(450, 320);
    settings->trigger();
    if (!dialog->isVisible() || !window.close() || dialog->isVisible() || window.isVisible())
    {
        return fail("Closing the shell did not dismiss the open Settings dialog.");
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    modem_app::TerminalWindow window;
    window.show();
    QTimer::singleShot(0, &window,
                       [&app, &window]
                       {
                           const int result = check_lifecycle(window);
                           if (result != 0)
                           {
                               app.exit(result);
                           }
                       });
    return app.exec();
}
