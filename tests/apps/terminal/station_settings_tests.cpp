/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST04B: focused acceptance for the station Settings dialog alone. The apply
// callback is captured here; no provider, module or window code is involved.
#include "station_settings_dialog.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>

#include <cstdio>
#include <optional>
#include <vector>

namespace
{

using modem_app::terminal::ActionState;
using modem_app::terminal::AnswerPolicyDraft;
using modem_app::terminal::ApplyStationSettings;
using modem_app::terminal::SettingsResult;
using modem_app::terminal::StationDraft;
using modem_app::terminal::StationSettingsDialog;

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

struct Harness
{
    std::vector<StationDraft> received{};
    SettingsResult next{true, {}};

    [[nodiscard]] ApplyStationSettings callback()
    {
        return [this](const StationDraft& draft)
        {
            received.push_back(draft);
            return next;
        };
    }
};

struct Widgets
{
    QLineEdit* profile{};
    QLineEdit* address{};
    QSpinBox* sounding{};
    QLabel* reason{};
    QLabel* feedback{};
    QPushButton* apply{};
};

[[nodiscard]] Widgets find_widgets(StationSettingsDialog& dialog)
{
    return {dialog.findChild<QLineEdit*>(QStringLiteral("stationProfileName")),
            dialog.findChild<QLineEdit*>(QStringLiteral("stationOwnAddress")),
            dialog.findChild<QSpinBox*>(QStringLiteral("stationSoundingDuration")),
            dialog.findChild<QLabel*>(QStringLiteral("stationSettingsApplyReason")),
            dialog.findChild<QLabel*>(QStringLiteral("stationSettingsFeedback")),
            dialog.findChild<QPushButton*>(QStringLiteral("stationSettingsApply"))};
}

[[nodiscard]] StationDraft live_draft()
{
    return {"Session", "KG7HF", 7102000U};
}

int check_dialog()
{
    Harness harness{};
    StationSettingsDialog dialog(harness.callback());
    const auto widgets = find_widgets(dialog);
    if (!widgets.profile || !widgets.address || !widgets.sounding || !widgets.reason || !widgets.feedback || !widgets.apply)
    {
        return fail("Settings widgets were not found by object name.");
    }

    // Opening populates the draft from the supplied live settings.
    dialog.open_draft(live_draft(), {true, {}});
    if (!dialog.isVisible() || widgets.profile->text() != QStringLiteral("Session") || widgets.address->text() != QStringLiteral("KG7HF") ||
        dialog.findChild<QLineEdit*>(QStringLiteral("stationDeclaredFrequencyHz")) != nullptr || !widgets.apply->isEnabled() ||
        widgets.sounding->value() != 30 || widgets.sounding->minimum() != 5 || widgets.sounding->maximum() != 60)
    {
        return fail("Opening did not populate the live draft with Apply available.");
    }

    // Return in a field must not activate Cancel or Apply.
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(widgets.address, &press);
    if (!dialog.isVisible() || !harness.received.empty())
    {
        return fail("Return in a field dismissed the dialog or applied the draft.");
    }

    // A rejected Apply preserves the error text and the edited draft.
    harness.next = {false, "Own address must be 1-15 uppercase letters or digits"};
    widgets.address->setText(QStringLiteral("ABC"));
    widgets.sounding->setValue(35);
    widgets.apply->click();
    if (harness.received.size() != 1U || harness.received.back().own_address != "ABC" || harness.received.back().declared_frequency_hz != std::optional<std::uint64_t>{7102000U} ||
        widgets.feedback->text() != QStringLiteral("Own address must be 1-15 uppercase letters or digits") || widgets.address->text() != QStringLiteral("ABC") ||
        harness.received.back().sounding_duration_s != 35U || widgets.sounding->value() != 35)
    {
        return fail("A rejected Apply did not preserve the controller error and draft.");
    }

    // Applying station identity preserves metadata inherited from the profile.
    harness.next = {true, {}};
    widgets.apply->click();
    if (harness.received.size() != 2U || harness.received.back().declared_frequency_hz != 7102000U ||
        harness.received.back().sounding_duration_s != 35U || widgets.feedback->text().isEmpty())
    {
        return fail("Applying station identity changed its inherited recording metadata.");
    }

    // Escape discards edits made after the successful Apply.
    widgets.address->setText(QStringLiteral("ZZ9"));
    widgets.sounding->setValue(20);
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&dialog, &escape);
    if (dialog.isVisible() || widgets.address->text() != QStringLiteral("ABC") || widgets.sounding->value() != 35)
    {
        return fail("Escape did not discard the un-applied draft back to the applied settings.");
    }

