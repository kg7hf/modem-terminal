/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "operator_workspace.hpp"
#include "exchange_history_view.hpp"
#include "local_lqa_workspace.hpp"
#include "frequency_text.hpp"
#include "received_message_history.hpp"
#include "received_messages_workspace.hpp"

#include "amd_preset_picker.hpp"
#include "contact_picker.hpp"

#include <QCheckBox>
#include <QLineEdit>

#include <QAction>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QString>
#include <QTabWidget>
#include <QTimeZone>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariant>

#include "modem/m141/words/ale_address.hpp"
#include "modem/m141/words/ale_frame.hpp"

#include <algorithm>
#include <utility>

namespace modem_app::terminal
{
namespace
{

QString view_text(const char* text)
{
    return QCoreApplication::translate("OperatorWorkspace", text);
}

QString from_utf8(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QString from_array(const auto& text)
{
    return QString::fromUtf8(text.data(), qstrnlen(text.data(), text.size()));
}

QLabel* plain_label(QWidget* parent, const char* object_name = nullptr)
{
    auto* label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    if (object_name != nullptr)
    {
        label->setObjectName(QLatin1String(object_name));
    }
    return label;
}

QString format_frequency(const std::optional<std::uint64_t>& frequency_hz)
{
    if (!frequency_hz)
    {
        return view_text("not declared");
    }
    return QStringLiteral("%1 MHz").arg(QString::number(static_cast<double>(*frequency_hz) / 1e6, 'f', 5));
}

// Replay positions are source-relative sample offsets, never wall-clock time.
QString format_offset(std::uint64_t frames)
{
    const auto milliseconds = frames * 1000U / file_audio_rate_hz;
    return QStringLiteral("%1:%2.%3").arg(milliseconds / 60000U).arg((milliseconds / 1000U) % 60U, 2, 10, QLatin1Char('0')).arg(milliseconds % 1000U / 100U);
}

QString observation_time(const AleRxObservation& observation, bool saved)
{
    if (observation.observed_utc_unix_milliseconds)
    {
        const auto utc = QDateTime::fromMSecsSinceEpoch(*observation.observed_utc_unix_milliseconds, QTimeZone::utc());
        if (utc.isValid())
        {
            const auto text = utc.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'"));
            // The PC's clock at receipt, not a time the radio reported.
            return observation.utc_basis == AleRxUtcBasis::pc_receipt ? text + view_text(" (PC receipt)") : text;
        }
    }
    if (saved)
    {
        return view_text("Time unknown");
    }
    return (observation.source_kind == AudioSourceKind::file ? view_text("Replay ") : view_text("Input ")) +
           format_offset(observation.sample_index);
}

QString phase_text(OperatorPhase phase)
{
    switch (phase)
    {
    case OperatorPhase::idle:
        return view_text("Idle");
    case OperatorPhase::opening:
        return view_text("Opening recording");
    case OperatorPhase::replaying:
        return view_text("Replaying");
    case OperatorPhase::receiving:
        return view_text("Receiving native Audio");
    case OperatorPhase::paused:
        return view_text("Paused");
    case OperatorPhase::stopping:
        return view_text("Stopping");
    case OperatorPhase::completed:
        return view_text("Completed");
    case OperatorPhase::stopped:
        return view_text("Stopped");
    case OperatorPhase::faulted:
        return view_text("Faulted");
    case OperatorPhase::stop_retry:
        return view_text("Stop retry required");
    }
    return view_text("Unknown");
}

QString provider_text(ProviderState providers)
{
    switch (providers)
    {
    case ProviderState::none:
        return view_text("No replay modules loaded");
    case ProviderState::loading:
        return view_text("Loading replay modules");
    case ProviderState::file_input:
        return view_text("File audio loaded");
    case ProviderState::native_audio:
        return view_text("Native Audio loaded");
    case ProviderState::replay_pair:
        return view_text("File audio and ALE replay modules loaded");
    case ProviderState::cleanup_pending:
        return view_text("Module cleanup pending");
    }
    return view_text("Unknown module state");
}

QString kind_summary(const AleRxObservation& observation)
{
    QString summary;
    switch (observation.kind)
    {
    case AleRxObservationKind::sounding:
        summary = view_text("Sounding");
        break;
    case AleRxObservationKind::call:
        summary = view_text("Call");
        break;
    case AleRxObservationKind::partial_frame:
        summary = view_text("Partial frame");
        break;
    case AleRxObservationKind::discontinuity:
        summary = view_text("Discontinuity");
        break;
    }
    const auto destination = from_array(observation.destination_address);
    if (!destination.isEmpty())
    {
        summary += view_text(" to ") + destination;
    }
    if (observation.frame)
    {
        if (!observation.frame->origin_complete)
        {
            summary += view_text(" · origin incomplete");
        }
        if (observation.frame->truncated)
        {
            summary += view_text(" · truncated");
        }
        if (observation.frame->acquired_mid_chain)
        {
            summary += view_text(" · acquired mid-chain");
        }
        if (observation.frame->group_call)
        {
            summary += view_text(" · group call");
        }
    }
    return summary;
}

QString station_name(const AleRxObservation& observation)
{
    const auto origin = from_array(observation.origin_address);
    return origin.isEmpty() ? view_text("Unknown station") : origin;
}

// The SAME primitives the contact directory validates with: a saveable
// station is a complete, nonempty INDIVIDUAL basic-38 alphanumeric origin.
// Allcall/net/group and fill patterns carry '@' or '?' and never qualify,
// and an incomplete origin is unknown, not a contact.
[[nodiscard]] std::optional<std::string> saveable_origin(const AleRxObservation& observation)
{
    if (observation.frame && !observation.frame->origin_complete)
    {
        return std::nullopt;
    }
    const auto end = std::find(observation.origin_address.begin(), observation.origin_address.end(), '\0');
    std::string origin{observation.origin_address.begin(), end};
    if (origin.empty() || origin.size() > ::modem::m141::ale_max_address_characters ||
        !std::ranges::all_of(origin, ::modem::m141::ale_is_basic38_alnum))
    {
        return std::nullopt;
    }
    return origin;
}

QString votes_text(const AleRxObservation& observation)
{
    if (observation.frame && observation.frame->local_quality)
    {
        return QStringLiteral("%1/48").arg(observation.frame->local_quality->mean_vote_disagreements);
    }
    return QStringLiteral("–");
}

// Scoped by object names so the window's own stylesheet stays untouched.
constexpr auto kOperatorStyle = R"(
    QWidget#operatorWorkspaceRoot {
        background-color: #f3f6f8;
        color: #142b40;
    }
    QFrame#operatorStrip, QFrame#operatorPanel, QFrame#operatorDrawerBody {
        background-color: #ffffff;
        border: 1px solid #d4dee7;
        border-radius: 6px;
    }
    QLabel { color: #142b40; }
    QLabel#operatorCaption, QLabel#operatorSelectedProvenance, QLabel#operatorReceptionLog, QLabel#operatorReceptionRestore, QLabel#operatorFootnote, QLabel#operatorReason {
        color: #496177;
    }
    QLabel#operatorFrequency {
        font-size: 14pt;
        font-weight: 700;
    }
    QLabel#operatorPanelTitle, QLabel#operatorSelectedTitle {
        font-weight: 600;
    }
    QLabel#operatorSelectedTitle { font-size: 13pt; }
    QLabel#operatorExchange, QLabel#operatorExchangeState, QLabel#operatorStationReadiness {
        background-color: #f3f6f8;
        border: 1px solid #d4dee7;
        border-radius: 5px;
        padding: 6px 8px;
        color: #496177;
    }
    QLabel#operatorFault {
        background-color: #fbeaea;
        color: #8c2f39;
        border: 1px solid #e4b4ba;
        border-radius: 5px;
        padding: 4px 8px;
    }
    QToolButton#operatorActionButton, QToolButton#operatorDrawerToggle, QToolButton[operatorControl="true"] {
        background-color: #e0f1ee;
        color: #005952;
        border: 1px solid #9fc9c4;
        border-radius: 5px;
        padding: 5px 10px;
    }
    QToolButton#operatorActionButton:disabled, QToolButton[operatorControl="true"]:disabled {
        background-color: #eef2f5;
        color: #8ba0b2;
        border-color: #d4dee7;
    }
    QToolButton#operatorActionButton:hover, QToolButton#operatorDrawerToggle:hover, QToolButton[operatorControl="true"]:hover {
        background-color: #cfe9e4;
    }
    QComboBox#operatorContactPicker, QComboBox#operatorAmdPresetPicker {
        background-color: #ffffff;
        color: #142b40;
        border: 1px solid #b8c9d6;
        border-radius: 4px;
        padding: 4px 6px;
    }
    QComboBox#operatorContactPicker:disabled, QComboBox#operatorAmdPresetPicker:disabled {
        background-color: #eef2f5;
        color: #687c8c;
        border-color: #d4dee7;
    }
    QComboBox#operatorContactPicker QAbstractItemView, QComboBox#operatorAmdPresetPicker QAbstractItemView {
        background-color: #ffffff;
        color: #142b40;
        selection-background-color: #e0f1ee;
        selection-color: #005952;
    }
    QTableWidget#operatorActivity, QTableWidget#operatorChannels, QTableWidget#localLqaTable {
        border: none;
        gridline-color: #e6edf2;
        background-color: #ffffff;
        alternate-background-color: #f7fafc;
        color: #142b40;
        selection-background-color: #e0f1ee;
        selection-color: #005952;
    }
    QTableWidget#operatorChannels { border: 1px solid #d4dee7; }
    QTableWidget#operatorActivity:disabled, QTableWidget#operatorChannels:disabled {
        background-color: #eef2f5;
        color: #8ba0b2;
    }
    QHeaderView::section {
        background-color: #f3f6f8;
        color: #496177;
        border: none;
        border-bottom: 1px solid #d4dee7;
        padding: 4px 6px;
    }
    QTableCornerButton::section {
        background-color: #f3f6f8;
        border: none;
    }
    QTabWidget::pane {
        background-color: #ffffff;
        border: 1px solid #d4dee7;
        border-radius: 5px;
    }
    QTabBar::tab {
        background-color: #eef2f5;
        color: #496177;
        border: 1px solid #d4dee7;
        border-bottom: none;
        border-top-left-radius: 5px;
        border-top-right-radius: 5px;
        padding: 4px 10px;
    }
    QTabBar::tab:selected {
        background-color: #ffffff;
        color: #005952;
    }
    QScrollArea {
        border: none;
        background: transparent;
    }
    QLabel#operatorReason, QLabel#operatorFootnote {
        font-size: 8pt;
    }
    QLineEdit#operatorCallPeer, QLineEdit#operatorMessageEdit {
        background-color: #ffffff;
        color: #142b40;
        placeholder-text-color: #496177;
        border: 1px solid #b5c8db;
        border-radius: 5px;
        padding: 4px 6px;
    }
    QLineEdit#operatorCallPeer:focus, QLineEdit#operatorMessageEdit:focus { border-color: #087e72; }
    QCheckBox#operatorRequestLqa { color: #142b40; }
    QPlainTextEdit {
        background-color: #ffffff;
        border: 1px solid #d4dee7;
        border-radius: 5px;
        color: #142b40;
    }
)";

