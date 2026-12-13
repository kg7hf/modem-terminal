/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_setup_view.hpp"
#include "audio_settings_view.hpp"
#include "settings_editor_style.hpp"
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QVBoxLayout>
namespace modem_app::terminal
{
namespace
{
QString text(std::string_view value)
{
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}
} // namespace
AudioSetupView::AudioSetupView(AudioPanelCommands& commands, QWidget* parent)
    : QWidget(parent), mAudioCommands(&commands), mAudioSettings(new AudioSettingsView(commands, this)), mRefreshAudio(new QPushButton(text("Refresh devices"), this)), mAudioFeedback(new QLabel(this))
{
    setObjectName(QStringLiteral("audioSetupView"));
    setStyleSheet(QString::fromLatin1(settings_editor_style));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mRefreshAudio->setObjectName(QStringLiteral("terminalSettingsRefreshAudio"));
    mRefreshAudio->setAutoDefault(false);
    mRefreshAudio->setToolTip(text("Refresh devices while keeping this draft."));
    mAudioFeedback->setObjectName(QStringLiteral("terminalAudioSettingsFeedback"));
    mAudioFeedback->setTextFormat(Qt::PlainText);
    mAudioFeedback->setWordWrap(true);
    layout->addWidget(mRefreshAudio, 0, Qt::AlignLeft);
    layout->addWidget(mAudioSettings, 1);
    layout->addWidget(mAudioFeedback);
    connect(mRefreshAudio, &QPushButton::clicked, this, &AudioSetupView::request_refresh);
}
void AudioSetupView::open_draft(const AudioPanelSnapshot& snapshot)
{
    mPrevious.reset();
    mDiscoverOnOpen = !mAudioRefreshPending;
    update_snapshot(snapshot);
}
void AudioSetupView::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    mDiscoverOnOpen = !mAudioRefreshPending;
    if (mPrevious)
    {
        update_snapshot(*mPrevious);
    }
}
void AudioSetupView::request_refresh()
{
    mDiscoverOnOpen = false;
    const auto result = mAudioCommands->refresh_devices();
    mAudioRefreshPending = result.status == ModuleStatus::ok;
    mRefreshAudio->setEnabled(!mAudioRefreshPending);
    mAudioSettings->setEnabled(!mAudioRefreshPending);
    mAudioFeedback->setText(mAudioRefreshPending ? text("Refreshing Audio devices") : text(result.detail));
}

void AudioSetupView::update_snapshot(const AudioPanelSnapshot& current)
{
    const auto* previous = mPrevious ? &*mPrevious : nullptr;

    const auto& refresh = current.action(AudioPanelAction::refresh_devices);
    const bool refresh_finished = mAudioRefreshPending && refresh.available;
    const bool applied = previous != nullptr && previous->settings_revision != current.settings_revision;
    if (previous == nullptr || applied)
    {
        mAudioSettings->open_draft(current);
    }
    else if (refresh_finished)
    {
        mAudioSettings->refresh_catalog(current);
    }
    else
    {
        const auto update_choices = [this](AudioFormatTarget target, const AudioFormatChoices& now, const AudioFormatChoices& before)
        {
            if (now.device != before.device || now.phase != before.phase || now.formats != before.formats || now.truncated != before.truncated || now.reason != before.reason)
            {
                mAudioSettings->set_format_choices(target, now);
            }
        };
        update_choices(AudioFormatTarget::capture, current.capture_formats, previous->capture_formats);
        update_choices(AudioFormatTarget::playback, current.playback_formats, previous->playback_formats);
        update_choices(AudioFormatTarget::monitor, current.monitor_formats, previous->monitor_formats);
    }
    if (refresh_finished)
    {
        mAudioRefreshPending = false;
        mAudioSettings->setEnabled(true);
    }
    mRefreshAudio->setEnabled(refresh.available && !mAudioRefreshPending);
    mAudioSettings->set_apply_state(current.apply_settings);
    mAudioSettings->set_capture_meter(current.source_kind == AudioSourceKind::device ? current.input.meter : std::nullopt);
    if (!current.fault.empty())
    {
        mAudioFeedback->setText(text(current.fault));
    }
    else if (applied || refresh_finished)
    {
        mAudioFeedback->setText(text(current.status));
    }
    else if (previous == nullptr || !previous->fault.empty())
    {
        mAudioFeedback->clear();
    }
    if (mDiscoverOnOpen && refresh.available && !mAudioRefreshPending)
    {
        request_refresh();
    }
    mPrevious = current;
}
} // namespace modem_app::terminal