    // Reopening resets the draft to the newly supplied live settings, and an
    // unavailable Apply keeps its reason visible while the dialog is open.
    dialog.open_draft({"Bench station", "DELTA", std::nullopt}, {false, "Stop replay first"});
    if (widgets.address->text() != QStringLiteral("DELTA") || widgets.apply->isEnabled() || widgets.sounding->value() != 30 ||
        widgets.reason->text() != QStringLiteral("Stop replay first"))
    {
        return fail("Reopening did not reset to live settings with the unavailable reason.");
    }
    widgets.sounding->setValue(20);
    dialog.open_draft({"Ignored refresh", "OTHER", std::nullopt}, {false, "Stop replay first"});
    widgets.apply->click();
    if (harness.received.size() != 2U || widgets.sounding->value() != 20 || widgets.address->text() != QStringLiteral("DELTA"))
    {
        return fail("An unavailable Apply still invoked the controller.");
    }
    dialog.set_apply_state({true, {}});
    if (!widgets.apply->isEnabled() || widgets.reason->text().isEmpty() || widgets.sounding->value() != 20)
    {
        return fail("Refreshing availability while open did not re-enable Apply.");
    }
    widgets.apply->click();
    if (harness.received.size() != 3U || harness.received.back().declared_frequency_hz.has_value() ||
        harness.received.back().sounding_duration_s != 20U)
    {
        return fail("A profile without recording metadata inherited an earlier profile's value.");
    }
    return 0;
}

// V1-03: the automatic-answer preference on the ALE station page. It applies
// through its OWN callback - never the station apply - a failed save is said
// and never shown as applied, Cancel restores the applied copy, and without
// the callback the checkbox does not exist at all.
int check_answer_policy()
{
    // Without an answer callback there is no checkbox: nothing to mislead.
    {
        Harness bare{};
        StationSettingsDialog plain(bare.callback());
        if (plain.findChild<QCheckBox*>(QStringLiteral("stationAutoAnswer")) != nullptr)
        {
            return fail("The answer checkbox appeared without a callback to serve it.");
        }
    }

    Harness harness{};
    std::vector<AnswerPolicyDraft> answers{};
    SettingsResult answer_next{true, {}};
    StationSettingsDialog dialog(harness.callback(), nullptr, nullptr, nullptr, {}, {}, {}, {}, {},
                                 [&answers, &answer_next](const AnswerPolicyDraft& draft)
                                 {
                                     answers.push_back(draft);
                                     return answer_next;
                                 });
    const auto widgets = find_widgets(dialog);
    auto* box = dialog.findChild<QCheckBox*>(QStringLiteral("stationAutoAnswer"));
    if (!box || !widgets.apply || !widgets.feedback)
    {
        return fail("The answer checkbox or its page widgets were not found.");
    }

    // The saved preference opens into the checkbox; default is answering ON.
    dialog.open_draft(live_draft(), {true, {}});
    dialog.open_answer_policy(AnswerPolicyDraft{false});
    if (box->isChecked())
    {
        return fail("The saved OFF preference did not open into the checkbox.");
    }

    // An answer-only change never invokes the STATION apply - nothing is
    // reconfigured - and flows through its own callback exactly once.
    box->setChecked(true);
    widgets.apply->click();
    if (!harness.received.empty() || answers.size() != 1U || !answers.back().auto_answer)
    {
        return fail("An answer-only change reconfigured the station or did not apply.");
    }

    // A failed save is SAID, never shown as applied: the refusal keeps the
    // operator's draft, and Cancel then restores the applied copy (ON).
    answer_next = {false, "The answer preference could not be saved to disk"};
    box->setChecked(false);
    widgets.apply->click();
    if ((answers.size() != 2U) || widgets.feedback->text() != QStringLiteral("The answer preference could not be saved to disk") || box->isChecked())
    {
        return fail("A failed save was not said or lost the operator's draft.");
    }
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&dialog, &escape);
    if (!box->isChecked())
    {
        return fail("Cancel did not restore the applied answer preference.");
    }

    // THE ANSWER-ONLY LIVE APPLY (review fix): while the station apply is
    // unavailable - a scan or an exchange - an answer-only dirty draft still
    // ENABLES Apply, and applying it invokes only the answer callback. The
    // preference must not wait for the station to go idle.
    dialog.open_draft(live_draft(), {false, "Stop replay first"});
    dialog.open_answer_policy(AnswerPolicyDraft{true});
    answer_next = {true, {}};
    if (widgets.apply->isEnabled())
    {
        return fail("Apply was enabled with nothing dirty and the station unavailable.");
    }
    box->setChecked(false);
    if (!widgets.apply->isEnabled())
    {
        return fail("An answer-only dirty draft did not enable Apply while the station was busy.");
    }
    widgets.apply->click();
    if (answers.size() != 3U || answers.back().auto_answer || !harness.received.empty())
    {
        return fail("The answer-only live apply did not flow through its own callback alone.");
    }
    if (widgets.apply->isEnabled())
    {
        return fail("Apply stayed enabled after the answer-only draft was applied.");
    }

    // MIXED DIRTY RETAINS THE STATION GATE: once any identity field changes
    // too, the unavailable station blocks the whole Apply again.
    box->setChecked(true); // answer dirty again
    widgets.address->setText(QStringLiteral("BRAVO"));
    if (widgets.apply->isEnabled())
    {
        return fail("A mixed dirty draft escaped the station gate.");
    }
    widgets.apply->click();
    if (answers.size() != 3U || !harness.received.empty())
    {
        return fail("The gated mixed draft still invoked a callback.");
    }

    // Once available again, the combined change applies both, station
    // first, each exactly once.
    dialog.set_apply_state({true, {}});
    if (!widgets.apply->isEnabled())
    {
        return fail("Availability did not re-enable the mixed Apply.");
    }
    widgets.apply->click();
    if (harness.received.size() != 1U || harness.received.back().own_address != "BRAVO" || answers.size() != 4U || !answers.back().auto_answer)
    {
        return fail("A combined change did not apply both drafts exactly once.");
    }

    // The load warning is said, never silently presented as a choice.
    dialog.open_answer_policy(AnswerPolicyDraft{true}, "The saved automatic-answer preference could not be loaded; using the default (answer ON).");
    if (!widgets.feedback->text().contains(QStringLiteral("could not be loaded")))
    {
        return fail("The load failure was not said on the Settings page.");
    }
    return 0;
}

} // namespace