QFrame* panel(QWidget* parent)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("operatorPanel"));
    return frame;
}

QLabel* panel_title(QWidget* parent, const QString& text)
{
    auto* label = plain_label(parent, "operatorPanelTitle");
    label->setText(text);
    return label;
}

} // namespace

OperatorWorkspace::OperatorWorkspace(const std::array<QAction*, operator_action_count>& actions,
                                     std::function<void(const std::string&)> save_heard_contact, QWidget* parent)
    : QWidget(parent), mActions(actions), mSaveHeardContact{std::move(save_heard_contact)}
{
    setObjectName(QStringLiteral("operatorWorkspaceRoot"));
    setStyleSheet(QString::fromLatin1(kOperatorStyle));

    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(12, 12, 12, 12);
    column->setSpacing(8);
    build_station_strip(*column);
    mRecovery = new QFrame(this);
    mRecovery->setObjectName(QStringLiteral("operatorRecovery"));
    auto* recovery_row = new QHBoxLayout(mRecovery);
    mRecoveryReason = plain_label(mRecovery, "operatorRecoveryReason");
    mRecoveryReason->setWordWrap(true);
    recovery_row->addWidget(mRecoveryReason, 1);
    mResumeStation = new QToolButton(mRecovery);
    mResumeStation->setObjectName(QStringLiteral("operatorResumeStation"));
    mResumeStation->setText(view_text("Resume station"));
    mResumeStation->setEnabled(false);
    recovery_row->addWidget(mResumeStation);
    column->addWidget(mRecovery);
    mRecovery->hide();
    connect(mResumeStation, &QToolButton::clicked, this,
            [this]
            {
                if (!mResumeCommand || !mModemSnapshot || !mModemSnapshot->resume.available || mModemSnapshot->running != ModemBackend::embedded || !mModemSnapshot->holding)
                {
                    return;
                }
                const auto result = mResumeCommand();
                mResumeStation->setEnabled(result.status != ModuleStatus::ok);
                mRecoveryReason->setText(result.status == ModuleStatus::ok ? view_text("Resume requested; waiting for the modem.") : from_utf8(result.detail));
            });
    build_workspace(*column);
    build_developer_drawer(*column);

    set_snapshot(OperatorSnapshot{});
}

void OperatorWorkspace::build_station_strip(QVBoxLayout& column)
{
    auto* strip = new QFrame(this);
    strip->setObjectName(QStringLiteral("operatorStrip"));
    auto* strip_row = new QHBoxLayout(strip);
    strip_row->setContentsMargins(16, 6, 16, 6);
    strip_row->setSpacing(18);

    auto* frequency_column = new QVBoxLayout;
    frequency_column->setSpacing(1);
    mFrequencyCaption = plain_label(strip, "operatorCaption");
    mFrequencyCaption->setText(view_text("DECLARED FREQUENCY · from recording, not radio state"));
    mFrequencyValue = plain_label(strip, "operatorFrequency");
    frequency_column->addWidget(mFrequencyCaption);
    frequency_column->addWidget(mFrequencyValue);
    strip_row->addLayout(frequency_column);

    auto* station_column = new QVBoxLayout;
    station_column->setSpacing(1);
    auto* own_caption = plain_label(strip, "operatorCaption");
    own_caption->setText(view_text("OWN ADDRESS"));
    mOwnAddress = plain_label(strip);
    mProfileName = plain_label(strip, "operatorCaption");
    station_column->addWidget(own_caption);
    station_column->addWidget(mOwnAddress);
    station_column->addWidget(mProfileName);
    strip_row->addLayout(station_column);

    auto* input_column = new QVBoxLayout;
    input_column->setSpacing(1);
    mInputCaption = plain_label(strip, "operatorCaption");
    mInputCaption->setText(view_text("STATION · THIS PC · RECEIVE INPUT"));
    mInputLine = plain_label(strip);
    mPhaseLine = plain_label(strip, "operatorCaption");
    input_column->addWidget(mInputCaption);
    input_column->addWidget(mInputLine);
    input_column->addWidget(mPhaseLine);
    strip_row->addLayout(input_column, 1);

    mFaultBanner = plain_label(strip, "operatorFault");
    mFaultBanner->setVisible(false);
    strip_row->addWidget(mFaultBanner);
    column.addWidget(strip);

    auto* action_row = new QHBoxLayout;
    action_row->setSpacing(6);
    // Input/replay transport lives on the Audio tab alone; this strip keeps
    // only the ALE-specific controls. The shared menu actions remain.
    const std::array<OperatorAction, 4U> strip_actions{OperatorAction::route_ale, OperatorAction::scan, OperatorAction::sound, OperatorAction::monitor_audio};
    for (const auto action : strip_actions)
    {
        const auto index = static_cast<std::size_t>(action);
        auto* button = new QToolButton(this);
        button->setObjectName(QStringLiteral("operatorActionButton"));
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setFocusPolicy(Qt::StrongFocus);
        if (mActions[index] != nullptr)
        {
            button->setDefaultAction(mActions[index]);
        }
        mActionButtons[index] = button;
        action_row->addWidget(button);
    }
    // Typed station controls (frozen ale_station_panel_contract): every one
    // stays disabled with its reason until commands are bound AND the copied
    // snapshot reports the action available; none fakes a result — command
    // returns are admission only and completion shows via later snapshots.
    action_row->addWidget(make_station_button(StationAction::scan_start, "operatorScanStart", "Scan"));
    action_row->addWidget(make_station_button(StationAction::scan_hold, "operatorScanHold", "Hold"));
    action_row->addWidget(make_station_button(StationAction::scan_resume, "operatorScanResume", "Resume"));
    action_row->addWidget(make_station_button(StationAction::scan_stop, "operatorScanStop", "Stop scan"));
    auto* arm = make_station_button(StationAction::arm_transmit, "operatorArmTransmit", "Enable TX");
    action_row->addWidget(arm);
    auto* disarm = make_station_button(StationAction::disarm_transmit, "operatorDisarmTransmit", "Disable TX");
    disarm->setVisible(false);
    action_row->addWidget(disarm);
    mSoundTwas = make_station_button(StationAction::sound_twas, "operatorSoundTwas", "Sound TWAS");
    action_row->addWidget(mSoundTwas);
    mSoundTis = make_station_button(StationAction::sound_tis, "operatorSoundTis", "Sound TIS");
    action_row->addWidget(mSoundTis);
    // Unlink is a cleanup control: it appears while a link exists or is being
    // torn down and is never hidden mid-link.
    mUnlink = make_station_button(StationAction::unlink, "operatorUnlink", "Unlink");
    mUnlink->setVisible(false);
    action_row->addWidget(mUnlink);
    mActionReason = plain_label(this, "operatorReason");
    action_row->addWidget(mActionReason, 1);
    column.addLayout(action_row);
    // ALE receive readiness, beside its own control and apart from Scan:
    // when the receive route cannot enable, ITS typed reason shows here
    // verbatim. A scan prerequisite (connect the Radio, add scan channels)
    // never stands in for it, and this line never implies that receiving
    // needs a scan plan.
    mReceiveReadiness = plain_label(this, "operatorReceiveReadiness");
    mReceiveReadiness->setVisible(false);
    column.addWidget(mReceiveReadiness);
    // Station Scan readiness, prominent and right under its toolbar: when
    // Scan is unavailable while stopped, the host's own prerequisite reason
    // (connect the Radio, add scan channels, ...) shows HERE and an
    // unrelated reason, such as the Audio tab's listening monitor, can
    // never stand in for it. Hidden while scanning or ready.
    mStationReadiness = plain_label(this, "operatorStationReadiness");
    mStationReadiness->setVisible(false);
    column.addWidget(mStationReadiness);
    // Source-delivery loss belongs with the receive route controls: these are
    // the route's own delivery losses, apart from decoder/vote quality and
    // the activity table's dropped observations.
    mRouteLossLine = plain_label(this, "operatorRouteLoss");
    column.addWidget(mRouteLossLine);
    // The link lifecycle (scan/sound/call/link/unlink) renders only what the
    // host reports; until it reports one, the state is honestly unknown.
    mLinkStateLine = plain_label(this, "operatorLinkState");
    mLinkStateLine->setText(view_text("Link state not reported by the host."));
    column.addWidget(mLinkStateLine);
    mStationFeedback = plain_label(this, "operatorStationFeedback");
    mStationFeedback->setVisible(false);
    column.addWidget(mStationFeedback);
}

QToolButton* OperatorWorkspace::make_station_button(StationAction action, const char* object_name, const char* label)
{
    auto* button = new QToolButton(this);
    button->setObjectName(QLatin1String(object_name));
    // The approved teal operator control style keys off this property, since
    // each typed control keeps its own object name for the tests.
    button->setProperty("operatorControl", true);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setFocusPolicy(Qt::StrongFocus);
    button->setText(view_text(label));
    button->setEnabled(false);
    button->setToolTip(view_text("Typed ALE commands are not bound yet."));
    connect(button, &QToolButton::clicked, this, [this, action] { trigger_station(action); });
    mStationButtons[static_cast<std::size_t>(action)] = button;
    return button;
}

