/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_station_panel_contract.hpp"
#include "answer_policy_store.hpp"
#include "logging_panel_contract.hpp"
#include "operator_contract.hpp"
#include "radio_panel_contract.hpp"
#include "reporting_panel_contract.hpp"
#include "shared/station/amd_presets.hpp"
#include "shared/station/contact_directory.hpp"

#include <QDialog>

#include <functional>
#include <optional>
#include <string_view>
#include <vector>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;

namespace modem_app::terminal
{

class AlePlanView;
class AmdPresetsPage;
class ContactDirectoryPage;
class AudioPanelCommands;
class AudioSetupView;
class RadioSettingsPage;
class LoggingSettingsPage;
class ReportingSettingsPage;
struct AudioPanelSnapshot;

class StationSettingsDialog final : public QDialog
{
public:
    using ApplyContacts = std::function<SettingsResult(const std::vector<AleContact>&)>;
    using ApplyPresets = std::function<SettingsResult(const std::vector<AmdPreset>&)>;
    using ApplyLogging = std::function<SettingsResult(const LoggingSettingsDraft&)>;
    using ApplyReporting = std::function<SettingsResult(const ReportingSettingsDraft&)>;
    using ApplyAnswerPolicy = std::function<SettingsResult(const AnswerPolicyDraft&)>;

    explicit StationSettingsDialog(ApplyStationSettings apply, QWidget* parent = nullptr, AudioPanelCommands* audio = nullptr, StationPanelCommands* station = nullptr, RadioPanelCommands radio = {},
                                   ApplyContacts contacts = {}, ApplyPresets presets = {}, ApplyLogging logging = {}, ApplyReporting reporting = {}, ApplyAnswerPolicy answer = {},
                                   bool deferred_station_saves = false);
    // link_timeout says whether the station that holds these settings can take a
    // change of the link timeout. When it cannot, the control is disabled with the
    // reason and the draft keeps the value it was opened with.
    void open_draft(const StationDraft& draft, const ActionState& apply_state, const AudioPanelSnapshot* audio = nullptr, std::string_view warning = {}, const ActionState& link_timeout = {});
    void update_audio(const AudioPanelSnapshot& current, const AudioPanelSnapshot* previous);
    void set_apply_state(const ActionState& apply_state);
    // Deferred callbacks admit changes; this UI-thread update supplies completion.
    // Only the submitted copies advance on success. Failed copies remain retryable,
    // and edits made while saving are never replaced by a completion update.
    // Call every UI tick, including when saving has already finished before the first
    // tick; identity_error and answer_error describe the latest respective saves.
    void update_station_save(bool saving, std::string_view identity_error, std::string_view answer_error);
    void open_operator_tools(const std::vector<AleContact>& contacts, const std::vector<AmdPreset>& presets,
                             std::string_view contact_warning, std::string_view preset_warning);
    // The heard-station route: switches to the ALE contacts page, delegates
    // the prefill to it, and brings the dialog forward. A no-op when the
    // contacts page is not configured; it changes no drafts of other pages.
    void open_contacts_prefill(std::string_view address);
    // The ALE channel plan opens ONCE per dialog opening; while the dialog
    // stays open only Apply eligibility refreshes, never the edited draft.
    void open_station_plan(const StationPlanDraft& plan, const StationActionState& configure_state,
                           const StationPlanPersistence& persistence = {});
    void await_station_plan();
    void refresh_station_plan(const StationPanelSnapshot& snapshot);
    void update_station_availability(const StationActionState& configure_state);
    // The radio setup loads once when the dialog opens; an ordinary snapshot
    // refresh adjusts Apply eligibility only and preserves the edits.
    void open_radio_draft(const RadioSetupDraft& applied, const ActionState& apply_state);
    void update_radio_availability(const ActionState& apply_state);
    // The radios the controller can drive and the ports it found; forwarded
    // to the page whenever the host learns them.
    void open_logging_draft(const LoggingPanelSnapshot& snapshot);
    void update_logging_availability(const LoggingPanelSnapshot& snapshot);
    void open_reporting_draft(const ReportingSettingsDraft& saved);
    // The saved automatic-answer preference (V1-03), shown on the ALE
    // station page. Applying only this preference never reconfigures the
    // station; a refused save keeps the draft and is said, never shown as
    // applied. A non-empty `load_warning` (the controller could not LOAD the
    // saved preference and the default stands in) is shown as an error so
    // the default is never presented as the operator's own choice.
    void open_answer_policy(const AnswerPolicyDraft& saved, std::string_view load_warning = {});
    void set_radio_models(std::vector<RadioModelChoice> models);
    void set_radio_ports(const std::vector<std::string>& ports, const std::string& error = {});
    void reject() override;

private:
    void reset_fields(const StationDraft& draft);
    void set_link_timeout_state(const ActionState& state);
    void apply_draft();
    [[nodiscard]] bool submit_station_draft(const StationDraft& draft);
    [[nodiscard]] bool submit_answer_draft(const AnswerPolicyDraft& draft);
    void show_feedback(const QString& message, bool error);
    // The Apply button's live gate: the station gate as before, OR an
    // answer-only dirty draft - the preference must stay appliable during a
    // scan or exchange, while ANY dirty identity/duration field retains the
    // station gate (review fix on V1-03).
    void refresh_apply_enabled();
    [[nodiscard]] StationDraft field_draft() const;

    ApplyStationSettings mApply;
    ApplyAnswerPolicy mAnswerApply;
    StationDraft mApplied;
    AnswerPolicyDraft mAnswerApplied{};
    const bool mDeferredStationSaves;
    std::optional<StationDraft> mPendingStation{};
    std::optional<AnswerPolicyDraft> mPendingAnswer{};
    QString mSubmissionError{};
    bool mSaving{};
    bool mStationRetry{};
    bool mAnswerRetry{};
    QCheckBox* mAutoAnswer{};
    ActionState mApplyState;
    QLineEdit* const mProfileName;
    QLineEdit* const mOwnAddress;
    QSpinBox* const mSoundingDuration;
    QSpinBox* const mCallScanDuration;
    // The link inactivity timeout: off, or 1 to 3600 s.
    QCheckBox* mLinkTimeoutEnabled{};
    QSpinBox* mLinkTimeout{};
    QLabel* mLinkTimeoutReason{};
    ActionState mLinkTimeoutState{};
    QLabel* const mApplyReason;
    QLabel* const mFeedback;
    QPushButton* const mApplyButton;
    StationPanelCommands* const mStationCommands;
    AlePlanView* mPlanView{};
    bool mPlanAwaitingSnapshot{};
    ContactDirectoryPage* mContactsPage{};
    QTreeWidget* mNavigation{};
    QTreeWidgetItem* mContactsItem{};
    AmdPresetsPage* mPresetsPage{};
    RadioSettingsPage* mRadioPage{};
    LoggingSettingsPage* mLoggingPage{};
    ReportingSettingsPage* mReportingPage{};
    AudioSetupView* mAudioSetup{};
};

} // namespace modem_app::terminal
