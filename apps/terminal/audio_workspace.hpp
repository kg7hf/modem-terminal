/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_panel_contract.hpp"
#include "operator_contract.hpp"

#include <QWidget>

#include <array>
#include <functional>
#include <optional>

class QAction;
class QCheckBox;
class QFrame;
class QLabel;
class QSlider;
class QToolButton;

namespace modem_app::terminal
{

class AudioLevelBar;

// The Audio module tab, device-first (Paul's corrected ST07B scope): the page
// selects and controls a real sound card, and an RT1170 appears here only as
// a USB audio device, never through board-specific controls. Physical
// capture/playback devices with requested versus actual format, Start/Stop,
// dBFS meters and supported hardware level readback are the primary content,
// with the separate listening monitor and the playback owner/health/fault
// below. WAV replay is available in an expandable developer area with explicit
// source selection. Recording has a separate tab. The Audio input is
// only ever the one the applied settings chose, and a device open failure
// shows its fault and never switches to a file. The Audio widget never owns
// a second capture device or a file writer. ALE routing, decoding and
// subscription controls are a framework and module concern and do not appear
// here. Everything renders from the copied AudioPanelSnapshot; a missing
// meter or actual format is shown as unavailable, never invented. User input
// goes through the borrowed AudioPanelCommands, which outlives this widget;
// without one, every control is disabled with the reason shown. No device,
// worker, module or controller logic lives here; children are Qt parent
// owned.
class AudioWorkspace final : public QWidget
{
public:
    explicit AudioWorkspace(const std::array<QAction*, operator_action_count>& actions, QWidget* parent = nullptr);
    AudioWorkspace(const std::array<QAction*, operator_action_count>& actions, AudioPanelCommands& commands, QWidget* parent = nullptr);

    // Legacy operator snapshots carry ALE/replay state, which this page no
    // longer renders; the call is kept for the existing shell wiring.
    void set_snapshot(const OperatorSnapshot& snapshot);
    void set_audio_snapshot(const AudioPanelSnapshot& snapshot);
    void set_audio_supervision(const AudioSupervisionSnapshot& snapshot);

private:
    AudioWorkspace(const std::array<QAction*, operator_action_count>& actions, AudioPanelCommands* commands, QWidget* parent);

    void trigger(AudioPanelAction action);
    void send_monitor();
    void send_rx_level();
    void send_tx_level();
    void refresh_level_controls(const AudioPanelSnapshot& snapshot);
    void show_command_feedback(const AudioActionResult& result);

    std::array<QAction*, operator_action_count> mActions{};
    AudioPanelCommands* mCommands{};
    std::optional<AudioPanelSnapshot> mAudioSnapshot{};
    bool mUpdatingControls{};

    QLabel* mSourceKindValue{};
    std::array<QToolButton*, audio_panel_action_count> mAudioButtons{};
    QLabel* mAudioActionReason{};
    QLabel* mCommandFeedback{};

    std::array<QLabel*, 2U> mDeviceValue{};
    std::array<QLabel*, 2U> mDeviceFormat{};
    std::array<QLabel*, 2U> mLevelValue{};

    QToolButton* mDeveloperToggle{};
    QFrame* mDeveloperPanel{};
    QToolButton* mFileStart{};
    QToolButton* mFileStop{};
    QLabel* mFileValue{};
    QLabel* mSourceFormatValue{};
    QLabel* mFilePositionValue{};

    QLabel* mInputStateValue{};
    AudioLevelBar* mInputMeterBar{};
    QLabel* mInputMeterValue{};
    QLabel* mInputCounters{};
    QLabel* mPlaybackStateValue{};
    AudioLevelBar* mPlaybackMeterBar{};
    QLabel* mPlaybackMeterValue{};
    QLabel* mPlaybackCounters{};
    QSlider* mRxLevelSlider{};
    QLabel* mRxLevelValue{};
    std::optional<std::uint64_t> mRxLevelAdmittedRevision{};
    std::optional<std::uint64_t> mTxLevelAdmittedRevision{};
    bool mRxLevelRefused{};
    bool mTxLevelRefused{};
    AudioLevelBar* mAleMeterBar{};
    QLabel* mAleMeterValue{};
    QSlider* mTxLevelSlider{};
    QLabel* mTxLevelValue{};
    std::optional<SubscriptionId> mAleSubscriber{};

    QLabel* mMonitorNote{};
    QCheckBox* mMonitorMute{};
    QSlider* mMonitorVolume{};
    QLabel* mOwnerValue{};
    QLabel* mAudioStatusLine{};
    QLabel* mSupervisionStatus{};
    QLabel* mAudioFaultBanner{};
    // Device recovery (V1-01): where the host stands, and the explicit Reconnect.
    QLabel* mRecoveryStatus{};
    QToolButton* mReconnect{};
};

} // namespace modem_app::terminal