void OperatorWorkspace::build_workspace(QVBoxLayout& column)
{
    auto* row = new QHBoxLayout;
    row->setSpacing(8);

    // Left: channels and policy. The replay snapshot carries no channel plan or
    // TX policy, so these areas explain the missing modules instead of faking one.
    auto* channels = panel(this);
    auto* channels_column = new QVBoxLayout(channels);
    channels_column->setContentsMargins(12, 10, 12, 10);
    channels_column->addWidget(panel_title(channels, view_text("Channels")));
    mChannelEntry = plain_label(channels, "operatorChannelEntry");
    mChannelDetail = plain_label(channels, "operatorCaption");
    channels_column->addWidget(mChannelEntry);
    channels_column->addWidget(mChannelDetail);
    // The real channel plan replaces the explainer above once the host
    // reports one; hidden until then, never a fabricated list.
    mChannelTable = new QTableWidget(0, 3, channels);
    mChannelTable->setObjectName(QStringLiteral("operatorChannels"));
    mChannelTable->setHorizontalHeaderLabels({view_text("Channel name"), view_text("Frequency"), view_text("Scan")});
    mChannelTable->verticalHeader()->setVisible(false);
    mChannelTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mChannelTable->setSelectionMode(QAbstractItemView::NoSelection);
    mChannelTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mChannelTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    mChannelTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    mChannelTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    // Single-line rows: in the bounded side column wrapped names and a
    // frequency column hidden behind a horizontal scrollbar are unreadable.
    mChannelTable->setWordWrap(false);
    mChannelTable->setMinimumHeight(120);
    mChannelTable->setVisible(false);
    channels_column->addWidget(mChannelTable);
    channels_column->addSpacing(10);
    channels_column->addWidget(panel_title(channels, view_text("Station policy")));
    mPolicyDetail = plain_label(channels, "operatorCaption");
    channels_column->addWidget(mPolicyDetail);
    channels_column->addSpacing(10);
    channels_column->addWidget(panel_title(channels, view_text("Input level")));
    auto* input_level = plain_label(channels, "operatorCaption");
    input_level->setText(view_text("Not measured · no capture metering module is loaded."));
    channels_column->addWidget(input_level);
    channels_column->addStretch();
    // Bounded side columns scroll instead of clipping, keeping center space.
    auto* channels_scroll = new QScrollArea(this);
    channels_scroll->setWidgetResizable(true);
    channels_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Wide enough for the three plan columns (name, frequency, scan) at
    // 1366x768 without pushing the frequency out of view.
    channels_scroll->setMinimumWidth(200);
    channels_scroll->setMaximumWidth(320);
    channels_scroll->setWidget(channels);
    row->addWidget(channels_scroll);

    // Center: heard traffic from the copied snapshot, newest first.
    auto* activity = panel(this);
    auto* activity_column = new QVBoxLayout(activity);
    activity_column->setContentsMargins(12, 10, 12, 10);
    auto* activity_header = new QHBoxLayout;
    activity_header->addWidget(panel_title(activity, view_text("Heard traffic")));
    mActivityCaption = plain_label(activity, "operatorCaption");
    mActivityCaption->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    activity_header->addWidget(mActivityCaption, 1);
    activity_column->addLayout(activity_header);
    // Persistent source health: gap diagnostics never masquerade as station
    // traffic, but their existence and cumulative count stay visible.
    mSourceHealth = plain_label(activity, "operatorSourceHealth");
    mSourceHealth->setVisible(false);
    activity_column->addWidget(mSourceHealth);

    mActivityTable = new QTableWidget(0, 4, activity);
    mActivityTable->setObjectName(QStringLiteral("operatorActivity"));
    mActivityTable->setHorizontalHeaderLabels({view_text("Time / offset"), view_text("Station"), view_text("Received"), view_text("Votes¹")});
    mActivityTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    mActivityTable->verticalHeader()->setVisible(false);
    mActivityTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mActivityTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mActivityTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mActivityTable->setMinimumHeight(140);
    mActivityTable->horizontalHeader()->setMinimumSectionSize(70);
    mActivityTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    mActivityTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    mActivityTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    connect(mActivityTable, &QTableWidget::itemSelectionChanged, this,
            [this]()
            {
                mSelectedKey.reset();
                const auto rows = mActivityTable->selectionModel()->selectedRows();
                if (!rows.isEmpty())
                {
                    const auto* item = mActivityTable->item(rows.front().row(), 0);
                    const auto role = item == nullptr ? QVariant{} : item->data(Qt::UserRole);
                    const auto index = static_cast<std::size_t>(role.toULongLong());
                    if (role.isValid() && index < mSnapshot.activity().size())
                    {
                        const auto& observation = mSnapshot.activity()[index];
                        mSelectedKey = ActivityKey{observation.session, observation.sequence};
                    }
                }
                refresh_selection_detail();
            });
    activity_column->addWidget(mActivityTable, 1);

    mActivityFootnote = plain_label(activity, "operatorFootnote");
    mActivityFootnote->setText(view_text("¹ Mean vote disagreements per 48 · lower is better · not calibrated BER or SNR"));
    activity_column->addWidget(mActivityFootnote);
    mReceptionRestoreStatus = plain_label(activity, "operatorReceptionRestore");
    mReceptionRestoreStatus->hide();
    activity_column->addWidget(mReceptionRestoreStatus);
    mReceptionLogStatus = plain_label(activity, "operatorReceptionLog");
    mReceptionLogStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mReceptionLogStatus->hide();
    activity_column->addWidget(mReceptionLogStatus);
    auto* spectrum = plain_label(activity, "operatorExchange");
    spectrum->setText(view_text("Audio spectrum: unavailable · no spectrum source is loaded."));
    activity_column->addWidget(spectrum);
    row->addWidget(activity, 1);

    // Right: selected-station detail from the copied observation only.
    auto* selected = panel(this);
    auto* selected_column = new QVBoxLayout(selected);
    selected_column->setContentsMargins(12, 10, 12, 10);
    auto* selected_caption = plain_label(selected, "operatorCaption");
    selected_caption->setText(view_text("SELECTED STATION"));
    selected_column->addWidget(selected_caption);
    mSelectedTitle = plain_label(selected, "operatorSelectedTitle");
    mSelectedSubtitle = plain_label(selected, "operatorSelectedProvenance");
    selected_column->addWidget(mSelectedTitle);
    selected_column->addWidget(mSelectedSubtitle);
    if (mSaveHeardContact)
    {
        // An explicit operator action, nothing automatic: it only OPENS the
        // central Settings > Contacts page prefilled with the selected
        // reception's origin address, copied at click time - never the
        // editable call-target field. Saving stays behind that page's own
        // Add/Apply and validation.
        mSaveContactButton = new QToolButton(selected);
        mSaveContactButton->setObjectName(QStringLiteral("operatorSaveHeardContact"));
        mSaveContactButton->setText(view_text("Save to contacts..."));
        mSaveContactButton->setEnabled(false);
        mSaveContactButton->setToolTip(view_text("Open Settings > Contacts with this station's address prefilled. Unknown, incomplete, group and allcall addresses cannot become contacts."));
        selected_column->addWidget(mSaveContactButton, 0, Qt::AlignLeft);
        connect(mSaveContactButton, &QToolButton::clicked, this, [this]
        {
            if (const auto address = saveable_selected_address())
            {
                mSaveHeardContact(*address);
            }
        });
    }

    mExchangeState = plain_label(selected, "operatorExchangeState");
    mExchangeState->setText(view_text("No active link · receive only."));
    selected_column->addWidget(mExchangeState);

    // Target controls and the peer's report sit ABOVE the detail tabs so
    // entering a peer, Call/request LQA and the linked LQA summary stay
    // reachable without deep scrolling at compact heights; the detail tabs
    // take the remaining space below.
    // The typed Call: one proven exchange that also requests a directed LQA
    // when ticked (call(scope, peer, request_lqa)); there is no separate
    // in-link LQA command. The peer prefills from the selected heard station
    // and stays editable.
    mCallPeerEdit = new QLineEdit(selected);
    mCallPeerEdit->setObjectName(QStringLiteral("operatorCallPeer"));
    mCallPeerEdit->setPlaceholderText(view_text("Peer address"));
    auto* peer_row = new QHBoxLayout;
    peer_row->addWidget(mCallPeerEdit, 1);
    mContactPicker = new ContactPicker([this](std::string address) { mCallPeerEdit->setText(from_utf8(address)); }, selected);
    mContactPicker->setObjectName(QStringLiteral("operatorContactPicker"));
    mContactPicker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mContactPicker->setMinimumContentsLength(14);
    peer_row->addWidget(mContactPicker);
    selected_column->addLayout(peer_row);
    mRequestLqa = new QCheckBox(view_text("Request directed LQA"), selected);
    mRequestLqa->setObjectName(QStringLiteral("operatorRequestLqa"));
    mRequestLqa->setChecked(true);
    selected_column->addWidget(mRequestLqa);
    selected_column->addWidget(make_station_button(StationAction::call, "operatorStationCall", "Call"));
    // ST08B composer: Call with message carries a short AMD (1..90 characters
    // from the ASCII 0x20..0x5F set, which has no lowercase). Nothing is
    // converted or truncated silently: the live count and help state the
    // rule, an invalid draft just disables the button with the exact reason,
    // and the draft survives any rejection or timeout. The core cannot
    // combine an AMD with a directed LQA request, so the two are visibly
    // mutually exclusive; the tick is never discarded silently. Admission is
    // queued only, never delivered or read.
    mMessageEdit = new QLineEdit(selected);
    mMessageEdit->setObjectName(QStringLiteral("operatorMessageEdit"));
    mMessageEdit->setPlaceholderText(view_text("Message (uppercase ASCII)"));
    connect(mMessageEdit, &QLineEdit::textChanged, this, [this](const QString&) { refresh_composer(); });
    auto* message_row = new QHBoxLayout;
    message_row->addWidget(mMessageEdit, 1);
    mPresetPicker = new AmdPresetPicker([this](std::string text) { mMessageEdit->setText(from_utf8(text)); }, selected);
    mPresetPicker->setObjectName(QStringLiteral("operatorAmdPresetPicker"));
    mPresetPicker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mPresetPicker->setMinimumContentsLength(10);
    message_row->addWidget(mPresetPicker);
    selected_column->addLayout(message_row);
    mMessageCount = plain_label(selected, "operatorMessageCount");
    mMessageCount->setText(view_text("0/90"));
    selected_column->addWidget(mMessageCount);
    mCallWithMessageButton = new QToolButton(selected);
    mCallWithMessageButton->setObjectName(QStringLiteral("operatorCallWithMessage"));
    mCallWithMessageButton->setProperty("operatorControl", true);
    mCallWithMessageButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    mCallWithMessageButton->setFocusPolicy(Qt::StrongFocus);
    mCallWithMessageButton->setText(view_text("Call with message"));
    mCallWithMessageButton->setEnabled(false);
    connect(mCallWithMessageButton, &QToolButton::clicked, this, [this] { trigger_call_with_message(); });
    auto* amd_actions = new QHBoxLayout;
    amd_actions->addWidget(mCallWithMessageButton);
    mSendMessageButton = new QToolButton(selected);
    mSendMessageButton->setObjectName(QStringLiteral("operatorSendMessage"));
    mSendMessageButton->setProperty("operatorControl", true);
    mSendMessageButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    mSendMessageButton->setFocusPolicy(Qt::StrongFocus);
    if (auto* send = mActions[static_cast<std::size_t>(OperatorAction::send_message)])
    {
        mSendMessageButton->setDefaultAction(send);
        connect(send, &QAction::triggered, this, [this] { trigger_send_message(); });
    }
    else
    {
        mSendMessageButton->setText(view_text("Send message"));
        connect(mSendMessageButton, &QToolButton::clicked, this, [this] { trigger_send_message(); });
    }
    amd_actions->addWidget(mSendMessageButton);
    amd_actions->addStretch();
    selected_column->addLayout(amd_actions);
    mSendMessageStatus = plain_label(selected, "operatorSendMessageStatus");
    selected_column->addWidget(mSendMessageStatus);
    mMessageHelp = plain_label(selected, "operatorMessageHelp");
    selected_column->addWidget(mMessageHelp);
    connect(mRequestLqa, &QCheckBox::toggled, this, [this](bool) { refresh_composer(); });
    connect(mCallPeerEdit, &QLineEdit::textChanged, this, [this](const QString&) { refresh_composer(); });
    refresh_composer();
    // Peer LQA report: what came back renders field by field with its
    // availability, never condensed into one invented score. The local vote
    // metric is a different measurement and stays apart in the tabs below.
    mPeerReportTitle = plain_label(selected, "operatorCaption");
    mPeerReportTitle->setText(view_text("PEER LQA REPORT"));
    selected_column->addWidget(mPeerReportTitle);
    mPeerReportValue = plain_label(selected, "operatorPeerReport");
    mPeerReportValue->setText(view_text("No peer report received."));
    selected_column->addWidget(mPeerReportValue);

    const auto add_action_button = [this, selected, selected_column](OperatorAction action, QLabel*& reason_label)
    {
        const auto index = static_cast<std::size_t>(action);
        auto* button = new QToolButton(selected);
        button->setObjectName(QStringLiteral("operatorActionButton"));
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setFocusPolicy(Qt::StrongFocus);
        if (mActions[index] != nullptr)
        {
            button->setDefaultAction(mActions[index]);
        }
        mActionButtons[index] = button;
        reason_label = plain_label(selected, "operatorReason");
        selected_column->addWidget(button);
        selected_column->addWidget(reason_label);
    };
    add_action_button(OperatorAction::call, mCallReason);

    mDetailTabs = new QTabWidget(selected);
    mQualityDetail = new QPlainTextEdit(mDetailTabs);
    mQualityDetail->setObjectName(QStringLiteral("operatorQualityDetail"));
    mQualityDetail->setReadOnly(true);
    mMessageDetail = new QPlainTextEdit(mDetailTabs);
    mMessageDetail->setObjectName(QStringLiteral("operatorMessageDetail"));
    mMessageDetail->setReadOnly(true);
    mDetailTabs->addTab(mQualityDetail, view_text("Link quality"));
    mLocalLqaHistory = new LocalLqaWorkspace(mDetailTabs);
    mDetailTabs->addTab(mLocalLqaHistory, view_text("Local history"));
    mExchangeHistory = new ExchangeHistoryView(mDetailTabs);
    mDetailTabs->addTab(mExchangeHistory, view_text("Exchanges"));
    mDetailTabs->addTab(mMessageDetail, view_text("AMD messages"));
    // F53 received-message history: the searchable read-only panel over the
    // projected AMD rows (one per typed command, identity session + sequence
    // + command index). It consumes a pure projection of the same bounded
    // heard-traffic activity, applied only when the activity itself changes,
    // and never attributes a message to the selected peer.
    mMessageHistory = new ReceivedMessagesWorkspace(mDetailTabs);
    mMessageHistory->setObjectName(QStringLiteral("operatorMessageHistory"));
    const int message_history_tab = mDetailTabs->addTab(mMessageHistory, view_text("Received messages"));
    // The session-only unread badge: a count on this existing tab's title,
    // nothing else - no popups, no new tabs. The workspace owns the unread
    // state and reports every change immediately (arrival, explicit
    // selection, Mark all read), so the title never waits for the next
    // incoming snapshot.
    mMessageHistory->set_unread_listener(
        [this, message_history_tab](std::size_t unread)
        {
            mDetailTabs->setTabText(message_history_tab,
                                    unread == 0U ? view_text("Received messages") : QStringLiteral("%1 (%2)").arg(view_text("Received messages")).arg(static_cast<qulonglong>(unread)));
        });
    mDetailTabs->setMinimumHeight(150); // the tab body never collapses to zero
    selected_column->addWidget(mDetailTabs, 1);
    auto* selected_scroll = new QScrollArea(this);
    selected_scroll->setWidgetResizable(true);
    selected_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    selected_scroll->setMinimumWidth(250);
    selected_scroll->setMaximumWidth(320);
    selected_scroll->setWidget(selected);
    row->addWidget(selected_scroll);

    column.addLayout(row, 1);
}

