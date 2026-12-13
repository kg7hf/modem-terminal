/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_settings_dialog.hpp"
#include "settings_editor_style.hpp"

#include "ale_plan_view.hpp"
#include "amd_presets_page.hpp"
#include "contact_directory_page.hpp"
#include "radio_settings_page.hpp"
#include "logging_settings_page.hpp"
#include "reporting_settings_page.hpp"

#include "audio_setup_view.hpp"
#include "modem/m141/modulation/ale_tx_render.hpp"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <string_view>
#include <utility>

namespace modem_app::terminal
{
namespace
{

QString settings_text(const char* text)
{
    return QCoreApplication::translate("StationSettingsDialog", text);
}

QString display_text(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QLabel* description(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

} // namespace

StationSettingsDialog::StationSettingsDialog(ApplyStationSettings apply, QWidget* parent, AudioPanelCommands* audio, StationPanelCommands* station, RadioPanelCommands radio, ApplyContacts contacts,
                                             ApplyPresets presets, ApplyLogging logging, ApplyReporting reporting, ApplyAnswerPolicy answer, bool deferred_station_saves)
    : QDialog(parent), mApply(std::move(apply)), mAnswerApply(std::move(answer)), mDeferredStationSaves{deferred_station_saves}, mProfileName(new QLineEdit(this)), mOwnAddress(new QLineEdit(this)),
      mSoundingDuration(new QSpinBox(this)), mCallScanDuration(new QSpinBox(this)), mApplyReason(description({}, this)), mFeedback(description({}, this)),
      mApplyButton(new QPushButton(settings_text("Apply"), this)), mStationCommands(station)
{
    setObjectName(QStringLiteral("terminalSettingsDialog"));
    setWindowTitle(settings_text("Settings"));
    setWindowModality(Qt::WindowModal);
    setStyleSheet(QString::fromLatin1(settings_editor_style));
    resize(760, 560);
    setMinimumSize(580, 420);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 18, 18, 16);
    layout->setSpacing(12);
    auto* heading = description(settings_text("Application and station settings"), this);
    heading->setObjectName(QStringLiteral("stationSettingsHeading"));
    layout->addWidget(heading);

    auto* body = new QHBoxLayout;
    auto* navigation = new QTreeWidget(this);
    navigation->setObjectName(QStringLiteral("stationSettingsNavigation"));
    navigation->setHeaderHidden(true);
    navigation->setRootIsDecorated(false);
    navigation->setMinimumWidth(145);
    navigation->setMaximumWidth(185);
    new QTreeWidgetItem(navigation, {settings_text("Application")});
    auto* station_item = new QTreeWidgetItem(navigation, {settings_text("ALE station")});
    auto* pages = new QStackedWidget(this);
    pages->setObjectName(QStringLiteral("stationSettingsPages"));

    auto* application_page = new QWidget(pages);
    auto* application_layout = new QVBoxLayout(application_page);
    application_layout->setContentsMargins(0, 0, 0, 0);
    auto* defaults = new QGroupBox(settings_text("Application defaults"), application_page);
    auto* defaults_layout = new QVBoxLayout(defaults);
    defaults_layout->addWidget(description(settings_text("Station settings and operating policies are saved here. Configure PC Audio and Radio using Setup on their own tabs."), defaults));
    defaults_layout->addWidget(description(settings_text("Opening Settings does not connect devices or start audio. Select the settings page in the navigation tree."), defaults));
    application_layout->addWidget(defaults);
    application_layout->addStretch();
    pages->addWidget(application_page);

    auto* station_scroll = new QScrollArea(pages);
    // The scroll viewport and page back the group titles: style them in the
    // approved light palette or the OS dark theme bleeds through behind them.
    station_scroll->setObjectName(QStringLiteral("stationSettingsScroll"));
    station_scroll->setFrameShape(QFrame::NoFrame);
    station_scroll->setWidgetResizable(true);
    auto* station_page = new QWidget(station_scroll);
    station_page->setObjectName(QStringLiteral("stationSettingsPage"));
    auto* station_layout = new QVBoxLayout(station_page);
    station_layout->setContentsMargins(0, 0, 4, 0);
    station_layout->setSpacing(12);
    auto* identity = new QGroupBox(settings_text("Station identity"), station_page);
    auto* identity_form = new QFormLayout(identity);
    identity_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mProfileName->setObjectName(QStringLiteral("stationProfileName"));
    mOwnAddress->setObjectName(QStringLiteral("stationOwnAddress"));
    identity_form->addRow(settings_text("Profile name"), mProfileName);
    identity_form->addRow(settings_text("Own ALE address / callsign"), mOwnAddress);
    identity_form->addRow(description(settings_text("1-15 uppercase letters or digits for this individual station. Nets and groups are configured separately."), identity));
    station_layout->addWidget(identity);

    auto* calling = new QGroupBox(settings_text("Calling"), station_page);
    auto* calling_form = new QFormLayout(calling);
    calling_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mCallScanDuration->setObjectName(QStringLiteral("stationCallScanDuration"));
    mCallScanDuration->setRange(static_cast<int>(::modem::m141::ale_min_call_scan_duration_s), static_cast<int>(::modem::m141::ale_max_call_scan_duration_s));
    mCallScanDuration->setValue(static_cast<int>(::modem::m141::ale_default_call_scan_duration_s));
    calling_form->addRow(settings_text("Call scan time (s)"), mCallScanDuration);
    calling_form->addRow(description(settings_text("Repeat the calling address long enough to cover the other station's scan. The full call includes additional address/message time; replies are unchanged."), calling));
    station_layout->addWidget(calling);

    // The link inactivity timeout: a field of the station's settings record. The
    // station runs the timer; this page only edits the value.
    auto* linking = new QGroupBox(settings_text("Link"), station_page);
    auto* linking_form = new QFormLayout(linking);
    linking_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mLinkTimeoutEnabled = new QCheckBox(settings_text("End a link that carries no ALE traffic"), linking);
    mLinkTimeoutEnabled->setObjectName(QStringLiteral("stationLinkTimeoutEnabled"));
    mLinkTimeoutEnabled->setChecked(true);
    mLinkTimeout = new QSpinBox(linking);
    mLinkTimeout->setObjectName(QStringLiteral("stationLinkTimeout"));
    mLinkTimeout->setRange(1, static_cast<int>(station_max_link_timeout_s));
    mLinkTimeout->setValue(static_cast<int>(station_default_link_timeout_s));
    mLinkTimeoutReason = description({}, linking);
    mLinkTimeoutReason->setObjectName(QStringLiteral("stationLinkTimeoutReason"));
    linking_form->addRow(mLinkTimeoutEnabled);
    linking_form->addRow(settings_text("Link timeout (s)"), mLinkTimeout);
    linking_form->addRow(description(settings_text("Only ALE traffic with the linked station restarts the timeout. Voice, a data waveform and a key from the radio's front panel are not "
                                                   "seen and do not restart it: for a link used for voice, set a longer timeout or switch it off. A change applies from the next link."),
                                     linking));
    linking_form->addRow(mLinkTimeoutReason);
    station_layout->addWidget(linking);
    set_link_timeout_state({});

    auto* sounding = new QGroupBox(settings_text("Sounding"), station_page);
    auto* sounding_form = new QFormLayout(sounding);
    sounding_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mSoundingDuration->setObjectName(QStringLiteral("stationSoundingDuration"));
    mSoundingDuration->setRange(static_cast<int>(::modem::m141::ale_min_sounding_duration_s), static_cast<int>(::modem::m141::ale_max_sounding_duration_s));
    mSoundingDuration->setValue(static_cast<int>(::modem::m141::ale_default_sounding_duration_s));
    sounding_form->addRow(settings_text("Sounding duration (s)"), mSoundingDuration);
    sounding_form->addRow(description(settings_text("Target duration for both TWAS and TIS. Completing the repeated address may extend the audio by less than 2 seconds. Radio preparation is not included."), sounding));
    station_layout->addWidget(sounding);

    if (mAnswerApply)
    {
        // The automatic-answer PREFERENCE (V1-03), persisted on its own.
        // Applying only this never reconfigures the identity or the plan,
        // never tears down a link and never arms TX; the gates it rides
        // behind are the existing ones.
        auto* answering = new QGroupBox(settings_text("Automatic answer"), station_page);
        auto* answering_layout = new QVBoxLayout(answering);
        mAutoAnswer = new QCheckBox(settings_text("Answer incoming calls automatically (when TX is enabled and permitted)"), answering);
        mAutoAnswer->setObjectName(QStringLiteral("stationAutoAnswer"));
        mAutoAnswer->setChecked(true); // the default every existing profile already has
        answering_layout->addWidget(mAutoAnswer);
        answering_layout->addWidget(description(settings_text("Turning this off never hides a received call - it only stops the automatic reply. "
                                                              "Manual Call and Sound keep their own transmit permissions, and the Disable TX blocks both."),
                                                answering));
        station_layout->addWidget(answering);
    }

    auto* unavailable = new QGroupBox(settings_text("Channels, devices and policy"), station_page);
    auto* unavailable_layout = new QVBoxLayout(unavailable);
    // Honest only while the typed station service is genuinely absent; with
    // it bound, channel editing has its own page and this explainer says so.
    unavailable_layout->addWidget(description(station != nullptr
        ? settings_text("Channels and the scan list are edited on the ALE channel plan page. Transmit permission and sounding are operated from the ALE operator view.")
        : settings_text("Channel and scan-list editing are not available yet.\nRadio controls are unavailable for file replay.\nTransmit, automatic replies and scheduled sounding are unavailable in receive-only replay."), unavailable));
    station_layout->addWidget(unavailable);
    station_layout->addStretch();
    station_scroll->setWidget(station_page);
    pages->addWidget(station_scroll);

    if (station != nullptr)
    {
        new QTreeWidgetItem(navigation, {settings_text("ALE channel plan")});
        // The page owns its scrollable content and fixed action footer.
        mPlanView = new AlePlanView(*station, pages);
        pages->addWidget(mPlanView);
    }

    if (radio.apply_setup)
    {
        // The Radio tab's port and speed settings live here: the same
        // controller surface accepts the setup, only at its checked stopped
        // boundary, and revalidates at Apply.
        new QTreeWidgetItem(navigation, {settings_text("Radio")});
        // Each page keeps its actions outside its own content scroll area.
        mRadioPage = new RadioSettingsPage(std::move(radio.apply_setup), pages);
        // The page ships no palette of its own: the dialog's scoped rules
        // paint it, and the attribute makes the page background take effect.
        mRadioPage->setAttribute(Qt::WA_StyledBackground, true);
        pages->addWidget(mRadioPage);
    }

    if (audio != nullptr)
    {
        new QTreeWidgetItem(navigation, {settings_text("Audio")});
        mAudioSetup = new AudioSetupView(*audio, pages);
        pages->addWidget(mAudioSetup);
    }

    if (contacts)
    {
        mContactsItem = new QTreeWidgetItem(navigation, {settings_text("ALE contacts")});
        mContactsPage = new ContactDirectoryPage(std::move(contacts), pages);
        pages->addWidget(mContactsPage);
    }
    mNavigation = navigation;
    if (presets)
    {
        new QTreeWidgetItem(navigation, {settings_text("AMD presets")});
        mPresetsPage = new AmdPresetsPage(std::move(presets), pages);
        pages->addWidget(mPresetsPage);
    }

    if (logging)
    {
        new QTreeWidgetItem(navigation, {settings_text("Logging")});
        mLoggingPage = new LoggingSettingsPage(std::move(logging), pages);
        pages->addWidget(mLoggingPage);
    }

    if (reporting)
    {
        new QTreeWidgetItem(navigation, {settings_text("Reporting")});
        mReportingPage = new ReportingSettingsPage(std::move(reporting), pages);
        pages->addWidget(mReportingPage);
    }

    body->addWidget(navigation);
    body->addWidget(pages, 1);
    layout->addLayout(body, 1);

    mApplyReason->setObjectName(QStringLiteral("stationSettingsApplyReason"));
    mFeedback->setObjectName(QStringLiteral("stationSettingsFeedback"));
    layout->addWidget(mApplyReason);
    layout->addWidget(mFeedback);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    // Return in a field must never activate a default button: an accidental
    // Cancel would silently discard the draft. Apply stays an explicit click.
    buttons->button(QDialogButtonBox::Cancel)->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(false);
    mApplyButton->setObjectName(QStringLiteral("stationSettingsApply"));
    mApplyButton->setAutoDefault(false);
    buttons->addButton(mApplyButton, QDialogButtonBox::ApplyRole);
    connect(mApplyButton, &QPushButton::clicked, this, &StationSettingsDialog::apply_draft);
    // The Apply gate follows the drafts LIVE, so an answer-only change can
    // enable it while the station itself is busy - and a station edit
    // re-engages the station gate at once.
    connect(mProfileName, &QLineEdit::textChanged, this, [this](const QString&) { refresh_apply_enabled(); });
    connect(mOwnAddress, &QLineEdit::textChanged, this, [this](const QString&) { refresh_apply_enabled(); });
    connect(mSoundingDuration, &QSpinBox::valueChanged, this, [this](int) { refresh_apply_enabled(); });
    connect(mCallScanDuration, &QSpinBox::valueChanged, this, [this](int) { refresh_apply_enabled(); });
    connect(mLinkTimeoutEnabled, &QCheckBox::toggled, this,
            [this](bool enabled)
            {
                mLinkTimeout->setEnabled(enabled && mLinkTimeoutState.available);
                refresh_apply_enabled();
            });
    connect(mLinkTimeout, &QSpinBox::valueChanged, this, [this](int) { refresh_apply_enabled(); });

    if (mAutoAnswer != nullptr)
    {
        connect(mAutoAnswer, &QCheckBox::toggled, this, [this](bool) { refresh_apply_enabled(); });
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &StationSettingsDialog::reject);
    layout->addWidget(buttons);
    connect(navigation, &QTreeWidget::currentItemChanged, this,
        [this, navigation, pages, station_item, buttons](QTreeWidgetItem* current, QTreeWidgetItem*)
        {
            const int index = navigation->indexOfTopLevelItem(current);
            if (index >= 0)
            {
                pages->setCurrentIndex(index);
                const bool station = current == station_item;
                mApplyButton->setVisible(station);
                mApplyReason->setVisible(station);
                mFeedback->setVisible(station);
                buttons->button(QDialogButtonBox::Cancel)->setText(station ? settings_text("Cancel") : settings_text("Close"));
            }
        });
    navigation->setCurrentItem(station_item);
    set_apply_state({});
}

void StationSettingsDialog::open_logging_draft(const LoggingPanelSnapshot& snapshot)
{
    if (mLoggingPage != nullptr)
    {
        mLoggingPage->open_draft(snapshot);
    }
}

void StationSettingsDialog::open_reporting_draft(const ReportingSettingsDraft& saved)
{
    if (mReportingPage != nullptr)
    {
        mReportingPage->open_draft(saved);
    }
}

void StationSettingsDialog::update_logging_availability(const LoggingPanelSnapshot& snapshot)
{
    if (mLoggingPage != nullptr)
    {
        mLoggingPage->update_apply_state(snapshot.can_apply, snapshot.apply_reason);
    }
}

void StationSettingsDialog::reset_fields(const StationDraft& draft)
{
    mProfileName->setText(display_text(draft.profile_name));
    mOwnAddress->setText(display_text(draft.own_address));
    mSoundingDuration->setValue(static_cast<int>(draft.sounding_duration_s));
    mCallScanDuration->setValue(static_cast<int>(draft.call_scan_duration_s));
    // 0 is no timeout: the box is cleared and the seconds field shows the default
    // the operator would start from.
    const bool timed = draft.link_timeout_s != 0U;
    mLinkTimeoutEnabled->setChecked(timed);
    mLinkTimeout->setValue(static_cast<int>(timed ? draft.link_timeout_s : station_default_link_timeout_s));
    mLinkTimeout->setEnabled(timed && mLinkTimeoutState.available);
}

void StationSettingsDialog::set_link_timeout_state(const ActionState& state)
{
    mLinkTimeoutState = state;
    mLinkTimeoutEnabled->setEnabled(state.available);
    mLinkTimeout->setEnabled(state.available && mLinkTimeoutEnabled->isChecked());
    mLinkTimeoutReason->setText(state.available ? QString{} : state.reason.empty() ? settings_text("The link timeout cannot be changed on this station.") : display_text(state.reason));
    mLinkTimeoutReason->setVisible(!state.available);
}

void StationSettingsDialog::open_draft(const StationDraft& draft, const ActionState& apply_state, const AudioPanelSnapshot* audio, std::string_view warning, const ActionState& link_timeout)
{
    set_link_timeout_state(link_timeout);
    set_apply_state(apply_state);
    if (isVisible())
    {
        raise();
        activateWindow();
        return;
    }
    if (!mPendingStation)
    {
        mApplied = draft;
        mStationRetry = !warning.empty();
    }
    reset_fields(mPendingStation.value_or(draft));
    show_feedback(mSaving ? settings_text("Saving settings...") : display_text(warning), !mSaving && !warning.empty());
    open();
    if (audio != nullptr && mAudioSetup != nullptr)
    {
        mAudioSetup->open_draft(*audio);
    }
    if (mProfileName->isVisible())
    {
        mProfileName->setFocus();
    }
}

void StationSettingsDialog::open_operator_tools(const std::vector<AleContact>& contacts, const std::vector<AmdPreset>& presets,
                                                 std::string_view contact_warning, std::string_view preset_warning)
{
    if (mContactsPage != nullptr)
    {
        mContactsPage->open_draft(contacts, contact_warning);
    }
    if (mPresetsPage != nullptr)
    {
        mPresetsPage->open_draft(presets, preset_warning);
    }
}

void StationSettingsDialog::open_contacts_prefill(std::string_view address)
{
    if (mContactsPage == nullptr || mContactsItem == nullptr || mNavigation == nullptr)
    {
        return;
    }
    mNavigation->setCurrentItem(mContactsItem); // the navigation switch shows the page
    mContactsPage->prefill_new_contact(address);
    if (!isVisible())
    {
        open();
    }
    raise();
    activateWindow();
}

void StationSettingsDialog::update_audio(const AudioPanelSnapshot& current, const AudioPanelSnapshot*)
{
    if (mAudioSetup != nullptr && isVisible())
    {
        mAudioSetup->update_snapshot(current);
    }
}

void StationSettingsDialog::set_apply_state(const ActionState& apply_state)
{
    mApplyState = apply_state;
    refresh_apply_enabled();
    const auto reason = !mApply ? settings_text("Station settings are unavailable.")
                              : !apply_state.available ? (apply_state.reason.empty() ? settings_text("Stop replay before applying station settings.") : display_text(apply_state.reason))
                                                       : settings_text("Changes stay in memory for this application session.");
    mApplyReason->setText(reason);
}

StationDraft StationSettingsDialog::field_draft() const
{
    auto draft = mApplied;
    draft.profile_name = mProfileName->text().toUtf8().toStdString();
    draft.own_address = mOwnAddress->text().toUtf8().toStdString();
    draft.sounding_duration_s = static_cast<std::uint32_t>(mSoundingDuration->value());
    draft.call_scan_duration_s = static_cast<std::uint32_t>(mCallScanDuration->value());
    // A control that is not available edits nothing: the draft keeps the value it was opened with.
    if (mLinkTimeoutState.available)
    {
        draft.link_timeout_s = mLinkTimeoutEnabled->isChecked() ? static_cast<std::uint32_t>(mLinkTimeout->value()) : 0U;
    }
    return draft;
}

void StationSettingsDialog::refresh_apply_enabled()
{
    // The station gate as always - plus the answer-only exception: the
    // preference stays appliable during a scan or exchange, because applying
    // it reconfigures nothing. Any dirty identity or duration field retains
    // the full station gate.
    const bool station_gate = mApplyState.available && static_cast<bool>(mApply);
    const bool station_dirty = mStationRetry || !(field_draft() == mApplied);
    const bool answer_dirty = (mAutoAnswer != nullptr) && mAnswerApply && (mAnswerRetry || mAutoAnswer->isChecked() != mAnswerApplied.auto_answer);
    mApplyButton->setEnabled(!mSaving && (station_gate || (answer_dirty && !station_dirty)));
}

void StationSettingsDialog::open_station_plan(const StationPlanDraft& plan, const StationActionState& configure_state,
                                              const StationPlanPersistence& persistence)
{
    if (mPlanView != nullptr)
    {
        mPlanAwaitingSnapshot = false;
        mPlanView->open_plan(plan, configure_state);
        mPlanView->update_persistence(plan, persistence);
    }
}

void StationSettingsDialog::await_station_plan()
{
    if (mPlanView != nullptr)
    {
        mPlanAwaitingSnapshot = true;
        mPlanView->await_plan();
    }
}

void StationSettingsDialog::refresh_station_plan(const StationPanelSnapshot& snapshot)
{
    if (mPlanView == nullptr)
    {
        return;
    }
    const auto& configure = snapshot.actions[static_cast<std::size_t>(StationAction::configure_channels)];
    if (mPlanAwaitingSnapshot)
    {
        open_station_plan(snapshot.plan, configure, snapshot.plan_persistence);
        return;
    }
    mPlanView->set_configure_state(configure);
    mPlanView->update_persistence(snapshot.plan, snapshot.plan_persistence);
}

void StationSettingsDialog::update_station_availability(const StationActionState& configure_state)
{
    // Eligibility only: while the dialog is open the edited plan draft is
    // the operator's and is never rebuilt by a snapshot tick.
    if (mPlanView != nullptr)
    {
        mPlanView->set_configure_state(configure_state);
    }
}

void StationSettingsDialog::open_radio_draft(const RadioSetupDraft& applied, const ActionState& apply_state)
{
    if (mRadioPage != nullptr)
    {
        mRadioPage->open_draft(applied, apply_state);
    }
}

void StationSettingsDialog::update_radio_availability(const ActionState& apply_state)
{
    // Eligibility only; an ordinary snapshot refresh never touches edits.
    if (mRadioPage != nullptr)
    {
        mRadioPage->set_apply_state(apply_state);
    }
}

void StationSettingsDialog::set_radio_models(std::vector<RadioModelChoice> models)
{
    if (mRadioPage != nullptr)
    {
        mRadioPage->set_models(std::move(models));
    }
}

void StationSettingsDialog::set_radio_ports(const std::vector<std::string>& ports, const std::string& error)
{
    if (mRadioPage != nullptr)
    {
        mRadioPage->set_available_ports(ports, error);
    }
}

void StationSettingsDialog::show_feedback(const QString& message, bool error)
{
    mFeedback->setStyleSheet(error ? QStringLiteral("color: #a62d25;") : QStringLiteral("color: #005952;"));
    mFeedback->setText(message);
}

bool StationSettingsDialog::submit_station_draft(const StationDraft& draft)
{
    if (!mApplyState.available || !mApply)
    {
        return false;
    }
    const auto result = mApply(draft);
    if (!result.applied)
    {
        mSubmissionError = result.error.empty() ? settings_text("Settings could not be applied. Review the draft and try again.") : display_text(result.error);
        show_feedback(mSubmissionError, true);
        return false;
    }
    if (mDeferredStationSaves)
    {
        mPendingStation = draft;
    }
    else
    {
        mApplied = draft;
        mStationRetry = false;
    }
    return true;
}

bool StationSettingsDialog::submit_answer_draft(const AnswerPolicyDraft& draft)
{
    const auto result = mAnswerApply(draft);
    if (!result.applied)
    {
        mSubmissionError = result.error.empty() ? settings_text("The automatic-answer preference could not be saved.") : display_text(result.error);
        show_feedback(mSubmissionError, true);
        return false;
    }
    if (mDeferredStationSaves)
    {
        mPendingAnswer = draft;
    }
    else
    {
        mAnswerApplied = draft;
        mAnswerRetry = false;
    }
    return true;
}

void StationSettingsDialog::apply_draft()
{
    if (mSaving)
    {
        return;
    }
    const auto draft = field_draft();
    const bool station_changed = mStationRetry || !(draft == mApplied);
    const bool answer_changed = (mAutoAnswer != nullptr) && mAnswerApply && (mAnswerRetry || mAutoAnswer->isChecked() != mAnswerApplied.auto_answer);
    mSubmissionError.clear();

    // An answer-only change never goes through the station reconfiguration gate.
    if (station_changed && !submit_station_draft(draft))
    {
        return;
    }
    if (answer_changed)
    {
        static_cast<void>(submit_answer_draft({mAutoAnswer->isChecked()}));
    }
    mSaving = mPendingStation.has_value() || mPendingAnswer.has_value();
    if (mSubmissionError.isEmpty() && (station_changed || answer_changed))
    {
        show_feedback(mSaving ? settings_text("Saving settings...") : settings_text("Settings applied."), false);
    }
    refresh_apply_enabled();
}

void StationSettingsDialog::update_station_save(bool saving, std::string_view identity_error, std::string_view answer_error)
{
    if (!mDeferredStationSaves)
    {
        return;
    }
    mSaving = saving;
    refresh_apply_enabled();
    if (saving || (!mPendingStation && !mPendingAnswer))
    {
        return;
    }
    auto error = mSubmissionError;
    const auto append_error = [&error](std::string_view text)
    {
        if (!text.empty())
        {
            if (!error.isEmpty())
            {
                error += QLatin1Char('\n');
            }
            error += display_text(text);
        }
    };
    if (mPendingStation)
    {
        mStationRetry = !identity_error.empty();
        if (!mStationRetry)
        {
            mApplied = *mPendingStation;
        }
        append_error(identity_error);
        mPendingStation.reset();
    }
    if (mPendingAnswer)
    {
        mAnswerRetry = !answer_error.empty();
        if (!mAnswerRetry)
        {
            mAnswerApplied = *mPendingAnswer;
        }
        append_error(answer_error);
        mPendingAnswer.reset();
    }
    // Do not reset_fields here: the operator may already be editing the next draft.
    show_feedback(error.isEmpty() ? settings_text("Settings applied.") : error, !error.isEmpty());
    refresh_apply_enabled();
}

void StationSettingsDialog::open_answer_policy(const AnswerPolicyDraft& saved, std::string_view load_warning)
{
    if (!mPendingAnswer)
    {
        mAnswerApplied = saved;
        mAnswerRetry = !load_warning.empty();
    }
    if (mAutoAnswer != nullptr)
    {
        mAutoAnswer->setChecked(mPendingAnswer.value_or(saved).auto_answer);
    }

    // A preference that could NOT be loaded is said where the operator will
    // change it, never silently presented as a choice they made.
    if (!mSaving && !load_warning.empty())
    {
        show_feedback(display_text(load_warning), true);
    }

    refresh_apply_enabled();
}

void StationSettingsDialog::reject()
{
    reset_fields(mApplied);

    if (mAutoAnswer != nullptr)
    {
        mAutoAnswer->setChecked(mAnswerApplied.auto_answer); // Cancel restores the applied copy
    }

    refresh_apply_enabled();
    mFeedback->clear();
    // An admitted discovery remains pending if Settings closes. A reopened
    // draft can consume its result without issuing another query.
    QDialog::reject();
}

} // namespace modem_app::terminal
