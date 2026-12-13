/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once
#include "audio_panel_contract.hpp"
#include <QWidget>
#include <optional>
class QLabel;
class QPushButton;
class QShowEvent;
namespace modem_app::terminal
{
class AudioSettingsView;
// Owns one device draft and its asynchronous discovery state. Collapsing the
// containing Setup section never resets edits; updates continue while hidden.
class AudioSetupView final : public QWidget
{
public:
    explicit AudioSetupView(AudioPanelCommands& commands, QWidget* parent = nullptr);
    void open_draft(const AudioPanelSnapshot& snapshot);
    void update_snapshot(const AudioPanelSnapshot& snapshot);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void request_refresh();
    AudioPanelCommands* mAudioCommands;
    AudioSettingsView* mAudioSettings;
    QPushButton* mRefreshAudio;
    QLabel* mAudioFeedback;
    std::optional<AudioPanelSnapshot> mPrevious{};
    bool mAudioRefreshPending{};
    bool mDiscoverOnOpen{};
};
} // namespace modem_app::terminal