void OperatorWorkspace::build_developer_drawer(QVBoxLayout& column)
{
    mDrawerToggle = new QToolButton(this);
    mDrawerToggle->setObjectName(QStringLiteral("operatorDrawerToggle"));
    mDrawerToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mDrawerToggle->setText(view_text("Developer & test panels"));
    mDrawerToggle->setCheckable(true);
    mDrawerToggle->setChecked(false);
    mDrawerToggle->setArrowType(Qt::RightArrow);
    mDrawerToggle->setFocusPolicy(Qt::StrongFocus);

    mDrawerBody = new QFrame(this);
    mDrawerBody->setObjectName(QStringLiteral("operatorDrawerBody"));
    auto* drawer_row = new QHBoxLayout(mDrawerBody);
    drawer_row->setContentsMargins(12, 10, 12, 10);
    auto* tabs = new QTabWidget(mDrawerBody);
    mRawDetail = new QPlainTextEdit(tabs);
    mRawDetail->setObjectName(QStringLiteral("operatorRawDetail"));
    mRawDetail->setReadOnly(true);
    mTimingDetail = new QPlainTextEdit(tabs);
    mTimingDetail->setReadOnly(true);
    tabs->addTab(mRawDetail, view_text("Raw frame"));
    tabs->addTab(mTimingDetail, view_text("Timing & session"));
    // Source gap diagnostics live here, not in Heard traffic: they are
    // delivery health, not decoded calls. Bounded by block count.
    mDiagnosticsLog = new QPlainTextEdit(tabs);
    mDiagnosticsLog->setReadOnly(true);
    mDiagnosticsLog->setObjectName(QStringLiteral("operatorDiagnosticsLog"));
    mDiagnosticsLog->setMaximumBlockCount(200);
    mDiagnosticsLog->setPlaceholderText(view_text("No source diagnostics."));
    tabs->addTab(mDiagnosticsLog, view_text("Source diagnostics"));
    drawer_row->addWidget(tabs);
    mDrawerBody->setMaximumHeight(220); // the open drawer never starves the workspace
    mDrawerBody->setVisible(false);

    connect(mDrawerToggle, &QToolButton::toggled, this,
            [this](bool open)
            {
                mDrawerBody->setVisible(open);
                mDrawerToggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
            });

    column.addWidget(mDrawerToggle);
    column.addWidget(mDrawerBody);
}

void OperatorWorkspace::set_operator_tools(std::span<const AleContact> contacts, std::span<const AmdPreset> presets)
{
    mContactPicker->set_contacts(contacts);
    mPresetPicker->set_presets(presets);
}

void OperatorWorkspace::set_exchange_snapshot(const ExchangeHistorySnapshot& snapshot)
{
    mExchangeHistory->apply_snapshot(snapshot);
}

void OperatorWorkspace::set_local_lqa_snapshot(const LocalLqaHistorySnapshot& snapshot)
{
    mLocalLqaHistory->apply_snapshot(snapshot);
}

void OperatorWorkspace::set_resume_command(std::function<StationCommandResult()> resume)
{
    mResumeCommand = std::move(resume);
    mResumeStation->setEnabled(mResumeCommand && mModemSnapshot && mModemSnapshot->running == ModemBackend::embedded && mModemSnapshot->holding && mModemSnapshot->resume.available);
}

void OperatorWorkspace::set_modem_snapshot(const ModemPanelSnapshot& snapshot)
{
    if (mModemSnapshot && mModemSnapshot->revision == snapshot.revision)
    {
        return;
    }
    mModemSnapshot = snapshot;
    const bool holding = snapshot.running == ModemBackend::embedded && snapshot.holding;
    mRecovery->setVisible(holding);
    mResumeStation->setEnabled(holding && mResumeCommand && snapshot.resume.available);
    mResumeStation->setToolTip(from_utf8(snapshot.resume.reason));
    mRecoveryReason->setText(snapshot.resume.available ? view_text("Connected: station paused after connection loss. Resume restores its previous receive and scan state.")
                                                       : from_utf8(snapshot.resume.reason));
}

