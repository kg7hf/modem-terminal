/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST11 focused Qt checks: the Reporting tab renders the host's bounded rows
// with id-stable selection, gates "Send selected report" by the host AND the
// row's own eligibility, labels HTTP acceptance truthfully and commands only
// through the typed seams; the Settings page edits reporter/marker with the
// endpoint read-only and keeps a refused draft. No filesystem, no network.
#include "reporting_settings_page.hpp"
#include "reporting_workspace.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>

#include <cstdio>
#include <vector>

namespace
{

using modem_app::terminal::ReportingPanelCommands;
using modem_app::terminal::ReportingPanelSnapshot;
using modem_app::terminal::ReportingSettingsDraft;
using modem_app::terminal::ReportingSettingsPage;
using modem_app::terminal::ReportingWorkspace;
using modem_app::terminal::ReportRow;
using modem_app::terminal::SettingsResult;

int fail(const char* message)
{
    std::fprintf(stderr, "FAIL: %s\n", message);
    return 1;
}

struct RecordingReportingCommands final : ReportingPanelCommands
{
    std::vector<std::uint64_t> sent{};
    int disables{};
    std::vector<bool> automatic_changes{};
    std::vector<ReportingSettingsDraft> applied{};
    SettingsResult next{true, {}};

    SettingsResult send_one(std::uint64_t id) override
    {
        sent.push_back(id);
        return next;
    }
    SettingsResult disable() override
    {
        ++disables;
        return next;
    }
    SettingsResult set_automatic_send(bool enabled) override
    {
        automatic_changes.push_back(enabled);
        return next;
    }
    SettingsResult apply_settings(const ReportingSettingsDraft& draft) override
    {
        applied.push_back(draft);
        return next;
    }
};

[[nodiscard]] ReportRow row(std::uint64_t id, const char* origin, bool eligible, const char* state)
{
    ReportRow made{};
    made.id = id;
    made.utc = "2026-11-23 22:10";
    made.source = "NORTH";
    made.origin = origin;
    made.frequency = "7102000";
    made.preview = std::string{"[HFLINK] heard "} + origin;
    made.state = state;
    made.detail = "exact host detail";
    made.live_eligible = eligible;
    return made;
}

int check_workspace()
{
    RecordingReportingCommands commands{};
    ReportingWorkspace workspace(commands);

    auto* table = workspace.findChild<QTableWidget*>(QStringLiteral("reportingTable"));
    auto* preview = workspace.findChild<QPlainTextEdit*>(QStringLiteral("reportingPreview"));
    auto* provenance = workspace.findChild<QLabel*>(QStringLiteral("reportingProvenance"));
    auto* counters = workspace.findChild<QLabel*>(QStringLiteral("reportingCounters"));
    auto* transport = workspace.findChild<QLabel*>(QStringLiteral("reportingTransport"));
    auto* send = workspace.findChild<QPushButton*>(QStringLiteral("reportingSendSelected"));
    auto* send_reason = workspace.findChild<QLabel*>(QStringLiteral("reportingSendReason"));
    auto* disable = workspace.findChild<QPushButton*>(QStringLiteral("reportingDisable"));
    auto* automatic = workspace.findChild<QCheckBox*>(QStringLiteral("reportingAutomaticSend"));
    auto* command_error = workspace.findChild<QLabel*>(QStringLiteral("reportingError"));
    if (!table || !preview || !provenance || !counters || !transport || !send || !send_reason || !disable || !automatic || !command_error)
    {
        return fail("Reporting workspace widgets were not found by object name.");
    }
    if (send->isEnabled() || disable->isEnabled() || automatic->isChecked() ||
        disable->text() != QStringLiteral("Stop reporting for this session"))
    {
        return fail("Controls were enabled before any snapshot allowed them.");
    }

    ReportingPanelSnapshot snapshot{};
    snapshot.rows = {row(11U, "BRAVO", true, "queued"), row(12U, "KILO", false, "replayed - not eligible"), row(13U, "LIMA", true, "HTTP accepted")};
    snapshot.queued = 1U;
    snapshot.sent_http = 1U;
    snapshot.rejected = 2U;
    snapshot.unknown = 3U;
    snapshot.automatic_skipped = 4U;
    snapshot.transport_loaded = true;
    snapshot.can_send_one = true;
    snapshot.can_disable = true;
    snapshot.send_reason = "Hold a confirmed channel to send.";
    workspace.apply_snapshot(snapshot);

    if (table->rowCount() != 3 || table->item(2, 4)->text() != QStringLiteral("HTTP accepted"))
    {
        return fail("The host's rows and state wording did not render verbatim.");
    }
    if (!counters->text().contains(QStringLiteral("HTTP accepted (not published): 1")) || counters->text().contains(QStringLiteral("Published")) ||
        !counters->text().contains(QStringLiteral("Automatic reports skipped: 4")))
    {
        return fail("Counters claimed more than HTTP acceptance.");
    }
    if (!transport->text().contains(QStringLiteral("loaded")))
    {
        return fail("Transport state was not truthful.");
    }

    auto remembered = snapshot;
    remembered.settings.automatic_send = true;
    workspace.apply_snapshot(remembered);
    if (!automatic->isChecked() || !commands.automatic_changes.empty() || !commands.sent.empty())
    {
        return fail("Refreshing the remembered option sent a command or lost its checked value.");
    }
    automatic->click();
    if (automatic->isChecked() || commands.automatic_changes != std::vector<bool>{false} || !commands.sent.empty())
    {
        return fail("The checkbox did not send exactly one preference command.");
    }
    commands.next = {false, "Preferences could not be saved."};
    automatic->click();
    if (automatic->isChecked() || commands.automatic_changes != std::vector<bool>{false, true} ||
        command_error->text() != QStringLiteral("Preferences could not be saved."))
    {
        return fail("A rejected preference was presented as applied.");
    }
    commands.next = {true, {}};

    // Selection shows the exact preview and provenance; an INELIGIBLE row
    // keeps Send off even while the host allows sending, with the host's
    // reason shown verbatim.
    table->setCurrentCell(1, 0);
    if (preview->toPlainText() != QStringLiteral("[HFLINK] heard KILO") || !provenance->text().contains(QStringLiteral("KILO")) || send->isEnabled() ||
        send_reason->text() != QStringLiteral("Hold a confirmed channel to send."))
    {
        return fail("The ineligible selection did not gate Send with the host's reason.");
    }

    // An eligible selection sends EXACTLY the selected id, once.
    table->setCurrentCell(0, 0);
    if (!send->isEnabled() || !send_reason->text().isEmpty())
    {
        return fail("An eligible selection did not free Send.");
    }
    send->click();
    if (commands.sent != std::vector<std::uint64_t>{11U})
    {
        return fail("Send did not carry exactly the selected report id.");
    }

    // A refresh with reordered rows keeps the selection BY ID.
    auto reordered = snapshot;
    reordered.rows = {row(13U, "LIMA", true, "HTTP accepted"), row(11U, "BRAVO", true, "queued"), row(14U, "MIKE", true, "queued")};
    workspace.apply_snapshot(reordered);
    if (table->currentRow() != 1 || preview->toPlainText() != QStringLiteral("[HFLINK] heard BRAVO"))
    {
        return fail("The refresh did not preserve the selection by id.");
    }

    // A selected report that leaves the window clears honestly: no send.
    auto gone = reordered;
    gone.rows = {row(13U, "LIMA", true, "HTTP accepted")};
    workspace.apply_snapshot(gone);
    if (table->currentRow() >= 0 || send->isEnabled() || !preview->toPlainText().isEmpty())
    {
        return fail("A vanished selection left a stale preview or an armed Send.");
    }

    // Disable goes through its own typed command; the host still gates it.
    disable->click();
    if (commands.disables != 1)
    {
        return fail("Disable did not reach the typed command exactly once.");
    }
    auto locked = gone;
    locked.can_disable = false;
    locked.can_send_one = false;
    workspace.apply_snapshot(locked);
    if (disable->isEnabled() || send->isEnabled())
    {
        return fail("Host gating did not disable the controls.");
    }
    return 0;
}

int check_settings_page()
{
    RecordingReportingCommands commands{};
    SettingsResult next{true, {}};
    ReportingSettingsPage page(
        [&commands, &next](const ReportingSettingsDraft& draft)
        {
            commands.applied.push_back(draft);
            return next;
        });

    auto* reporter = page.findChild<QLineEdit*>(QStringLiteral("reportingSettingsReporter"));
    auto* marker = page.findChild<QLineEdit*>(QStringLiteral("reportingSettingsMarker"));
    auto* endpoint = page.findChild<QLabel*>(QStringLiteral("reportingSettingsEndpoint"));
    auto* error = page.findChild<QLabel*>(QStringLiteral("reportingSettingsError"));
    auto* apply = page.findChild<QPushButton*>(QStringLiteral("reportingSettingsApply"));
    auto* cancel = page.findChild<QPushButton*>(QStringLiteral("reportingSettingsCancel"));
    if (!reporter || !marker || !endpoint || !error || !apply || !cancel)
    {
        return fail("Reporting settings widgets were not found by object name.");
    }

    // The endpoint is a read-only fact - a label with the fixed URL, and no
    // credential fields exist anywhere on the page.
    if (endpoint->text() != QStringLiteral("https://hflink.net/log/postit.php") || page.findChildren<QLineEdit*>().size() != 2)
    {
        return fail("The endpoint was editable, wrong, or extra input fields exist.");
    }

    page.open_draft({"KG7HF", "modem-terminal", true});
    if (page.draft() != ReportingSettingsDraft{"KG7HF", "modem-terminal"})
    {
        return fail("open_draft did not load the saved copy.");
    }

    reporter->setText(QStringLiteral("NOCALL"));
    cancel->click();
    if (page.draft().reporter != "KG7HF")
    {
        return fail("Cancel did not restore the opened draft.");
    }

    marker->setText(QStringLiteral("field day"));
    next = {false, "The reporter callsign is not set."};
    apply->click();
    if (commands.applied.size() != 1U || commands.applied.front().marker != "field day" || !error->isVisibleTo(&page) || !error->text().contains(QStringLiteral("not set")) ||
        page.draft().marker != "field day")
    {
        return fail("A refused apply lost the draft or hid the host's reason.");
    }
    next = {true, {}};
    apply->click();
    cancel->click();
    if (commands.applied.size() != 2U || error->isVisibleTo(&page) || page.draft().marker != "field day")
    {
        return fail("A successful apply did not become the Cancel baseline.");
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
