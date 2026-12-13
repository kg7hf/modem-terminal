/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_operator_scaffold.hpp"
#include "ale_station_panel_contract.hpp"
#include "modem_panel_contract.hpp"
#include "operator_contract.hpp"
#include "shared/station/amd_presets.hpp"
#include "shared/station/contact_directory.hpp"

#include <QWidget>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>

class QAction;
class QCheckBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QTableWidget;
class QTabWidget;
class QToolButton;
class QVBoxLayout;

namespace modem_app::terminal
{

class AmdPresetPicker;
class ContactPicker;
class LocalLqaWorkspace;
struct LocalLqaHistorySnapshot;
struct ExchangeHistorySnapshot;
class ExchangeHistoryView;
class ReceivedMessagesWorkspace;

// The approved ALE operator composition: station strip, three-column workspace
// (channels/policy, heard traffic, selected-station detail) and an expandable
// developer drawer. A thin view: it renders copied OperatorSnapshot state and
// borrowed window QActions, owns every child through Qt parent ownership, and
// performs no module, device, registry or background work.
class OperatorWorkspace final : public QWidget
{
public:
    // save_heard_contact: the host's typed value-only route to the central
    // Settings > Contacts page, carrying the SELECTED heard reception's
    // origin address copied at click time. The view never saves, calls or
    // tunes; without the callback the action is absent.
    explicit OperatorWorkspace(const std::array<QAction*, operator_action_count>& actions,
                               std::function<void(const std::string&)> save_heard_contact = {}, QWidget* parent = nullptr);

    void set_snapshot(const OperatorSnapshot& snapshot);
    // Reuses the modem's copied recovery gate and existing command; no automatic
    // recovery or transport work occurs in the view.
    void set_resume_command(std::function<StationCommandResult()> resume);
    void set_modem_snapshot(const ModemPanelSnapshot& snapshot);
    void set_local_lqa_snapshot(const LocalLqaHistorySnapshot& snapshot);
    void set_exchange_snapshot(const ExchangeHistorySnapshot& snapshot);
    void set_operator_tools(std::span<const AleContact> contacts, std::span<const AmdPreset> presets);

    // Demo scaffolding seams (view-local shapes): each renders exactly what
    // it is handed and returns to its honest empty state when the input is
    // absent. set_station_snapshot below maps the frozen contract onto them.
    void set_link_state(const LinkStateView& state);
    void set_channel_plan(const std::optional<std::vector<ChannelRowView>>& plan);
    void set_peer_report(const std::optional<PeerReportView>& report);

    // Frozen ALE station panel contract: the borrowed commands outlive this
    // widget; without them every station control is disabled with the reason
    // shown. The snapshot is copied; every state and availability renders
    // from it alone, and admission feedback never claims completion.
    void set_station_commands(StationPanelCommands* commands);
    void set_station_snapshot(const StationPanelSnapshot& snapshot);


private:
    using ActivityKey = std::pair<SessionStamp, std::uint64_t>;

    void build_station_strip(QVBoxLayout& column);
    void build_workspace(QVBoxLayout& column);
    void build_developer_drawer(QVBoxLayout& column);
    void rebuild_activity();
    void append_source_diagnostics();
    void refresh_selection_detail();
    [[nodiscard]] const AleRxObservation* selected_observation() const;
    // The selected reception's origin, only when it is a saveable INDIVIDUAL
    // address by the contact directory's own primitives.
    [[nodiscard]] std::optional<std::string> saveable_selected_address() const;
    [[nodiscard]] const StationDraft& effective_station() const;

    std::array<QAction*, operator_action_count> mActions{};
    OperatorSnapshot mSnapshot{};
    std::function<StationCommandResult()> mResumeCommand{};
    std::optional<ModemPanelSnapshot> mModemSnapshot{};
    QFrame* mRecovery{};
    QLabel* mRecoveryReason{};
    QToolButton* mResumeStation{};
    std::optional<ActivityKey> mSelectedKey{};

    QLabel* mFrequencyValue{};
    QLabel* mFrequencyCaption{};
    QLabel* mOwnAddress{};
    QLabel* mProfileName{};
    QLabel* mInputCaption{};
    QLabel* mInputLine{};
    QLabel* mPhaseLine{};
    QLabel* mFaultBanner{};
    QLabel* mActionReason{};
    QLabel* mRouteLossLine{};
    // The receive route's OWN blocked reason, beside its control and apart
    // from Scan readiness: a scan prerequisite never stands in for it.
    QLabel* mReceiveReadiness{};
    QLabel* mLinkStateLine{};
    QLabel* mStationReadiness{};
    QToolButton* mSoundTwas{};
    QToolButton* mSoundTis{};
    QToolButton* mUnlink{};
    QTableWidget* mChannelTable{};
    QLabel* mPeerReportTitle{};
    QLabel* mPeerReportValue{};

    [[nodiscard]] QToolButton* make_station_button(StationAction action, const char* object_name, const char* label);
    void trigger_station(StationAction action);
    void show_station_feedback(const StationCommandResult& result);
    StationPanelCommands* mStationCommands{};
    std::optional<StationPanelSnapshot> mStationSnapshot{};
    std::array<QToolButton*, static_cast<std::size_t>(StationAction::count)> mStationButtons{};
    QLineEdit* mCallPeerEdit{};
    ContactPicker* mContactPicker{};
    QCheckBox* mRequestLqa{};
    QLabel* mStationFeedback{};
    void refresh_composer();
    void trigger_call_with_message();
    void trigger_send_message();
    QLineEdit* mMessageEdit{};
    AmdPresetPicker* mPresetPicker{};
    QLabel* mMessageCount{};
    QLabel* mMessageHelp{};
    QToolButton* mCallWithMessageButton{};
    QToolButton* mSendMessageButton{};
    QLabel* mSendMessageStatus{};
    ReceivedMessagesWorkspace* mMessageHistory{};
    QLabel* mExchangeState{};
    std::optional<ActivityKey> mPrefillKey{};
    std::array<QToolButton*, operator_action_count> mActionButtons{};

    QLabel* mChannelEntry{};
    QLabel* mChannelDetail{};
    QLabel* mPolicyDetail{};

    QLabel* mActivityCaption{};
    QTableWidget* mActivityTable{};
    QLabel* mActivityFootnote{};
    QLabel* mReceptionLogStatus{};
    QLabel* mReceptionRestoreStatus{};
    QLabel* mSourceHealth{};
    QPlainTextEdit* mDiagnosticsLog{};
    std::vector<ActivityKey> mDiagnosticsSeen{};

    QLabel* mSelectedTitle{};
    QLabel* mSelectedSubtitle{};
    std::function<void(const std::string&)> mSaveHeardContact;
    QToolButton* mSaveContactButton{};
    QTabWidget* mDetailTabs{};
    QPlainTextEdit* mQualityDetail{};
    LocalLqaWorkspace* mLocalLqaHistory{};
    ExchangeHistoryView* mExchangeHistory{};
    QPlainTextEdit* mMessageDetail{};
    QLabel* mCallReason{};

    QToolButton* mDrawerToggle{};
    QFrame* mDrawerBody{};
    QPlainTextEdit* mRawDetail{};
    QPlainTextEdit* mTimingDetail{};
};

} // namespace modem_app::terminal