void OperatorWorkspace::set_snapshot(const OperatorSnapshot& snapshot)
{
    const bool rebuild = snapshot.retained_activity != mSnapshot.retained_activity || snapshot.omitted_activity != mSnapshot.omitted_activity;
    const bool new_diagnostics = snapshot.source_diagnostics != mSnapshot.source_diagnostics;
    mSnapshot = snapshot;

    // A displayed recording keeps its captured settings; only without one does
    // the strip show the next-replay settings, labeled as such. Once the
    // typed station panel is live, the strip frequency is ITS confirmed
    // readback and an ordinary legacy snapshot must not overwrite it with the
    // declared/unavailable placeholders.
    if (!mStationSnapshot)
    {
        if (mSnapshot.replay_station)
        {
            mFrequencyValue->setText(format_frequency(mSnapshot.replay_station->declared_frequency_hz));
            mFrequencyCaption->setText(mSnapshot.live_input ? view_text("RADIO FREQUENCY · unavailable") : view_text("DECLARED RECORDING FREQUENCY"));
        }
        else
        {
            mFrequencyValue->setText(format_frequency(mSnapshot.station.declared_frequency_hz));
            mFrequencyCaption->setText(view_text("DECLARED FREQUENCY · next replay setting, not radio state"));
        }
    }
    mOwnAddress->setText(mSnapshot.station.own_address.empty() ? view_text("not set") : from_utf8(mSnapshot.station.own_address));
    mProfileName->setText(view_text("Profile: ") + from_utf8(mSnapshot.station.profile_name));
    if (mSnapshot.station_on_modem)
    {
        // The station is on the modem: the PC's sound card says nothing about it.
        mInputCaption->setText(view_text("STATION · EMBEDDED MODEM"));
        mInputLine->setText(from_utf8(mSnapshot.station_source));
        mPhaseLine->setText(from_utf8(mSnapshot.station_detail));
    }
    else
    {
        mInputCaption->setText(view_text("STATION · THIS PC · RECEIVE INPUT"));
        mInputLine->setText(mSnapshot.input_name.empty() ? view_text("No receive input active") : from_utf8(mSnapshot.input_name));
        auto phase_line = phase_text(mSnapshot.phase) + QStringLiteral(" · ") +
                          (mSnapshot.live_input ? view_text("%1 captured frames").arg(mSnapshot.processed_frames) : view_text("input offset ") + format_offset(mSnapshot.processed_frames));
        if (!mSnapshot.status.empty())
        {
            phase_line += QStringLiteral(" · ") + from_utf8(mSnapshot.status);
        }
        mPhaseLine->setText(phase_line);
    }
    mFaultBanner->setText(from_utf8(mSnapshot.fault));
    mFaultBanner->setVisible(!mSnapshot.fault.empty() && !(mSnapshot.station_on_modem && mSnapshot.fault_is_local_input));

    QString first_reason;
    for (std::size_t index = 0U; index < operator_action_count; ++index)
    {
        if (mActionButtons[index] == nullptr)
        {
            continue;
        }
        const auto& state = mSnapshot.actions[index];
        const auto reason = state.available ? QString{} : from_utf8(state.reason);
        mActionButtons[index]->setToolTip(reason);
        // Only the ALE strip's own VISIBLE controls surface a reason here:
        // a legacy duplicate hidden by the typed panel must not steal the
        // caption, and once the typed station is live the Audio tab's
        // listening-monitor reason never stands in for station readiness
        // (which has its own line below the toolbar).
        const bool monitor_excluded = mStationSnapshot.has_value() && index == static_cast<std::size_t>(OperatorAction::monitor_audio);
        if (first_reason.isEmpty() && !reason.isEmpty() && mActionButtons[index]->isVisibleTo(this) && !monitor_excluded &&
            index >= static_cast<std::size_t>(OperatorAction::scan) && index <= static_cast<std::size_t>(OperatorAction::monitor_audio))
        {
            first_reason = reason;
        }
    }
    // Once the typed station panel is live it owns this caption: the
    // ordinary ALE route snapshot must not overwrite station readiness, and
    // each control's own reason stays on its tooltip.
    if (!mStationSnapshot)
    {
        mActionReason->setText(mSnapshot.ale_route_status.empty() ? first_reason : from_utf8(mSnapshot.ale_route_status));
    }
    // The receive route's own blocked reason renders VISIBLY beside its
    // control, typed-panel live or not: a disabled Enable-ALE-receive whose
    // cause is the station identity must never hide behind a tooltip while
    // an unrelated Scan prerequisite holds the prominent line.
    const auto& receive_route = mSnapshot.action(OperatorAction::route_ale);
    if (!receive_route.available && !receive_route.reason.empty())
    {
        mReceiveReadiness->setText(QStringLiteral("ALE receive: ") + from_utf8(receive_route.reason));
        mReceiveReadiness->setVisible(true);
    }
    else
    {
        mReceiveReadiness->setVisible(false);
    }
    mRouteLossLine->setText(view_text("Source delivery: %1 dropped frames · %2 gap events").arg(mSnapshot.ale_dropped_source_frames).arg(mSnapshot.ale_source_gap_events));
    // The health line tracks the authoritative counter on EVERY snapshot,
    // activity changed or not: a route toggle that resets the counter to 0
    // must clear it at once, never leaving a stale total on screen. The
    // developer log stays historical.
    if (mSnapshot.ale_source_gap_events > 0U)
    {
        mSourceHealth->setText(view_text("Source delivery gaps: %1 total · recent diagnostics in the developer Source diagnostics tab, not station traffic.").arg(mSnapshot.ale_source_gap_events));
        mSourceHealth->setVisible(true);
    }
    else
    {
        mSourceHealth->setVisible(false);
    }
    mCallReason->setText(mSnapshot.action(OperatorAction::call).available ? QString{} : from_utf8(mSnapshot.action(OperatorAction::call).reason));

    // Once the typed station panel is live it owns the channel and TX-policy
    // captions: a later legacy snapshot must not reintroduce the module
    // explainers over the real plan and arm state.
    if (!mStationSnapshot)
    {
        if (mSnapshot.input_name.empty())
        {
            mChannelEntry->setText(view_text("No receive input active."));
            mChannelDetail->setText(view_text("A channel plan needs the station channel module, which is not loaded."));
        }
        else
        {
            mChannelEntry->setText(from_utf8(mSnapshot.input_name) + QStringLiteral("\n") + format_frequency(effective_station().declared_frequency_hz));
            mChannelDetail->setText(mSnapshot.live_input ? view_text("Sound card input · no radio frequency readback") :
                                    view_text("Single file input · frequency is declared by the recording profile"));
        }
        mPolicyDetail->setText(view_text("Receive only. No TX policy module is loaded."));
    }

    mActivityCaption->setText(view_text("Newest first · up to %1 receptions").arg(operator_activity_capacity));
    const auto restored = mSnapshot.restored_activity_count;
    const auto restore_warning = from_utf8(mSnapshot.reception_restore_warning);
    const auto restore_visible = restored != 0U || !restore_warning.isEmpty();
    if (restore_visible)
    {
        auto restore_text = restored == 1U ? view_text("1 saved reception restored") : view_text("%1 saved receptions restored").arg(restored);
        if (!restore_warning.isEmpty())
        {
            restore_text += QStringLiteral(" · ") + restore_warning;
        }
        mReceptionRestoreStatus->setText(restore_text);
    }
    mReceptionRestoreStatus->setVisible(restore_visible);

    const auto& log = mSnapshot.reception_log;
    auto log_text = from_utf8(log.error.empty() ? log.status : log.error);
    if (!log_text.isEmpty())
    {
        log_text += view_text(" · %1 written · %2 missed").arg(log.written).arg(log.dropped);
    }
    if (!log.path.empty())
    {
        const auto path = log.path.u8string();
        log_text += QStringLiteral("\n") + QString::fromUtf8(reinterpret_cast<const char*>(path.data()), static_cast<qsizetype>(path.size()));
    }
    mReceptionLogStatus->setText(log_text);
    mReceptionLogStatus->setVisible(!log_text.isEmpty());

    if (new_diagnostics)
    {
        append_source_diagnostics();
    }
    if (rebuild)
    {
        rebuild_activity();
    }
    refresh_selection_detail();
}

const StationDraft& OperatorWorkspace::effective_station() const
{
    // Historical detail prefers the captured recording settings when present.
    return mSnapshot.replay_station ? *mSnapshot.replay_station : mSnapshot.station;
}

void OperatorWorkspace::set_link_state(const LinkStateView& state)
{
    QString line;
    switch (state.phase)
    {
    case LinkStateView::Phase::unknown:
        line = view_text("Link state not reported by the host.");
        break;
    case LinkStateView::Phase::idle:
        line = view_text("No link · not scanning.");
        break;
    case LinkStateView::Phase::scanning:
        line = view_text("Scanning.");
        break;
    case LinkStateView::Phase::sounding:
        line = view_text("Sounding.");
        break;
    case LinkStateView::Phase::calling:
        line = view_text("Calling %1...").arg(state.station);
        break;
    case LinkStateView::Phase::responding:
        line = view_text("Responding to %1...").arg(state.station);
        break;
    case LinkStateView::Phase::linked:
        line = view_text("LINKED to %1.").arg(state.station);
        break;
    case LinkStateView::Phase::unlinking:
        line = view_text("Unlinking from %1...").arg(state.station);
        break;
    case LinkStateView::Phase::faulted:
        line = view_text("Link faulted.");
        break;
    }
    if (!state.detail.isEmpty())
    {
        line += QStringLiteral(" · ") + state.detail;
    }
    mLinkStateLine->setText(line);
    // Unlink is needed cleanup while a link exists or is tearing down; it is
    // shown then regardless of command availability and hidden otherwise.
    mUnlink->setVisible(state.phase == LinkStateView::Phase::linked || state.phase == LinkStateView::Phase::unlinking);
}

