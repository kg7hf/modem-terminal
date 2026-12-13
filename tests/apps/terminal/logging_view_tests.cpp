/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST09B focused Qt checks: the Logging tab renders the host's bounded copied
// snapshot truthfully - rows, counts and file state - with display-only pause
// and severity filtering, plain-text messages, and copies that outlive the
// caller's snapshot; the Settings page edits a draft with Apply/Cancel through
// the host callback and keeps the draft with the verbatim reason on refusal.
#include "logging_settings_page.hpp"
#include "logging_workspace.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace
{

using modem::common::DiagnosticCategory;
using modem::common::DiagnosticLevel;
using modem::common::DiagnosticRecord;
using modem_app::terminal::LoggingPanelSnapshot;
using modem_app::terminal::LoggingSettingsDraft;
using modem_app::terminal::LoggingSettingsPage;
using modem_app::terminal::LoggingWorkspace;
using modem_app::terminal::SettingsResult;

int fail(const char* message)
{
    std::fprintf(stderr, "FAIL: %s\n", message);
    return 1;
}

[[nodiscard]] DiagnosticRecord record(std::uint64_t sequence, DiagnosticLevel level, const char* message)
{
    DiagnosticRecord made{};
    made.sequence = sequence;
    made.control_time_us = sequence * 1'500'000U;
    made.session = 7U;
    made.level = level;
    made.category = DiagnosticCategory::audio;
    std::snprintf(made.message.data(), made.message.size(), "%s", message);
    return made;
}

int check_workspace()
{
    LoggingWorkspace workspace{};
    auto* table = workspace.findChild<QTableWidget*>(QStringLiteral("loggingTable"));
    auto* counts = workspace.findChild<QLabel*>(QStringLiteral("loggingCounts"));
    auto* file_state = workspace.findChild<QLabel*>(QStringLiteral("loggingFileState"));
    auto* pause = workspace.findChild<QCheckBox*>(QStringLiteral("loggingPause"));
    auto* minimum = workspace.findChild<QComboBox*>(QStringLiteral("loggingMinimumLevel"));
    if (!table || !counts || !file_state || !pause || !minimum)
    {
        return fail("Logging workspace widgets were not found by object name.");
    }

    // The snapshot is COPIED: the caller's own copy dies before the checks.
    {
        auto snapshot = std::make_unique<LoggingPanelSnapshot>();
        snapshot->records.push_back(record(1U, DiagnosticLevel::info, "capture started"));
        snapshot->records.push_back(record(2U, DiagnosticLevel::error, "<b>ring overflow & retry</b>"));
        snapshot->records.push_back(record(3U, DiagnosticLevel::trace, "worker tick"));
        snapshot->contention_dropped = 4U;
        snapshot->display_dropped = 2U;
        snapshot->written = 90U;
        snapshot->file_active = true;
        snapshot->status = "logging to session.log";
        workspace.apply_snapshot(*snapshot);
    }

    if (table->rowCount() != 3 || table->item(0, 1)->text() != QStringLiteral("info") || table->item(1, 4)->text() != QStringLiteral("<b>ring overflow & retry</b>") ||
        table->item(0, 0)->text() != QStringLiteral("1.500") || table->item(0, 3)->text() != QStringLiteral("7"))
    {
        return fail("The table did not render the copied rows as plain chronological text.");
    }
    if (!counts->text().contains(QStringLiteral("Admission dropped: 4")) || !counts->text().contains(QStringLiteral("Display dropped: 2")) || !counts->text().contains(QStringLiteral("Written: 90")))
    {
        return fail("The counts line is not the host's verbatim truth.");
    }
    if (!file_state->text().contains(QStringLiteral("Log file active.")) || !file_state->text().contains(QStringLiteral("session.log")))
    {
        return fail("The file state line did not render active state and status.");
    }

    // The severity filter is display-only: fewer rows, same snapshot.
    minimum->setCurrentIndex(1); // warning and above
    if (table->rowCount() != 1 || table->item(0, 1)->text() != QStringLiteral("error"))
    {
        return fail("The display filter did not reduce to the severe rows.");
    }
    minimum->setCurrentIndex(4); // back to trace
    if (table->rowCount() != 3)
    {
        return fail("Relaxing the display filter did not restore the snapshot rows.");
    }

    // Pause freezes ROWS only; counts and file state keep telling the truth.
    pause->setChecked(true);
    LoggingPanelSnapshot later{};
    later.records.push_back(record(9U, DiagnosticLevel::warning, "late row"));
    later.contention_dropped = 11U;
    later.file_dropped = 5U;
    later.stopping = true;
    later.error = "disk full";
    workspace.apply_snapshot(later);
    if (table->rowCount() != 3)
    {
        return fail("Pause did not freeze the displayed rows.");
    }
    if (!counts->text().contains(QStringLiteral("Admission dropped: 11")) || !counts->text().contains(QStringLiteral("File dropped: 5")) || !file_state->text().contains(QStringLiteral("stopping")) || !file_state->text().contains(QStringLiteral("disk full")))
    {
        return fail("Pause wrongly froze the counts or the file state.");
    }
    // Changing the filter WHILE PAUSED re-filters the FROZEN rows - the
    // original three - never the newer snapshot's: the frozen error row is
    // what remains, and "late row" never leaks in.
    minimum->setCurrentIndex(0); // errors only, still paused
    if (table->rowCount() != 1 || table->item(0, 4)->text() != QStringLiteral("<b>ring overflow & retry</b>"))
    {
        return fail("A paused filter change replaced the frozen rows with newer ones.");
    }
    minimum->setCurrentIndex(4);
    if (table->rowCount() != 3)
    {
        return fail("Relaxing the paused filter did not restore the frozen rows.");
    }

    pause->setChecked(false); // resume shows the LATEST bounded snapshot
    if (table->rowCount() != 1 || table->item(0, 4)->text() != QStringLiteral("late row"))
    {
        return fail("Resume did not render the latest snapshot.");
    }
    return 0;
}

int check_settings_page()
{
    std::vector<LoggingSettingsDraft> applied{};
    SettingsResult next{true, {}};
    LoggingSettingsPage page(
        [&applied, &next](const LoggingSettingsDraft& draft)
        {
            applied.push_back(draft);
            return next;
        });

    auto* level = page.findChild<QComboBox*>(QStringLiteral("loggingSettingsLevel"));
    auto* category = page.findChild<QComboBox*>(QStringLiteral("loggingSettingsCategory"));
    auto* file_enabled = page.findChild<QCheckBox*>(QStringLiteral("loggingSettingsFileEnabled"));
    auto* path = page.findChild<QLineEdit*>(QStringLiteral("loggingSettingsPath"));
    auto* cap = page.findChild<QLabel*>(QStringLiteral("loggingSettingsCapNote"));
    auto* error = page.findChild<QLabel*>(QStringLiteral("loggingSettingsError"));
    auto* apply = page.findChild<QPushButton*>(QStringLiteral("loggingSettingsApply"));
    auto* cancel = page.findChild<QPushButton*>(QStringLiteral("loggingSettingsCancel"));
    if (!level || !category || !file_enabled || !path || !cap || !error || !apply || !cancel)
    {
        return fail("Logging settings widgets were not found by object name.");
    }
    if (!cap->text().contains(QStringLiteral("64 MiB")) || !cap->text().contains(QStringLiteral("one backup")))
    {
        return fail("The fixed file cap is not stated visibly.");
    }
    if (apply->isEnabled())
    {
        return fail("Apply was available before any snapshot allowed it.");
    }

    LoggingPanelSnapshot snapshot{};
    snapshot.settings.level = DiagnosticLevel::debug;
    snapshot.settings.category = DiagnosticCategory::session;
    snapshot.settings.file_enabled = true;
    snapshot.settings.path = std::filesystem::path{"logs/session.log"};
    snapshot.can_apply = true;
    page.open_draft(snapshot);
    if (page.draft() != snapshot.settings || !apply->isEnabled() || !path->isEnabled())
    {
        return fail("open_draft did not load the copied settings and the Apply gate.");
    }

    // Edit, cancel: the opened copy returns, edits really disappear.
    level->setCurrentIndex(level->findData(static_cast<unsigned>(DiagnosticLevel::trace)));
    file_enabled->setChecked(false);
    cancel->click();
    if (page.draft() != snapshot.settings)
    {
        return fail("Cancel did not restore the opened settings.");
    }

    // A refused apply keeps the draft and shows the host's reason verbatim.
    category->setCurrentIndex(category->findData(static_cast<unsigned>(DiagnosticCategory::dsp)));
    next = {false, "The logging backend is restarting."};
    apply->click();
    if (applied.size() != 1U || applied.front().category != DiagnosticCategory::dsp || !error->isVisibleTo(&page) || !error->text().contains(QStringLiteral("restarting")) ||
        page.draft().category != DiagnosticCategory::dsp)
    {
        return fail("A refused apply lost the draft or hid the host's reason.");
    }

    // A successful apply becomes the new baseline for Cancel.
    next = {true, {}};
    apply->click();
    cancel->click();
    if (applied.size() != 2U || error->isVisibleTo(&page) || page.draft().category != DiagnosticCategory::dsp)
    {
        return fail("A successful apply did not become the Cancel baseline.");
    }

    // A live gate change while the page is open touches only the button and
    // its own reason line: typed edits survive, and re-enabling frees Apply
    // without a fresh open_draft.
    auto* gate_reason = page.findChild<QLabel*>(QStringLiteral("loggingSettingsApplyReason"));
    if (!gate_reason)
    {
        return fail("The apply-reason line was not found by object name.");
    }
    level->setCurrentIndex(level->findData(static_cast<unsigned>(DiagnosticLevel::trace)));
    page.update_apply_state(false, "The log file is restarting.");
    if (apply->isEnabled() || !gate_reason->isVisibleTo(&page) || !gate_reason->text().contains(QStringLiteral("restarting")) || page.draft().level != DiagnosticLevel::trace)
    {
        return fail("Disabling the gate lost the typed draft or hid its reason.");
    }
    page.update_apply_state(true, {});
    if (!apply->isEnabled() || gate_reason->isVisibleTo(&page) || page.draft().level != DiagnosticLevel::trace)
    {
        return fail("Re-enabling the gate did not free Apply with the draft intact.");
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
                           result = check_workspace();
                           if (result == 0)
                           {
                               result = check_settings_page();
                           }
                           app.exit(result);
                       });
    static_cast<void>(app.exec());
    return result;
}