// The link timeout row: off or 1 to 3600 s, edited only when the station that holds
// the settings can take it.
int check_link_timeout()
{
    Harness harness{};
    StationSettingsDialog dialog(harness.callback());
    auto* enabled = dialog.findChild<QCheckBox*>(QStringLiteral("stationLinkTimeoutEnabled"));
    auto* seconds = dialog.findChild<QSpinBox*>(QStringLiteral("stationLinkTimeout"));
    auto* reason = dialog.findChild<QLabel*>(QStringLiteral("stationLinkTimeoutReason"));
    auto* address = dialog.findChild<QLineEdit*>(QStringLiteral("stationOwnAddress"));
    auto* apply = dialog.findChild<QPushButton*>(QStringLiteral("stationSettingsApply"));
    if (!enabled || !seconds || !reason || !address || !apply)
    {
        return fail("The link timeout widgets were not found by object name.");
    }

    // A station that has the setting: the draft's value shows, 1 to 3600 s.
    auto draft = live_draft();
    draft.link_timeout_s = 600U;
    dialog.open_draft(draft, {true, {}}, nullptr, {}, {true, {}});
    if (!enabled->isEnabled() || !enabled->isChecked() || !seconds->isEnabled() || seconds->value() != 600 || seconds->minimum() != 1 || seconds->maximum() != 3600 || !reason->isHidden())
    {
        return fail("An available link timeout did not show the station's value.");
    }

    // A new value is applied as that many seconds.
    seconds->setValue(45);
    apply->click();
    if (harness.received.size() != 1U || harness.received.back().link_timeout_s != 45U || harness.received.back().own_address != "KG7HF")
    {
        return fail("The link timeout was not applied as the seconds entered.");
    }

    // Switched off is 0, and the seconds field no longer edits anything.
    enabled->setChecked(false);
    if (seconds->isEnabled())
    {
        return fail("The seconds field stayed editable with the timeout switched off.");
    }
    apply->click();
    if (harness.received.size() != 2U || harness.received.back().link_timeout_s != 0U)
    {
        return fail("A switched-off link timeout was not applied as 0.");
    }
    dialog.reject();

    // A saved 0 opens switched off, with the default ready in the seconds field.
    draft.link_timeout_s = 0U;
    dialog.open_draft(draft, {true, {}}, nullptr, {}, {true, {}});
    if (enabled->isChecked() || seconds->isEnabled() || seconds->value() != 30)
    {
        return fail("A saved 0 did not open as a switched-off timeout.");
    }
    enabled->setChecked(true);
    apply->click();
    if (harness.received.size() != 3U || harness.received.back().link_timeout_s != 30U)
    {
        return fail("Switching the timeout on did not apply the default.");
    }
    dialog.reject();

    // A station that cannot take the setting: the control is disabled, the reason is
    // shown, and an Apply of another field carries the value the draft was opened with.
    draft.link_timeout_s = 600U;
    dialog.open_draft(draft, {true, {}}, nullptr, {}, {false, "This modem's firmware has no link timeout setting."});
    if (enabled->isEnabled() || seconds->isEnabled() || reason->isHidden() || reason->text() != QStringLiteral("This modem's firmware has no link timeout setting."))
    {
        return fail("An unavailable link timeout was editable, or its reason was not shown.");
    }
    address->setText(QStringLiteral("DELTA"));
    apply->click();
    if (harness.received.size() != 4U || harness.received.back().link_timeout_s != 600U || harness.received.back().own_address != "DELTA")
    {
        return fail("An unavailable link timeout did not keep the value the draft was opened with.");
    }
    dialog.reject();

    // A caller that says nothing about the setting gets the disabled control.
    dialog.open_draft(live_draft(), {true, {}});
    if (enabled->isEnabled() || seconds->isEnabled() || reason->text().isEmpty())
    {
        return fail("The link timeout was editable without the station's word that it has the setting.");
    }
    return 0;
}

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    int result = 1;
    QTimer::singleShot(0, &app,
                       [&app, &result]
                       {
                           result = check_dialog();

                           if (result == 0)
                           {
                               result = check_answer_policy();
                           }

                           if (result == 0)
                           {
                               result = check_link_timeout();
                           }

                           app.exit(result);
                       });
    static_cast<void>(app.exec());
    return result;
}