void OperatorWorkspace::set_channel_plan(const std::optional<std::vector<ChannelRowView>>& plan)
{
    if (!plan.has_value())
    {
        mChannelTable->setVisible(false);
        mChannelTable->setRowCount(0);
        return;
    }
    mChannelEntry->setText(plan->empty() ? view_text("The reported channel plan is empty.") : view_text("%1 channels in the plan.").arg(plan->size()));
    mChannelDetail->setText(view_text("From the station channel module; the highlighted row is where the scan is now."));
    mChannelTable->setRowCount(static_cast<int>(plan->size()));
    for (int row = 0; row < static_cast<int>(plan->size()); ++row)
    {
        const auto& channel = (*plan)[static_cast<std::size_t>(row)];
        // ASCII marker: the triangle glyph is missing from common UI fonts.
        auto* name = new QTableWidgetItem((channel.is_current ? QStringLiteral("> ") : QString{}) + channel.name);
        auto* frequency = new QTableWidgetItem(format_frequency(channel.frequency_hz));
        auto* scan = new QTableWidgetItem(channel.in_scan_set ? view_text("scan") : QString{});
        if (channel.is_current)
        {
            auto bold = name->font();
            bold.setBold(true);
            name->setFont(bold);
            frequency->setFont(bold);
        }
        mChannelTable->setItem(row, 0, name);
        mChannelTable->setItem(row, 1, frequency);
        mChannelTable->setItem(row, 2, scan);
    }
    mChannelTable->setVisible(true);
}

void OperatorWorkspace::set_peer_report(const std::optional<PeerReportView>& report)
{
    if (!report.has_value())
    {
        mPeerReportValue->setText(view_text("No peer report received."));
        return;
    }
    QString text = view_text("From %1").arg(report->station);
    if (!report->received.isEmpty())
    {
        text += QStringLiteral(" · ") + report->received;
    }
    for (const auto& field : report->fields)
    {
        text += QStringLiteral("\n") + field.name + QStringLiteral(": ") + (field.reported ? field.value : view_text("not reported"));
    }
    mPeerReportValue->setText(text);
}

void OperatorWorkspace::set_station_commands(StationPanelCommands* commands)
{
    mStationCommands = commands;
    if (mStationSnapshot)
    {
        set_station_snapshot(*mStationSnapshot);
    }
}

void OperatorWorkspace::set_station_snapshot(const StationPanelSnapshot& snapshot)
{
    mStationSnapshot = snapshot;

    // Availability comes only from the copied snapshot's action states; a
    // missing binding keeps every control off with that reason.
    for (std::size_t i = 0U; i < mStationButtons.size(); ++i)
    {
        auto* button = mStationButtons[i];
        if (button == nullptr)
        {
            continue;
        }
        const auto& state = snapshot.actions[i];
        const bool usable = state.available && mStationCommands != nullptr;
        button->setEnabled(usable);
        if (mStationCommands == nullptr)
        {
            button->setToolTip(view_text("Typed ALE commands are not bound yet."));
        }
        else
        {
            button->setToolTip(state.reason.empty() ? button->text() : from_utf8(state.reason));
        }
    }
    // Show the selected global permission; keep Disable visible for checked cleanup retries.
    mStationButtons[static_cast<std::size_t>(StationAction::arm_transmit)]->setVisible(!snapshot.transmit_armed);
    mStationButtons[static_cast<std::size_t>(StationAction::disarm_transmit)]->setVisible(snapshot.transmit_armed || snapshot.transmit_cleanup_pending);

    // The strip line states the lifecycle exactly as reported.
    LinkStateView link{};
    link.station = from_utf8(snapshot.peer);
    QString detail = from_utf8(snapshot.detail);
    switch (snapshot.link)
    {
    case StationLinkPhase::idle:
        switch (snapshot.scan)
        {
        case StationScanPhase::stopped:
            link.phase = LinkStateView::Phase::idle;
            break;
        case StationScanPhase::tuning:
        case StationScanPhase::settling:
        case StationScanPhase::scanning:
            link.phase = LinkStateView::Phase::scanning;
            break;
        case StationScanPhase::signal_hold:
            link.phase = LinkStateView::Phase::scanning;
            detail = detail.isEmpty() ? view_text("holding on a signal") : view_text("holding on a signal") + QStringLiteral(" · ") + detail;
            break;
        case StationScanPhase::manual_hold:
            link.phase = LinkStateView::Phase::scanning;
            detail = detail.isEmpty() ? view_text("manual hold") : view_text("manual hold") + QStringLiteral(" · ") + detail;
            break;
        case StationScanPhase::faulted:
            link.phase = LinkStateView::Phase::faulted;
            break;
        }
        break;
    case StationLinkPhase::calling:
    case StationLinkPhase::waiting_for_response:
        link.phase = LinkStateView::Phase::calling;
        break;
    case StationLinkPhase::responding:
    case StationLinkPhase::waiting_for_ack:
        link.phase = LinkStateView::Phase::responding;
        break;
    case StationLinkPhase::linked:
        link.phase = LinkStateView::Phase::linked;
        break;
    case StationLinkPhase::retiring:
        link.phase = LinkStateView::Phase::unlinking;
        break;
    case StationLinkPhase::faulted:
        link.phase = LinkStateView::Phase::faulted;
        break;
    }
    // The scan can sit on a channel the host confirmed; say which, exactly.
    if (snapshot.current_channel && *snapshot.current_channel < snapshot.plan.channels.size())
    {
        detail += (detail.isEmpty() ? QString{} : QStringLiteral(" · ")) + view_text("on ") + from_utf8(snapshot.plan.channels[*snapshot.current_channel].name);
    }
    if (snapshot.confirmed_frequency_hz)
    {
        detail += (detail.isEmpty() ? QString{} : QStringLiteral(" · ")) + view_text("confirmed ") + format_frequency(snapshot.confirmed_frequency_hz);
    }
    if (snapshot.transmit_armed)
    {
        detail += (detail.isEmpty() ? QString{} : QStringLiteral(" · ")) + view_text("TX enabled");
    }
    link.detail = detail;
    set_link_state(link);

    // Group membership is ordered by stable channel IDs; current_channel is
    // an index into the shared catalog, never an index into this filtered view.
    const auto group = std::find_if(snapshot.plan.groups.begin(), snapshot.plan.groups.end(),
                                    [&snapshot](const auto& entry) { return entry.id == snapshot.plan.selected_group_id; });
    std::vector<ChannelRowView> rows;
    if (group != snapshot.plan.groups.end())
    {
        for (const auto& id : group->channel_ids)
        {
            const auto channel = std::find_if(snapshot.plan.channels.begin(), snapshot.plan.channels.end(), [&id](const auto& entry) { return entry.id == id; });
            if (channel == snapshot.plan.channels.end())
            {
                continue;
            }
            ChannelRowView row{};
            row.name = from_utf8(channel->name);
            row.frequency_hz = channel->frequency_hz;
            row.in_scan_set = true;
            row.is_current = snapshot.current_channel && *snapshot.current_channel < snapshot.plan.channels.size() &&
                             snapshot.plan.channels[*snapshot.current_channel].id == id;
            rows.push_back(row);
        }
    }
    set_channel_plan(rows);
    if (group == snapshot.plan.groups.end())
    {
        mChannelEntry->setText(view_text("No network / scan group selected."));
        mChannelDetail->setText(view_text("Choose a group in Settings → ALE channel plan, then Apply."));
    }
    else
    {
        mChannelEntry->setText(view_text("Network / scan group: %1").arg(from_utf8(group->name)));
        mChannelDetail->setText(view_text("%1 channels · %2 ms dwell. Highlight marks the confirmed channel.").arg(rows.size()).arg(group->dwell_ms));
    }

    // The peer's LQA report renders field by field with availability; it is
    // never condensed to one score and stays apart from the local votes.
    // Scan readiness: while stopped with Scan unavailable, the host's own
    // prerequisite reason shows prominently under the toolbar, verbatim and
    // without inventing a frequency or cause; it never hides a needed truth
    // behind an unrelated control's reason. Scanning or ready hides it.
    const auto& scan_state = snapshot.actions[static_cast<std::size_t>(StationAction::scan_start)];
    if (!scan_state.available && (snapshot.scan == StationScanPhase::stopped || snapshot.scan == StationScanPhase::faulted))
    {
        // "Scan: " names which operation the prerequisite belongs to; the
        // typed reason itself stays verbatim after the label.
        mStationReadiness->setText(QStringLiteral("Scan: ") + (scan_state.reason.empty() ? view_text("not ready yet; the station has not said why.") : from_utf8(scan_state.reason)));
        mStationReadiness->setVisible(true);
    }
    else
    {
        mStationReadiness->setVisible(false);
    }
    // The typed panel owns the strip caption; the readiness line above and
    // the lifecycle line below carry the station truth.
    mActionReason->clear();

    // The strip frequency becomes the typed panel's confirmed radio readback:
    // an unconfirmed frequency is said so, never substituted by a declared
    // value, and the legacy declared/unavailable captions stay away.
    mFrequencyValue->setText(snapshot.confirmed_frequency_hz ? format_frequency(snapshot.confirmed_frequency_hz) : view_text("not confirmed"));
    mFrequencyCaption->setText(view_text("CONFIRMED FREQUENCY · radio readback"));

    // The typed station surface replaces the legacy scan/sound/call QAction
    // duplicates: one control per operation once the panel is live, and no
    // later legacy snapshot resurrects them (it only toggles enabled state).
    for (const auto action : {OperatorAction::scan, OperatorAction::sound, OperatorAction::call})
    {
        if (auto* button = mActionButtons[static_cast<std::size_t>(action)])
        {
            button->setVisible(false);
        }
    }
    mCallReason->setVisible(false);

    // The exchange and TX-policy captions state the typed reality, never the
    // old receive-only placeholders.
    switch (snapshot.link)
    {
    case StationLinkPhase::linked:
        mExchangeState->setText(view_text("Linked exchange with %1.").arg(from_utf8(snapshot.peer)));
        break;
    case StationLinkPhase::calling:
    case StationLinkPhase::waiting_for_response:
    case StationLinkPhase::responding:
    case StationLinkPhase::waiting_for_ack:
        mExchangeState->setText(view_text("Link handshake in progress."));
        break;
    case StationLinkPhase::retiring:
        mExchangeState->setText(view_text("Link closing."));
        break;
    case StationLinkPhase::idle:
    case StationLinkPhase::faulted:
        mExchangeState->setText(snapshot.transmit_armed ? view_text("No active link.") : view_text("No active link · TX disabled."));
        break;
    }
    mPolicyDetail->setText(snapshot.transmit_armed
                               ? view_text("TX enabled. Transmissions require a confirmed, permitted channel and a ready station. Automatic replies also require Auto answer.")
                               : view_text("TX disabled. Receiving remains available."));

    if (!snapshot.transmit_permission_fault.empty())
    {
        mPolicyDetail->setText(mPolicyDetail->text() + QStringLiteral("\n") + from_utf8(snapshot.transmit_permission_fault));
    }

    if (snapshot.peer_lqa)
    {
        PeerReportView report{};
        report.station = from_utf8(snapshot.peer);
        report.fields.push_back({view_text("BER code"), snapshot.peer_lqa->ber_code ? QString::number(*snapshot.peer_lqa->ber_code) : QString{}, snapshot.peer_lqa->ber_code.has_value()});
        report.fields.push_back({view_text("SINAD"), snapshot.peer_lqa->sinad_db ? view_text("%1 dB").arg(*snapshot.peer_lqa->sinad_db) : QString{}, snapshot.peer_lqa->sinad_db.has_value()});
        report.fields.push_back({view_text("Multipath"), snapshot.peer_lqa->multipath_ms ? view_text("%1 ms").arg(*snapshot.peer_lqa->multipath_ms) : QString{}, snapshot.peer_lqa->multipath_ms.has_value()});
        set_peer_report(report);
    }
    else
    {
        set_peer_report(std::nullopt);
    }

    // The composer's eligibility follows the fresh snapshot.
    refresh_composer();
}

void OperatorWorkspace::trigger_station(StationAction action)
{
    if (mStationCommands == nullptr || !mStationSnapshot)
    {
        return;
    }
    const auto scope = mStationSnapshot->command_scope;
    switch (action)
    {
    case StationAction::scan_start:
        show_station_feedback(mStationCommands->scan(StationScanAction::start));
        return;
    case StationAction::scan_hold:
        show_station_feedback(mStationCommands->scan(StationScanAction::hold));
        return;
    case StationAction::scan_resume:
        show_station_feedback(mStationCommands->scan(StationScanAction::resume));
        return;
    case StationAction::scan_stop:
        show_station_feedback(mStationCommands->scan(StationScanAction::stop));
        return;
    case StationAction::arm_transmit:
        show_station_feedback(mStationCommands->set_transmit_enabled(true));
        return;
    case StationAction::disarm_transmit:
        show_station_feedback(mStationCommands->set_transmit_enabled(false));
        return;
    case StationAction::sound_twas:
        show_station_feedback(mStationCommands->sound(scope, StationSounding::twas));
        return;
    case StationAction::sound_tis:
        show_station_feedback(mStationCommands->sound(scope, StationSounding::tis));
        return;
    case StationAction::call:
    {
        const auto peer = mCallPeerEdit->text().trimmed();
        if (peer.isEmpty())
        {
            mStationFeedback->setText(view_text("Enter a peer address to call."));
            mStationFeedback->setVisible(true);
            return;
        }
        const auto utf8 = peer.toUtf8();
        show_station_feedback(mStationCommands->call(scope, std::string_view{utf8.constData(), static_cast<std::size_t>(utf8.size())}, mRequestLqa->isChecked()));
        return;
    }
    case StationAction::unlink:
        show_station_feedback(mStationCommands->unlink(scope));
        return;
    case StationAction::call_with_message:
    case StationAction::send_message:
    case StationAction::configure_channels:
    case StationAction::count:
        return;
    }
}

void OperatorWorkspace::show_station_feedback(const StationCommandResult& result)
{
    // Admission only, never completion: the lifecycle line and the snapshot
    // say what actually happened.
    auto text = result.status == ModuleStatus::ok ? view_text("Command accepted; progress shows above.") : view_text("Command refused.");
    if (!result.detail.empty())
    {
        text += QStringLiteral(" · ") + from_utf8(result.detail);
    }
    mStationFeedback->setText(text);
    mStationFeedback->setVisible(true);
}

namespace
{

// ST08B AMD draft rule: 1..90 characters from ASCII 0x20..0x5F (the AMD
// subset, which has no lowercase). Nothing is converted or truncated
// silently — an invalid draft only blocks dispatch with the exact reason.
[[nodiscard]] std::optional<QString> amd_text_problem(const QString& text)
{
    if (text.isEmpty())
    {
        return view_text("Enter a message (1..90 characters).");
    }
    if (text.size() > 90)
    {
        return view_text("Too long: %1/90 characters.").arg(text.size());
    }
    for (const auto ch : text)
    {
        const auto code = ch.unicode();
        if (code < 0x20U || code > 0x5FU)
        {
            if (code >= u'a' && code <= u'z')
            {
                return view_text("Lowercase is not in the AMD character set; use uppercase.");
            }
            return view_text("'%1' is outside the AMD character set (ASCII 0x20..0x5F).").arg(QString(ch));
        }
    }
    return std::nullopt;
}

} // namespace

void OperatorWorkspace::refresh_composer()
{
    const auto text = mMessageEdit->text();
    mMessageCount->setText(view_text("%1/90").arg(text.size()));
    QString reason;
    if (mStationCommands == nullptr)
    {
        reason = view_text("Typed ALE commands are not bound yet.");
    }
    else if (mRequestLqa->isChecked())
    {
        // Visible mutual exclusion; the tick is the operator's and is never
        // discarded silently.
        reason = view_text("The core cannot combine a directed LQA request with a message call; untick Request directed LQA to use Call with message.");
    }
    else if (const auto problem = amd_text_problem(text))
    {
        reason = *problem;
    }
    else if (mCallPeerEdit->text().trimmed().isEmpty())
    {
        reason = view_text("Enter a peer address.");
    }
    else if (!mStationSnapshot)
    {
        reason = view_text("No station state reported yet.");
    }
    else
    {
        // The frozen action's own availability: the same held-channel, arm,
        // confirmed-Radio, live-Audio and cleanup checks as a plain call,
        // published by the host.
        const auto& state = mStationSnapshot->actions[static_cast<std::size_t>(StationAction::call_with_message)];
        if (!state.available)
        {
            reason = state.reason.empty() ? view_text("Calling with a message is not available now.") : from_utf8(state.reason);
        }
    }
    mCallWithMessageButton->setEnabled(reason.isEmpty());
    mCallWithMessageButton->setToolTip(reason.isEmpty() ? mCallWithMessageButton->text() : reason);
    mMessageHelp->setText(reason.isEmpty()
                              ? view_text("Queued on admission; delivery is never confirmed here. Plain Call sends no message.")
                              : reason);

    QString send_reason;
    if (!mStationCommands || !mStationSnapshot || mStationSnapshot->link != StationLinkPhase::linked)
    {
        send_reason = view_text("Establish an ALE link to send a message.");
    }
    else if (const auto& state = mStationSnapshot->actions[static_cast<std::size_t>(StationAction::send_message)]; !state.available)
    {
        send_reason = state.reason.empty() ? view_text("Wait for the linked station to be ready for transmit.") : from_utf8(state.reason);
    }
    else if (mStationSnapshot->peer.empty() || mCallPeerEdit->text().trimmed() != from_utf8(mStationSnapshot->peer))
    {
        send_reason = view_text("Select the linked peer %1.").arg(from_utf8(mStationSnapshot->peer));
    }
    else if (const auto problem = amd_text_problem(text))
    {
        send_reason = *problem;
    }
    const auto send_tip = send_reason.isEmpty() ? mSendMessageButton->text() : send_reason;
    if (auto* send = mActions[static_cast<std::size_t>(OperatorAction::send_message)])
    {
        send->setEnabled(send_reason.isEmpty());
        send->setToolTip(send_tip);
        send->setStatusTip(send_reason);
    }
    else
    {
        mSendMessageButton->setEnabled(send_reason.isEmpty());
        mSendMessageButton->setToolTip(send_tip);
    }

    QString message_status;
    if (mStationSnapshot)
    {
        switch (mStationSnapshot->message)
        {
        case StationMessagePhase::idle: break;
        case StationMessagePhase::pending: message_status = view_text("Sending message. Waiting for local transmit to finish."); break;
        case StationMessagePhase::cancelling: message_status = view_text("Cancelling message. Waiting for transmit cleanup."); break;
        case StationMessagePhase::transmitted: message_status = view_text("Last message transmitted. Receipt is unconfirmed."); break;
        case StationMessagePhase::failed: message_status = view_text("Last message transmission failed."); break;
        case StationMessagePhase::cancelled: message_status = view_text("Last message transmission cancelled."); break;
        }
    }
    mSendMessageStatus->setText(message_status);
    mSendMessageStatus->setVisible(!message_status.isEmpty());
}

void OperatorWorkspace::trigger_call_with_message()
{
    const auto peer = mCallPeerEdit->text().trimmed();
    const auto text = mMessageEdit->text();
    if (mStationCommands == nullptr || !mStationSnapshot || mRequestLqa->isChecked() || peer.isEmpty() || amd_text_problem(text))
    {
        return;
    }
    const auto peer8 = peer.toUtf8();
    const auto text8 = text.toUtf8(); // the validated set is pure ASCII
    show_station_feedback(mStationCommands->call_with_message(mStationSnapshot->command_scope,
                                                              std::string_view{peer8.constData(), static_cast<std::size_t>(peer8.size())},
                                                              std::string_view{text8.constData(), static_cast<std::size_t>(text8.size())}));
    // The draft stays: admission is queued only and may still be rejected
    // or time out; the operator clears it when the exchange is done.
}

void OperatorWorkspace::trigger_send_message()
{
    if (!mSendMessageButton->isEnabled() || !mStationCommands || !mStationSnapshot)
    {
        return;
    }
    const auto peer = mCallPeerEdit->text().trimmed().toUtf8();
    const auto text = mMessageEdit->text().toUtf8();
    show_station_feedback(mStationCommands->send_message(mStationSnapshot->command_scope,
                                                         std::string_view{peer.constData(), static_cast<std::size_t>(peer.size())},
                                                         std::string_view{text.constData(), static_cast<std::size_t>(text.size())}));
}

void OperatorWorkspace::append_source_diagnostics()
{
    for (const auto& event : mSnapshot.source_diagnostics)
    {
        const ActivityKey key{event.session, event.sequence};
        if (std::find(mDiagnosticsSeen.begin(), mDiagnosticsSeen.end(), key) != mDiagnosticsSeen.end())
        {
            continue;
        }
        mDiagnosticsSeen.push_back(key);
        if (mDiagnosticsSeen.size() > 2U * operator_source_diagnostic_capacity)
        {
            mDiagnosticsSeen.erase(mDiagnosticsSeen.begin());
        }
        mDiagnosticsLog->appendPlainText(format_offset(event.sample_index) + QStringLiteral(" · ") + view_text("Discontinuity"));
    }
}

void OperatorWorkspace::rebuild_activity()
{
    const QSignalBlocker blocker{mActivityTable};
    mActivityTable->clearContents();
    const auto activity = mSnapshot.activity();
    const auto count = activity.size();
    const auto omitted_row = mSnapshot.omitted_activity > 0U ? 1U : 0U;
    mActivityTable->setRowCount(static_cast<int>(count + omitted_row));

    int restored_row = -1;
    int row = 0;
    for (std::size_t display = 0U; display < count; ++display)
    {
        const auto index = count - 1U - display; // newest first
        const auto& observation = activity[index];
        const bool saved = mSnapshot.is_saved_reception(observation);
        const auto time = observation_time(observation, saved);
        auto* time_item = new QTableWidgetItem(time);
        time_item->setToolTip(time);
        time_item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(index));
        mActivityTable->setItem(row, 0, time_item);
        mActivityTable->setItem(row, 1, new QTableWidgetItem(station_name(observation)));
        auto summary = kind_summary(observation);
        if (saved)
        {
            summary += view_text(" · Saved reception");
        }
        mActivityTable->setItem(row, 2, new QTableWidgetItem(summary));
        mActivityTable->setItem(row, 3, new QTableWidgetItem(votes_text(observation)));
        if (mSelectedKey && observation.session == mSelectedKey->first && observation.sequence == mSelectedKey->second)
        {
            restored_row = row;
        }
        ++row;
    }
    if (omitted_row != 0U)
    {
        // The whole summary row stays visible but never selectable.
        for (int column = 0; column < 4; ++column)
        {
            auto* cell = new QTableWidgetItem(column == 2 ? view_text("%1 older receptions omitted").arg(mSnapshot.omitted_activity) : QString{});
            cell->setFlags(Qt::ItemIsEnabled);
            mActivityTable->setItem(row, column, cell);
        }
    }

    if (restored_row >= 0)
    {
        mActivityTable->selectRow(restored_row);
    }
    else
    {
        mSelectedKey.reset();
        mActivityTable->clearSelection();
    }

    // F53: the received-message history is a pure projection of this same
    // bounded activity, rebuilt only here - with the activity itself - so an
    // unchanged refresh never disturbs the panel's search or selection.
    mMessageHistory->apply_snapshot(make_received_message_history(activity, mSnapshot.omitted_activity));
}

std::optional<std::string> OperatorWorkspace::saveable_selected_address() const
{
    const auto* observation = selected_observation();
    return observation == nullptr ? std::nullopt : saveable_origin(*observation);
}

const AleRxObservation* OperatorWorkspace::selected_observation() const
{
    if (!mSelectedKey)
    {
        return nullptr;
    }
    const auto activity = mSnapshot.activity();
    const auto found = std::find_if(activity.begin(), activity.end(),
                                    [this](const AleRxObservation& observation) { return observation.session == mSelectedKey->first && observation.sequence == mSelectedKey->second; });
    return found == activity.end() ? nullptr : &*found;
}

void OperatorWorkspace::refresh_selection_detail()
{
    const auto* observation = selected_observation();
    if (mSaveContactButton != nullptr)
    {
        mSaveContactButton->setEnabled(observation != nullptr && saveable_origin(*observation).has_value());
    }
    if (observation == nullptr)
    {
        mPrefillKey.reset();
        mSelectedTitle->setText(view_text("No station selected"));
        mSelectedSubtitle->setText(view_text("Select a heard-traffic row for its retained detail."));
        mQualityDetail->setPlainText(view_text("No selection."));
        mMessageDetail->setPlainText(view_text("No selection."));
        mRawDetail->setPlainText(view_text("No selection."));
    }
    else
    {
        mSelectedTitle->setText(station_name(*observation));
        const bool saved = mSnapshot.is_saved_reception(*observation);
        const bool live = observation->source_kind == AudioSourceKind::device;
        const auto frequency = live ? observation->confirmed_frequency_hz : observation->declared_frequency_hz;
        const auto source = saved ? view_text("Saved reception") : live ? view_text("Live Audio") : view_text("Replay");
        auto subtitle = kind_summary(*observation) + QStringLiteral("\n") + source + QStringLiteral(" · ") + observation_time(*observation, saved);
        if (frequency)
        {
            subtitle += QStringLiteral(" · ") + (live ? view_text("confirmed ") : view_text("declared ")) +
                        format_megahertz(*frequency) + QStringLiteral(" MHz");
        }
        else
        {
            subtitle += live ? view_text(" · Frequency unconfirmed") : view_text(" · Frequency not declared");
        }
        mSelectedSubtitle->setText(subtitle);
        // Selecting a heard station aims the typed Call at it — but only on a
        // TRUE selection change: a snapshot refresh with the same selection
        // never rewrites the operator's manual peer edit.
        if (mSelectedKey != mPrefillKey)
        {
            const auto origin = from_array(observation->origin_address);
            if (!origin.isEmpty())
            {
                mCallPeerEdit->setText(origin);
            }
            mPrefillKey = mSelectedKey;
        }

        QString quality = view_text("Vote disagreements measure local decoder agreement.\n");
        if (observation->frame && observation->frame->local_quality)
        {
            quality += view_text("Measured here: %1/48 mean disagreements over %2 words.\n")
                           .arg(observation->frame->local_quality->mean_vote_disagreements)
                           .arg(observation->frame->local_quality->word_count);
        }
        else
        {
            quality += view_text("No local quality measurement for this observation.\n");
        }
        if (observation->frame && observation->frame->estimated_snr)
        {
            quality += view_text("Estimated SNR: %1 dB (ALE tone bands).\n").arg(observation->frame->estimated_snr->db, 0, 'f', 0);
        }
        else
        {
            quality += view_text("Estimated SNR unavailable: no usable recent quiet baseline and signal pair.\n");
        }
        if (observation->frame)
        {
            for (std::size_t index = 0U; index < observation->frame->command_count; ++index)
            {
                const auto& command = observation->frame->commands[index];
                if (command.kind != AleCommandKind::lqa || !command.peer_lqa)
                {
                    continue;
                }
                quality += view_text("Peer LQA:");
                quality += command.peer_lqa->ber_code ? view_text(" BER code %1.").arg(*command.peer_lqa->ber_code) : view_text(" BER: not reported.");
                quality += command.peer_lqa->sinad_db ? view_text(" SINAD %1 dB.").arg(*command.peer_lqa->sinad_db) : view_text(" SINAD: not reported.");
                quality += command.peer_lqa->multipath_ms ? view_text(" Multipath %1 ms.").arg(*command.peer_lqa->multipath_ms) : view_text(" Multipath: not reported.");
                if (command.peer_lqa->report_requested)
                {
                    quality += view_text(" Report requested.");
                }
                quality += QStringLiteral("\n");
            }
        }
        mQualityDetail->setPlainText(saved ? view_text("Quality detail was not recorded for this saved reception.") : quality);

        QString messages;
        if (observation->frame)
        {
            for (std::size_t index = 0U; index < observation->frame->command_count; ++index)
            {
                const auto& command = observation->frame->commands[index];
                if (command.kind != AleCommandKind::amd)
                {
                    continue;
                }
                messages += from_array(command.text);
                if (!command.valid)
                {
                    messages += view_text(" (invalid)");
                }
                messages += QStringLiteral("\n");
            }
        }
        if (saved)
        {
            mMessageDetail->setPlainText(view_text("AMD detail was not recorded for this saved reception."));
        }
        else
        {
            mMessageDetail->setPlainText(messages.isEmpty() ? view_text("No AMD messages in this observation.") : messages);
        }

        QString raw;
        if (observation->frame)
        {
            raw += view_text("First sample %1 · raw words %2 (%3 omitted)\n").arg(observation->frame->first_sample).arg(observation->frame->raw_word_count).arg(observation->frame->raw_words_omitted);
            for (std::size_t index = 0U; index < observation->frame->raw_word_count; ++index)
            {
                raw += QStringLiteral("%1 ").arg(observation->frame->raw_words[index], 6, 16, QLatin1Char('0'));
                if (index % 8U == 7U)
                {
                    raw += QStringLiteral("\n");
                }
            }
        }
        else
        {
            raw = view_text("No frame detail for this observation.");
        }
        mRawDetail->setPlainText(saved ? view_text("Raw frame detail was not recorded for this saved reception.") : raw);
    }

    QString timing = view_text("Phase: %1\n").arg(phase_text(mSnapshot.phase));
    timing += view_text("Modules: %1\n").arg(provider_text(mSnapshot.providers));
    if (mSnapshot.live_input)
    {
        timing += view_text("Captured frames: %1\n").arg(mSnapshot.processed_frames);
    }
    else
    {
        timing += view_text("Processed frames: %1 (input offset %2)\n").arg(mSnapshot.processed_frames).arg(format_offset(mSnapshot.processed_frames));
    }
    timing += view_text("Dropped observations: %1 · omitted activity: %2\n").arg(mSnapshot.dropped_observations).arg(mSnapshot.omitted_activity);
    timing += view_text("Snapshot revision: %1\n").arg(mSnapshot.revision);
    if (mSnapshot.session)
    {
        timing += view_text("Session %1 · generation %2\n").arg(mSnapshot.session->session).arg(mSnapshot.session->generation);
    }
    if (mSnapshot.replay_station)
    {
        timing += view_text("Input station: %1 · declared %2\n")
                      .arg(mSnapshot.replay_station->own_address.empty() ? view_text("not set") : from_utf8(mSnapshot.replay_station->own_address))
                      .arg(format_frequency(mSnapshot.replay_station->declared_frequency_hz));
    }
    mTimingDetail->setPlainText(timing);
}

} // namespace modem_app::terminal
