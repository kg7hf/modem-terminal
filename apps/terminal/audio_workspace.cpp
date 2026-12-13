/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_workspace.hpp"

#include "audio_level_bar.hpp"

#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QSlider>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>

#include <cstring>
#include <utility>

namespace modem_app::terminal
{
namespace
{

QString view_text(const char* text)
{
    return QCoreApplication::translate("AudioWorkspace", text);
}

QString health_text(const HealthSnapshot& health)
{
    switch (health.health)
    {
    case ActivityHealth::unsupervised: return view_text("Unsupervised");
    case ActivityHealth::healthy: return health.ever_published ? view_text("Healthy") : view_text("Waiting for progress");
    case ActivityHealth::idle: return view_text("Idle");
    case ActivityHealth::waiting_on_dependency: return view_text("Waiting");
    case ActivityHealth::degraded: return view_text("Degraded");
    case ActivityHealth::stalled: return view_text("Stalled");
    case ActivityHealth::recovering: return view_text("Recovering");
    case ActivityHealth::unavailable: return view_text("Unavailable");
    case ActivityHealth::needs_attention: return view_text("Needs attention");
    }
    return {};
}

QString from_utf8(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

// The visible level readout is a plain, smoothly tracking percent
// (0.0%..100.0%; 0 mutes, 100% leaves the stream unchanged — the captions
// say so). Pending is internal state only; refusals surface through the
// separate command feedback line and the applied value is restored, so no
// suffix ever makes the label jump mid-drag.
[[nodiscard]] QString level_percent_text(std::uint32_t level)
{
    return QString::number(static_cast<double>(level > 10000U ? 10000U : level) / 100.0, 'f', 1) + QStringLiteral("%");
}

template <std::size_t N> QString from_owned(const std::array<char, N>& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(::strnlen(text.data(), text.size())));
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

QString encoding_text(AudioEncoding encoding)
{
    switch (encoding)
    {
    case AudioEncoding::signed_pcm:
        return view_text("PCM");
    case AudioEncoding::unsigned_pcm:
        return view_text("unsigned PCM");
    case AudioEncoding::ieee_float:
        return view_text("float");
    }
    return view_text("unknown encoding");
}

// The exact published format, including valid-vs-container width; padding
// bits are shown, never silently relabeled as acquired precision.
QString format_text(const AudioFormat& format)
{
    auto text = view_text("%1 Hz · %2 %3-bit").arg(format.sample_rate_hz).arg(encoding_text(format.encoding)).arg(format.valid_bits);
    if (format.valid_bits != format.container_bits)
    {
        text += view_text(" in %1-bit").arg(format.container_bits);
    }
    if (format.byte_order == AudioByteOrder::big_endian)
    {
        text += view_text(" BE");
    }
    text += view_text(" · %1 ch").arg(format.channels);
    return text;
}

QString stream_phase_text(AudioStreamPhase phase)
{
    switch (phase)
    {
    case AudioStreamPhase::stopped:
        return view_text("Stopped");
    case AudioStreamPhase::starting:
        return view_text("Starting");
    case AudioStreamPhase::running:
        return view_text("Running");
    case AudioStreamPhase::paused:
        return view_text("Paused");
    case AudioStreamPhase::eof:
        return view_text("End of file");
    case AudioStreamPhase::stopping:
        return view_text("Stopping");
    case AudioStreamPhase::cleanup_pending:
        return view_text("Cleanup pending");
    case AudioStreamPhase::faulted:
        return view_text("Faulted");
    }
    return view_text("Unknown");
}

QString playback_phase_text(AudioPlaybackPhase phase)
{
    switch (phase)
    {
    case AudioPlaybackPhase::accepting:
        return view_text("Accepting samples");
    case AudioPlaybackPhase::draining:
        return view_text("Draining");
    case AudioPlaybackPhase::played:
        return view_text("Played to completion");
    case AudioPlaybackPhase::cancelling:
        return view_text("Cancelling");
    case AudioPlaybackPhase::cancelled:
        return view_text("Cancelled");
    case AudioPlaybackPhase::cleanup_pending:
        return view_text("Cleanup pending");
    case AudioPlaybackPhase::faulted:
        return view_text("Faulted");
    }
    return view_text("Unknown");
}

QString monitor_state_text(AudioMonitorState state)
{
    switch (state)
    {
    case AudioMonitorState::stopped:
        return view_text("Monitor stopped.");
    case AudioMonitorState::running:
        return view_text("Monitor running.");
    case AudioMonitorState::busy:
        return view_text("Monitor endpoint busy.");
    case AudioMonitorState::unavailable:
        return view_text("Monitor unavailable.");
    case AudioMonitorState::faulted:
        return view_text("Monitor faulted.");
    }
    return view_text("Unknown monitor state.");
}

// Submitted/captured digital PCM level, never RF or speaker power.
QString meter_text(const std::optional<AudioMeter>& meter)
{
    if (!meter)
    {
        return view_text("Level not measured.");
    }
    auto text = view_text("Peak %1 dBFS · RMS %2 dBFS").arg(meter->peak_dbfs, 0, 'f', 1).arg(meter->rms_dbfs, 0, 'f', 1);
    if (meter->clipped_samples != 0U)
    {
        text += QStringLiteral(" · ") + view_text("CLIPPING (%1 samples)").arg(meter->clipped_samples);
    }
    return text;
}

// The readable descriptor name when the device list still carries it, the raw
// id otherwise; bold escaped rich text so the chosen device stands out while
// status and format stay normal weight.
QString device_name_html(const AudioDeviceId& id, const std::vector<AudioDeviceDescriptor>& devices)
{
    QString name = from_owned(id.value);
    for (const auto& descriptor : devices)
    {
        if (descriptor.id.value == id.value && descriptor.name[0] != '\0')
        {
            name = from_owned(descriptor.name);
            break;
        }
    }
    return QStringLiteral("<b>") + name.toHtmlEscaped() + QStringLiteral("</b>");
}

QString level_text(const char* which, const std::optional<AudioHardwareLevel>& level)
{
    if (!level)
    {
        return view_text("%1 hardware level: not supported by this device.").arg(view_text(which));
    }
    const auto unit = level->unit == AudioLevelUnit::decibels ? view_text("dB") : view_text("%");
    return view_text("%1 hardware level: %2 %3 (range %4 to %5)").arg(view_text(which)).arg(level->current, 0, 'f', 1).arg(unit).arg(level->minimum, 0, 'f', 1).arg(level->maximum, 0, 'f', 1);
}

constexpr auto kAudioStyle = R"(
    QWidget#audioWorkspaceRoot {
        background-color: #f3f6f8;
        color: #142b40;
    }
    QFrame#audioPanel {
        background-color: #ffffff;
        border: 1px solid #d4dee7;
        border-radius: 6px;
    }
    QLabel { color: #142b40; }
    QLabel#audioCaption, QLabel#audioReason {
        color: #496177;
    }
    QLabel#audioReason { font-size: 8pt; }
    QLabel#audioTitle { font-weight: 600; }
    QLabel#audioValue {
        font-size: 12pt;
        font-weight: 600;
    }
    QLabel#audioNote {
        background-color: #f3f6f8;
        border: 1px solid #d4dee7;
        border-radius: 5px;
        padding: 6px 8px;
        color: #496177;
    }
    QLabel#audioFault {
        background-color: #fbeaea;
        color: #8c2f39;
        border: 1px solid #e4b4ba;
        border-radius: 5px;
        padding: 4px 8px;
    }
    QToolButton {
        background-color: #e0f1ee;
        color: #005952;
        border: 1px solid #9fc9c4;
        border-radius: 5px;
        padding: 5px 10px;
    }
    QToolButton:disabled {
        background-color: #eef2f5;
        color: #8ba0b2;
        border-color: #d4dee7;
    }
    QToolButton:hover {
        background-color: #cfe9e4;
    }
    QCheckBox, QSlider { color: #142b40; }
    QScrollArea {
        border: none;
        background: transparent;
    }
)";

QFrame* panel(QWidget* parent, QVBoxLayout*& column)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("audioPanel"));
    column = new QVBoxLayout(frame);
    column->setContentsMargins(12, 10, 12, 10);
    column->setSpacing(4);
    return frame;
}

QLabel* caption(QWidget* parent, const char* text)
{
    auto* label = plain_label(parent, "audioCaption");
    label->setText(view_text(text));
    return label;
}

constexpr std::size_t index(AudioPanelAction action)
{
    return static_cast<std::size_t>(action);
}

struct AudioButtonSpec
{
    AudioPanelAction action;
    const char* object_name;
    const char* label;
};

constexpr auto audio_buttons = std::to_array<AudioButtonSpec>({
    {AudioPanelAction::refresh_devices, "audioRefreshDevices", "Refresh devices"},
    {AudioPanelAction::open_file, "audioOpenFile", "Open recording..."},
    {AudioPanelAction::start, "audioStart", "Start audio"},
    {AudioPanelAction::pause_resume, "audioPauseResume", "Pause/Resume"},
    {AudioPanelAction::stop, "audioStop", "Stop audio"},
    {AudioPanelAction::abort_playback, "audioAbortPlayback", "Stop output"},
    {AudioPanelAction::monitor, "audioMonitorToggle", "Monitor"},
});

} // namespace

AudioWorkspace::AudioWorkspace(const std::array<QAction*, operator_action_count>& actions, QWidget* parent) : AudioWorkspace(actions, nullptr, parent) {}

AudioWorkspace::AudioWorkspace(const std::array<QAction*, operator_action_count>& actions, AudioPanelCommands& commands, QWidget* parent)
    : AudioWorkspace(actions, &commands, parent)
{
}

AudioWorkspace::AudioWorkspace(const std::array<QAction*, operator_action_count>& actions, AudioPanelCommands* commands, QWidget* parent)
    : QWidget(parent), mActions(actions), mCommands(commands)
{
    setObjectName(QStringLiteral("audioWorkspaceRoot"));
    setStyleSheet(QString::fromLatin1(kAudioStyle));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget(scroll);
    content->setObjectName(QStringLiteral("audioWorkspaceRoot"));
    auto* column = new QVBoxLayout(content);
    column->setContentsMargins(12, 12, 12, 12);
    column->setSpacing(8);
    scroll->setWidget(content);
    root->addWidget(scroll);

    // Create the Audio-owned action buttons; the panels below place them.
    for (const auto& spec : audio_buttons)
    {
        auto* button = new QToolButton(content);
        button->setObjectName(QLatin1String(spec.object_name));
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setText(view_text(spec.label));
        button->setEnabled(false);
        const auto action = spec.action;
        connect(button, &QToolButton::clicked, this, [this, action] { trigger(action); });
        mAudioButtons[index(spec.action)] = button;
    }
    // No snapshot yet means no output is known: Stop output appears once a
    // playback owner is reported and stays until the output is fully released.
    mAudioButtons[index(AudioPanelAction::abort_playback)]->setVisible(false);
    // The configured sound card streams continuously to every registered
    // plugin (Paul's lifecycle correction): the page offers NO native
    // Start/Stop. The contract actions remain for the developer file
    // transport, whose own buttons dispatch them in file mode.
    mAudioButtons[index(AudioPanelAction::start)]->setVisible(false);
    mAudioButtons[index(AudioPanelAction::stop)]->setVisible(false);

    // Primary: the real sound card. Devices, exact formats, levels and the
    // device transport come first.
    QVBoxLayout* device_column{};
    auto* device_panel = panel(content, device_column);
    device_column->addWidget(caption(device_panel, "SOUND DEVICE"));
    mSourceKindValue = plain_label(device_panel, "audioSourceKind");
    device_column->addWidget(mSourceKindValue);
    const std::array<const char*, 2U> device_names{"audioCaptureDevice", "audioPlaybackDevice"};
    const std::array<const char*, 2U> format_names{"audioCaptureFormat", "audioPlaybackFormat"};
    const std::array<const char*, 2U> level_names{"audioCaptureLevel", "audioPlaybackLevel"};
    const std::array<const char*, 2U> device_captions{"Capture", "Playback"};
    for (std::size_t i = 0U; i < 2U; ++i)
    {
        device_column->addWidget(caption(device_panel, device_captions[i]));
        mDeviceValue[i] = plain_label(device_panel, device_names[i]);
        // Rich text so the chosen device name renders bold; every dynamic
        // piece placed into it is HTML-escaped at the render site.
        mDeviceValue[i]->setTextFormat(Qt::RichText);
        device_column->addWidget(mDeviceValue[i]);
        mDeviceFormat[i] = plain_label(device_panel, format_names[i]);
        device_column->addWidget(mDeviceFormat[i]);
        mLevelValue[i] = plain_label(device_panel, level_names[i]);
        device_column->addWidget(mLevelValue[i]);
    }
    auto* transport_row = new QHBoxLayout;
    transport_row->setSpacing(6);
    for (const auto action : {AudioPanelAction::refresh_devices, AudioPanelAction::abort_playback})
    {
        transport_row->addWidget(mAudioButtons[index(action)]);
    }
    transport_row->addStretch();
    device_column->addLayout(transport_row);
    mAudioActionReason = plain_label(device_panel, "audioTransportReason");
    device_column->addWidget(mAudioActionReason);
    mCommandFeedback = plain_label(device_panel, "audioCommandFeedback");
    mCommandFeedback->setVisible(false);
    device_column->addWidget(mCommandFeedback);
    column->addWidget(device_panel);

    // Developer tools, collapsed by default: WAV replay transport with the
    // explicit source selection truth.
    // Selecting a file source happens only through the applied settings; a
    // device open failure renders its fault above and never switches here.
    mDeveloperToggle = new QToolButton(content);
    mDeveloperToggle->setObjectName(QStringLiteral("audioDeveloperToggle"));
    mDeveloperToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mDeveloperToggle->setArrowType(Qt::RightArrow);
    mDeveloperToggle->setCheckable(true);
    mDeveloperToggle->setText(view_text("Developer tools: file replay"));
    column->addWidget(mDeveloperToggle);
    QVBoxLayout* developer_column{};
    mDeveloperPanel = panel(content, developer_column);
    mDeveloperPanel->setObjectName(QStringLiteral("audioDeveloperPanel"));
    mDeveloperPanel->setVisible(false);
    connect(mDeveloperToggle, &QToolButton::toggled, this, [this](bool open)
    {
        mDeveloperPanel->setVisible(open);
        mDeveloperToggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    });
    developer_column->addWidget(caption(mDeveloperPanel, "FILE REPLAY"));
    mFileValue = plain_label(mDeveloperPanel, "audioValue");
    developer_column->addWidget(mFileValue);
    mSourceFormatValue = plain_label(mDeveloperPanel, "audioSourceFormat");
    developer_column->addWidget(mSourceFormatValue);
    mFilePositionValue = plain_label(mDeveloperPanel, "audioFilePosition");
    developer_column->addWidget(mFilePositionValue);
    auto* file_row = new QHBoxLayout;
    file_row->setSpacing(6);
    file_row->addWidget(mAudioButtons[index(AudioPanelAction::open_file)]);
    file_row->addWidget(mAudioButtons[index(AudioPanelAction::pause_resume)]);
    // Saved WAV playback is a developer tool: file-mode Start/Stop live here,
    // dispatching the same contract actions; the primary device transport
    // never operates file replay.
    const auto make_file_transport = [this, content](const char* object_name, const char* label, AudioPanelAction action)
    {
        auto* button = new QToolButton(content);
        button->setObjectName(QLatin1String(object_name));
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setText(view_text(label));
        button->setEnabled(false);
        connect(button, &QToolButton::clicked, this, [this, action] { trigger(action); });
        return button;
    };
    mFileStart = make_file_transport("audioFileStart", "Start replay", AudioPanelAction::start);
    file_row->addWidget(mFileStart);
    mFileStop = make_file_transport("audioFileStop", "Stop replay", AudioPanelAction::stop);
    file_row->addWidget(mFileStop);
    file_row->addStretch();
    developer_column->addLayout(file_row);
    column->addWidget(mDeveloperPanel);

    QVBoxLayout* stream_column{};
    auto* stream_panel = panel(content, stream_column);
    stream_column->addWidget(caption(stream_panel, "CAPTURE STREAM"));
    mInputStateValue = plain_label(stream_panel, "audioInputState");
    stream_column->addWidget(mInputStateValue);
    mInputMeterBar = new AudioLevelBar(stream_panel);
    mInputMeterBar->setObjectName(QStringLiteral("audioCaptureMeterBar"));
    stream_column->addWidget(mInputMeterBar);
    mInputMeterValue = plain_label(stream_panel, "audioCaptureMeter");
    stream_column->addWidget(mInputMeterValue);
    mInputCounters = plain_label(stream_panel, "audioCaptureCounters");
    stream_column->addWidget(mInputCounters);
    // Live ALE input level: a fine software attenuator for ALE's private
    // copy alone (0 mutes, 100% leaves it unchanged). Raw capture, the raw
    // meter above and recording are never touched. Applies while streams
    // run; while an adjustment is pending the slider keeps the latest
    // dragged value, and nothing claims success before the host confirms.
    stream_column->addWidget(caption(stream_panel, "ALE INPUT LEVEL (software)"));
    auto* rx_row = new QHBoxLayout;
    rx_row->setSpacing(8);
    mRxLevelSlider = new QSlider(Qt::Horizontal, stream_panel);
    mRxLevelSlider->setObjectName(QStringLiteral("audioRxLevelSlider"));
    mRxLevelSlider->setAccessibleName(view_text("ALE input software level"));
    mRxLevelSlider->setRange(0, 10000);
    mRxLevelSlider->setSingleStep(10);
    mRxLevelSlider->setPageStep(100);
    mRxLevelSlider->setValue(10000);
    mRxLevelSlider->setEnabled(false);
    connect(mRxLevelSlider, &QSlider::valueChanged, this,
            [this](int value)
            {
                // The readout tracks the thumb smoothly, bound or not.
                mRxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(value)));
                send_rx_level();
            });
    // Releasing the thumb: after a REFUSAL the cached applied level is
    // authoritative and restores at once; after an admission nothing moves —
    // the cached snapshot may predate the request, so only the next fresh
    // host snapshot settles the thumb (no brief snapback).
    connect(mRxLevelSlider, &QSlider::sliderReleased, this,
            [this]
            {
                if (mRxLevelRefused && mAudioSnapshot)
                {
                    mRxLevelRefused = false;
                    const QSignalBlocker block{mRxLevelSlider};
                    const auto applied = mAudioSnapshot->rx_software_level.applied_level;
                    mRxLevelSlider->setValue(static_cast<int>(applied > 10000U ? 10000U : applied));
                    mRxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(mRxLevelSlider->value())));
                }
            });
    rx_row->addWidget(mRxLevelSlider, 1);
    mRxLevelValue = plain_label(stream_panel, "audioRxLevelValue");
    // Stable width: the readout never resizes the row mid-drag.
    mRxLevelValue->setMinimumWidth(mRxLevelValue->fontMetrics().horizontalAdvance(QStringLiteral("100.0%")) + 8);
    mRxLevelValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    rx_row->addWidget(mRxLevelValue);
    stream_column->addLayout(rx_row);
    // Clearly labelled adjusted meter: ALE's private copy AFTER the software
    // level; attenuation cannot undo clipping already in the raw samples.
    mAleMeterBar = new AudioLevelBar(stream_panel);
    mAleMeterBar->setObjectName(QStringLiteral("audioAleMeterBar"));
    stream_column->addWidget(mAleMeterBar);
    mAleMeterValue = plain_label(stream_panel, "audioAleMeter");
    stream_column->addWidget(mAleMeterValue);
    stream_column->addWidget(caption(stream_panel, "PLAYBACK STREAM"));
    mPlaybackStateValue = plain_label(stream_panel, "audioPlaybackState");
    stream_column->addWidget(mPlaybackStateValue);
    mPlaybackMeterBar = new AudioLevelBar(stream_panel);
    mPlaybackMeterBar->setObjectName(QStringLiteral("audioPlaybackMeterBar"));
    stream_column->addWidget(mPlaybackMeterBar);
    mPlaybackMeterValue = plain_label(stream_panel, "audioPlaybackMeter");
    stream_column->addWidget(mPlaybackMeterValue);
    mPlaybackCounters = plain_label(stream_panel, "audioPlaybackCounters");
    stream_column->addWidget(mPlaybackCounters);
    // Modem output level: software scaling of subsequent submits on the
    // opened output stream (queued PCM may keep the previous level). The
    // existing playback meter above already measures AFTER this scaling.
    stream_column->addWidget(caption(stream_panel, "MODEM OUTPUT LEVEL (software)"));
    auto* tx_row = new QHBoxLayout;
    tx_row->setSpacing(8);
    mTxLevelSlider = new QSlider(Qt::Horizontal, stream_panel);
    mTxLevelSlider->setObjectName(QStringLiteral("audioTxLevelSlider"));
    mTxLevelSlider->setAccessibleName(view_text("Modem output software level"));
    mTxLevelSlider->setRange(0, 10000);
    mTxLevelSlider->setSingleStep(10);
    mTxLevelSlider->setPageStep(100);
    mTxLevelSlider->setValue(10000);
    mTxLevelSlider->setEnabled(false);
    connect(mTxLevelSlider, &QSlider::valueChanged, this,
            [this](int value)
            {
                mTxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(value)));
                send_tx_level();
            });
    connect(mTxLevelSlider, &QSlider::sliderReleased, this,
            [this]
            {
                if (mTxLevelRefused && mAudioSnapshot)
                {
                    mTxLevelRefused = false;
                    const QSignalBlocker block{mTxLevelSlider};
                    const auto applied = mAudioSnapshot->tx_software_level.applied_level;
                    mTxLevelSlider->setValue(static_cast<int>(applied > 10000U ? 10000U : applied));
                    mTxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(mTxLevelSlider->value())));
                }
            });
    tx_row->addWidget(mTxLevelSlider, 1);
    mTxLevelValue = plain_label(stream_panel, "audioTxLevelValue");
    mTxLevelValue->setMinimumWidth(mTxLevelValue->fontMetrics().horizontalAdvance(QStringLiteral("100.0%")) + 8);
    mTxLevelValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    tx_row->addWidget(mTxLevelValue);
    stream_column->addLayout(tx_row);
    column->addWidget(stream_panel);

    QVBoxLayout* monitor_column{};
    auto* monitor_panel = panel(content, monitor_column);
    monitor_column->addWidget(caption(monitor_panel, "LISTENING MONITOR"));
    mMonitorNote = plain_label(monitor_panel, "audioMonitorNote");
    monitor_column->addWidget(mMonitorNote);
    auto* monitor_row = new QHBoxLayout;
    monitor_row->setSpacing(8);
    monitor_row->addWidget(mAudioButtons[index(AudioPanelAction::monitor)]);
    mMonitorMute = new QCheckBox(view_text("Mute"), monitor_panel);
    mMonitorMute->setObjectName(QStringLiteral("audioMonitorMute"));
    mMonitorMute->setEnabled(false);
    monitor_row->addWidget(mMonitorMute);
    mMonitorVolume = new QSlider(Qt::Horizontal, monitor_panel);
    mMonitorVolume->setObjectName(QStringLiteral("audioMonitorVolume"));
    mMonitorVolume->setRange(0, 100);
    mMonitorVolume->setEnabled(false);
    monitor_row->addWidget(mMonitorVolume, 1);
    monitor_column->addLayout(monitor_row);
    monitor_column->addWidget(caption(monitor_panel,
        "Monitor volume applies only to this station's own listening copy; subscriber input and modem playback amplitude are never changed."));
    connect(mMonitorMute, &QCheckBox::toggled, this, [this](bool) { send_monitor(); });
    connect(mMonitorVolume, &QSlider::valueChanged, this, [this](int) { send_monitor(); });
    column->addWidget(monitor_panel);

    QVBoxLayout* owner_column{};
    auto* owner_panel = panel(content, owner_column);
    owner_column->addWidget(caption(owner_panel, "PLAYBACK OWNER"));
    mOwnerValue = plain_label(owner_panel, "audioPlaybackOwner");
    owner_column->addWidget(mOwnerValue);
    mAudioStatusLine = plain_label(owner_panel, "audioStatusLine");
    owner_column->addWidget(mAudioStatusLine);
    mSupervisionStatus = plain_label(owner_panel, "audioSupervisionStatus");
    mSupervisionStatus->hide();
    owner_column->addWidget(mSupervisionStatus);
    mAudioFaultBanner = plain_label(owner_panel, "audioFault");
    mAudioFaultBanner->setObjectName(QStringLiteral("audioStreamFault"));
    mAudioFaultBanner->setVisible(false);
    owner_column->addWidget(mAudioFaultBanner);
    mRecoveryStatus = plain_label(owner_panel, "audioRecoveryStatus");
    mRecoveryStatus->setWordWrap(true);
    mRecoveryStatus->setVisible(false);
    owner_column->addWidget(mRecoveryStatus);
    mReconnect = new QToolButton(owner_panel);
    mReconnect->setText(view_text("Reconnect"));
    mReconnect->setObjectName(QStringLiteral("audioReconnect"));
    mReconnect->setEnabled(false);
    connect(mReconnect, &QToolButton::clicked, this, [this]
    {
        if (mCommands != nullptr)
        {
            show_command_feedback(mCommands->reconnect());
        }
    });
    owner_column->addWidget(mReconnect);
    column->addWidget(owner_panel);
    column->addStretch();

    // Honest defaults: no snapshot has been copied, so nothing is selected,
    // open or measured, and every audio command stays disabled.
    set_audio_snapshot(AudioPanelSnapshot{});
    if (mCommands == nullptr)
    {
        mAudioActionReason->setText(view_text("Audio commands are not bound; controls are display-only."));
    }
}

void AudioWorkspace::set_snapshot(const OperatorSnapshot&)
{
    // ALE/replay operator state is a framework and module concern and is not
    // rendered on the Audio page. The call remains for the shell's wiring.
}

void AudioWorkspace::set_audio_supervision(const AudioSupervisionSnapshot& snapshot)
{
    QStringList lines;
    for (const auto& health : snapshot.activities)
    {
        if (health.expected == ExpectedActivityState::disabled && health.health != ActivityHealth::needs_attention)
        {
            continue;
        }
        auto status = from_owned(health.name) + QStringLiteral(" · ") + health_text(health);
        if (health.ever_published && health.expected != ExpectedActivityState::idle)
        {
            status += view_text(" · %1 ms since progress").arg(health.age_us / 1000);
        }
        lines.append(status);
    }
    if (!snapshot.journal_fault.empty())
    {
        lines.append(view_text("Supervision journal unavailable · ") + from_utf8(snapshot.journal_fault));
    }
    if (snapshot.journal_dropped != 0U)
    {
        lines.append(view_text("Supervision journal missed %1 transitions").arg(snapshot.journal_dropped));
    }
    mSupervisionStatus->setText(lines.join(QLatin1Char('\n')));
    mSupervisionStatus->setVisible(!lines.isEmpty());
}

void AudioWorkspace::set_audio_snapshot(const AudioPanelSnapshot& snapshot)
{
    mAudioSnapshot = snapshot;
    // The effective input source derives from the applied capture selection:
    // a selected physical device IS the source; only without one is the
    // saved-file developer path in effect. source_kind is readback/legacy
    // persistence, never a separate picker, and a device open failure keeps
    // the device source and its fault; nothing switches to a file by itself.
    const bool file_source = !snapshot.settings.capture.has_value();
    const bool file_loaded = !snapshot.source_name.empty();
    if (file_source && !file_loaded)
    {
        // Nothing is selected at all: this is the idle state, not file replay.
        mSourceKindValue->setText(view_text("No input selected. Choose a sound card in Setup above."));
    }
    else if (file_source)
    {
        mSourceKindValue->setText(view_text("Source: saved-file replay (developer tool; no physical capture device selected)."));
    }
    else
    {
        mSourceKindValue->setText(view_text("Source: live capture device."));
    }

    // Transport availability comes only from the snapshot's action states.
    QString first_reason;
    for (const auto& spec : audio_buttons)
    {
        const auto i = index(spec.action);
        const auto& state = snapshot.actions[i];
        const bool usable = state.available && mCommands != nullptr;
        mAudioButtons[i]->setEnabled(usable);
        const auto reason = from_utf8(state.reason);
        mAudioButtons[i]->setToolTip(reason.isEmpty() ? mAudioButtons[i]->text() : reason);
        if (first_reason.isEmpty() && !state.available && !state.reason.empty())
        {
            first_reason = reason;
        }
    }
    if (mCommands == nullptr)
    {
        first_reason = view_text("Audio commands are not bound; controls are display-only.");
    }
    // Stop output stays on screen while any output is active OR retained (a
    // playback owner is reported), even when the action is momentarily
    // unavailable during cleanup; the disabled tooltip then explains the wait.
    // A needed cleanup control is never hidden mid-output.
    mAudioButtons[index(AudioPanelAction::abort_playback)]->setVisible(!snapshot.playback_owner.empty());
    mAudioActionReason->setText(first_reason);
    mAudioActionReason->setVisible(!first_reason.isEmpty());

    // File replay is reachable only without a selected capture device; with
    // one selected the developer Open stays off regardless of action state.
    if (!file_source)
    {
        auto* open_file = mAudioButtons[index(AudioPanelAction::open_file)];
        open_file->setEnabled(false);
        open_file->setToolTip(view_text("A capture device is selected; remove the capture selection in Setup above to replay a file."));
    }

    // The sound card streams continuously, so the page has no native
    // Start/Stop; saved WAV playback is a developer tool whose transport
    // below dispatches the contract's start/stop in file mode only.
    const auto& start_state = snapshot.actions[index(AudioPanelAction::start)];
    const auto& stop_state = snapshot.actions[index(AudioPanelAction::stop)];
    const bool bound = mCommands != nullptr;
    mFileStart->setEnabled(file_source && bound && start_state.available);
    mFileStop->setEnabled(file_source && bound && stop_state.available);
    const auto device_selected_reason = view_text("A capture device is selected; the file transport is for saved-file replay.");
    mFileStart->setToolTip(!file_source ? device_selected_reason : (start_state.reason.empty() ? mFileStart->text() : from_utf8(start_state.reason)));
    mFileStop->setToolTip(!file_source ? device_selected_reason : (stop_state.reason.empty() ? mFileStop->text() : from_utf8(stop_state.reason)));

    // Requested endpoints are the draft; actual endpoints are what the native
    // module reports opened. A missing actual value is unreported, not equal.
    const std::array<const std::optional<AudioEndpointSelection>*, 2U> requested{&snapshot.settings.capture, &snapshot.settings.playback};
    const std::array<const std::optional<AudioEndpointSelection>*, 2U> actual{&snapshot.native.actual_capture, &snapshot.native.actual_playback};
    const std::array<const std::optional<AudioHardwareLevel>*, 2U> levels{&snapshot.capture_level, &snapshot.playback_level};
    const std::array<const char*, 2U> level_captions{"Capture", "Playback"};
    const std::array<const std::vector<AudioDeviceDescriptor>*, 2U> device_lists{&snapshot.capture_devices, &snapshot.playback_devices};
    for (std::size_t i = 0U; i < 2U; ++i)
    {
        if (!requested[i]->has_value() && !actual[i]->has_value())
        {
            mDeviceValue[i]->setText(view_text("No device selected."));
            mDeviceFormat[i]->setVisible(false);
        }
        else
        {
            QString name_line;
            if (requested[i]->has_value())
            {
                name_line = view_text("Selected ") + device_name_html((*requested[i])->device, *device_lists[i]);
            }
            if (actual[i]->has_value())
            {
                if (!name_line.isEmpty())
                {
                    name_line += QStringLiteral(" · ");
                }
                name_line += view_text("Open ") + device_name_html((*actual[i])->device, *device_lists[i]);
            }
            else
            {
                name_line += QStringLiteral(" · ") + view_text("not open");
            }
            mDeviceValue[i]->setText(name_line);

            QString format_line;
            if (requested[i]->has_value())
            {
                format_line = view_text("Requested ") + format_text((*requested[i])->format);
            }
            if (actual[i]->has_value())
            {
                if (!format_line.isEmpty())
                {
                    format_line += QStringLiteral(" · ");
                }
                format_line += view_text("Actual ") + format_text((*actual[i])->format);
                if (requested[i]->has_value() && !((*actual[i])->format == (*requested[i])->format))
                {
                    format_line += QStringLiteral(" · ") + view_text("differs from requested");
                }
            }
            mDeviceFormat[i]->setText(format_line);
            mDeviceFormat[i]->setVisible(!format_line.isEmpty());
        }
        // An unselected endpoint has no known capability yet: "not supported
        // by this device" would claim knowledge of a device nobody chose.
        const bool endpoint_selected = requested[i]->has_value() || actual[i]->has_value();
        mLevelValue[i]->setText(endpoint_selected ? level_text(level_captions[i], *levels[i])
                                                  : view_text("%1 hardware level: no device selected.").arg(view_text(level_captions[i])));
    }

    // The developer area's file-replay truth is always kept current; whether
    // the panel is shown is the user's expander choice. The file transport
    // buttons are gated by the snapshot's action states, which the host only
    // makes available for the explicitly selected file source.
    mFileValue->setText(snapshot.source_name.empty() ? view_text("No recording open") : from_utf8(snapshot.source_name));
    if (snapshot.original_file_format)
    {
        mSourceFormatValue->setText(view_text("Original file format: ") + format_text(*snapshot.original_file_format));
        mSourceFormatValue->setVisible(true);
    }
    else
    {
        mSourceFormatValue->setVisible(!snapshot.source_name.empty());
        mSourceFormatValue->setText(view_text("Original file format not reported."));
    }
    if (file_source)
    {
        auto position = view_text("Position: %1").arg(snapshot.input.delivered_frames);
        if (snapshot.total_file_frames)
        {
            position += view_text(" of %1 frames").arg(*snapshot.total_file_frames);
        }
        else
        {
            position += view_text(" frames");
        }
        position += QStringLiteral(" · ") + stream_phase_text(snapshot.input.phase);
        mFilePositionValue->setText(position);
    }
    else
    {
        mFilePositionValue->setText(view_text("The applied source is the live device; file replay is idle."));
    }

    // Capture stream state, meter and loss counters.
    mInputStateValue->setText(view_text("State: ") + stream_phase_text(snapshot.input.phase) + QStringLiteral(" · ") + view_text("%1 frames delivered").arg(snapshot.input.delivered_frames)
        + (snapshot.input.actual_format ? QStringLiteral(" · ") + format_text(*snapshot.input.actual_format) : QStringLiteral(" · ") + view_text("format not reported")));
    mInputMeterBar->set_meter(snapshot.input.meter);
    mInputMeterValue->setText(meter_text(snapshot.input.meter));
    const bool input_losses = snapshot.input.overrun_events != 0U || snapshot.input.discarded_frames != 0U;
    mInputCounters->setText(view_text("%1 overruns · %2 frames discarded").arg(snapshot.input.overrun_events).arg(snapshot.input.discarded_frames));
    mInputCounters->setVisible(input_losses);

    if (snapshot.playback)
    {
        mPlaybackStateValue->setText(view_text("State: ") + playback_phase_text(snapshot.playback->phase) + QStringLiteral(" · ")
            + view_text("%1 of %2 frames played").arg(snapshot.playback->played_frames).arg(snapshot.playback->submitted_frames));
        mPlaybackMeterBar->set_meter(snapshot.playback->meter);
        mPlaybackMeterValue->setText(meter_text(snapshot.playback->meter));
        mPlaybackCounters->setText(view_text("%1 underruns").arg(snapshot.playback->underrun_events));
        mPlaybackCounters->setVisible(snapshot.playback->underrun_events != 0U);
    }
    else
    {
        mPlaybackStateValue->setText(view_text("No playback in progress."));
        mPlaybackMeterBar->set_meter(std::nullopt);
        mPlaybackMeterValue->setText(view_text("Level not measured."));
        mPlaybackCounters->setVisible(false);
    }

    // The listening monitor: the Enable toggle is transport and follows the
    // monitor ACTION; volume and mute are an independent session preference
    // gated by the frozen level_adjustment — changing them never starts or
    // stops listening.
    mMonitorNote->setText(monitor_state_text(snapshot.monitor.state) + (snapshot.monitor.reason.empty() ? QString{} : QStringLiteral(" · ") + from_utf8(snapshot.monitor.reason)));
    const bool level_usable = snapshot.monitor.level_adjustment.available && mCommands != nullptr;
    const auto level_reason = from_utf8(snapshot.monitor.level_adjustment.reason);
    mUpdatingControls = true;
    mMonitorMute->setEnabled(level_usable);
    mMonitorVolume->setEnabled(level_usable);
    mMonitorMute->setToolTip(level_usable || level_reason.isEmpty() ? mMonitorMute->text() : level_reason);
    mMonitorVolume->setToolTip(level_usable || level_reason.isEmpty() ? view_text("Monitor volume") : level_reason);
    // A refresh never snaps the preference back mid-drag or while the host
    // still has a level change pending: the latest draft wins, and the
    // copied read-back settles in smoothly once nothing is held or pending.
    if (!snapshot.monitor.level_pending)
    {
        mMonitorMute->setChecked(snapshot.monitor.muted);
        if (!mMonitorVolume->isSliderDown())
        {
            mMonitorVolume->setValue(snapshot.monitor.volume_percent > 100U ? 100 : static_cast<int>(snapshot.monitor.volume_percent));
        }
    }
    mUpdatingControls = false;

    refresh_level_controls(snapshot);

    // Playback ownership, status and fault.
    mOwnerValue->setText(snapshot.playback_owner.empty() ? view_text("No playback owner.") : view_text("Owner: ") + from_utf8(snapshot.playback_owner));
    mAudioStatusLine->setText(from_utf8(snapshot.status));
    mAudioStatusLine->setVisible(!snapshot.status.empty());
    mAudioFaultBanner->setText(from_utf8(snapshot.fault));
    mAudioFaultBanner->setVisible(!snapshot.fault.empty());
    // The host's own words; the selection above is never cleared by a loss.
    std::string recovery = snapshot.recovery;
    if (snapshot.recoveries != 0U || !snapshot.last_recovery_failure.empty())
    {
        if (!recovery.empty())
        {
            recovery += '\n';
        }
        recovery += "Recoveries: " + std::to_string(snapshot.recoveries);
        if (!snapshot.last_recovery_failure.empty())
        {
            recovery += ". Last failure: " + snapshot.last_recovery_failure;
        }
    }
    mRecoveryStatus->setText(from_utf8(recovery));
    mRecoveryStatus->setVisible(!recovery.empty());
    mReconnect->setEnabled(mCommands != nullptr && snapshot.reconnect.available);
    mReconnect->setToolTip(from_utf8(snapshot.reconnect.available ? std::string{"Reopen the selected Audio devices now."} : snapshot.reconnect.reason));
}

void AudioWorkspace::trigger(AudioPanelAction action)
{
    if (mCommands == nullptr || !mAudioSnapshot)
    {
        return;
    }

    switch (action)
    {
    case AudioPanelAction::refresh_devices:
        show_command_feedback(mCommands->refresh_devices());
        return;
    case AudioPanelAction::open_file:
    {
        const auto path = QFileDialog::getOpenFileName(this, view_text("Open recording"), {}, view_text("PCM recordings (*.wav);;All files (*)"));
        if (path.isEmpty())
        {
            return;
        }
#if defined(_WIN32)
        show_command_feedback(mCommands->open_file(std::filesystem::path{path.toStdWString()}));
#else
        show_command_feedback(mCommands->open_file(std::filesystem::path{path.toStdString()}));
#endif
        return;
    }
    case AudioPanelAction::start:
        show_command_feedback(mCommands->start());
        return;
    case AudioPanelAction::pause_resume:
        show_command_feedback(mCommands->pause_resume(mAudioSnapshot->input.source));
        return;
    case AudioPanelAction::stop:
        show_command_feedback(mCommands->stop());
        return;
    case AudioPanelAction::abort_playback:
        if (mAudioSnapshot->playback)
        {
            show_command_feedback(mCommands->abort_playback(mAudioSnapshot->playback->token));
        }
        return;
    case AudioPanelAction::monitor:
    {
        // Toggle: transport only — the level preference travels separately.
        const bool enable = mAudioSnapshot->monitor.state != AudioMonitorState::running;
        show_command_feedback(mCommands->set_monitor(mAudioSnapshot->input.source, enable));
        return;
    }
    case AudioPanelAction::start_recording:
    case AudioPanelAction::stop_recording:
    case AudioPanelAction::count:
        return;
    }
}

void AudioWorkspace::refresh_level_controls(const AudioPanelSnapshot& snapshot)
{
    const bool bound = mCommands != nullptr;

    // RX targets ALE's private input: with exactly one attached subscriber
    // that IS the ALE input in this standalone app; none or several means
    // the control says so instead of guessing a target. Raw capture and
    // recording are never touched by this level.
    mAleSubscriber.reset();
    if (snapshot.subscribers.size() == 1U)
    {
        mAleSubscriber = snapshot.subscribers.front().id;
    }
    const auto& rx = snapshot.rx_software_level;
    QString rx_reason;
    if (!bound)
    {
        rx_reason = view_text("Audio commands are not bound; controls are display-only.");
    }
    else if (!rx.adjustment.available)
    {
        rx_reason = rx.adjustment.reason.empty() ? view_text("The live ALE input level is not adjustable now.") : from_utf8(rx.adjustment.reason);
    }
    else if (!mAleSubscriber)
    {
        rx_reason = view_text("No single ALE input subscriber is attached to adjust.");
    }
    {
        const QSignalBlocker block{mRxLevelSlider};
        mRxLevelSlider->setEnabled(rx_reason.isEmpty());
        // The latest dragged or admitted draft survives: only a snapshot
        // NEWER than the admission (and not pending, and not mid-drag)
        // repositions the slider — a cached or same-aged snapshot can
        // predate the just-admitted request and must never snap it back.
        if (mRxLevelAdmittedRevision && snapshot.revision > *mRxLevelAdmittedRevision)
        {
            mRxLevelAdmittedRevision.reset();
        }
        if (!mRxLevelSlider->isSliderDown() && !rx.pending && !mRxLevelAdmittedRevision)
        {
            mRxLevelSlider->setValue(static_cast<int>(rx.applied_level > 10000U ? 10000U : rx.applied_level));
        }
    }
    mRxLevelSlider->setToolTip(rx_reason.isEmpty() ? mRxLevelSlider->accessibleName() : rx_reason);
    mRxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(mRxLevelSlider->value())));

    // The adjusted meter is ALE's private copy AFTER this level, clearly
    // apart from the raw capture meter above it.
    mAleMeterBar->set_meter(snapshot.adjusted_rx_meter);
    mAleMeterValue->setText(view_text("ALE input (adjusted) · ") + meter_text(snapshot.adjusted_rx_meter));

    const auto& tx = snapshot.tx_software_level;
    QString tx_reason;
    if (!bound)
    {
        tx_reason = view_text("Audio commands are not bound; controls are display-only.");
    }
    else if (!tx.adjustment.available)
    {
        tx_reason = tx.adjustment.reason.empty() ? view_text("The modem output level is not adjustable now.") : from_utf8(tx.adjustment.reason);
    }
    else if (snapshot.native.playback_stream == 0U)
    {
        tx_reason = view_text("No opened modem output stream to scale.");
    }
    {
        const QSignalBlocker block{mTxLevelSlider};
        mTxLevelSlider->setEnabled(tx_reason.isEmpty());
        if (mTxLevelAdmittedRevision && snapshot.revision > *mTxLevelAdmittedRevision)
        {
            mTxLevelAdmittedRevision.reset();
        }
        if (!mTxLevelSlider->isSliderDown() && !tx.pending && !mTxLevelAdmittedRevision)
        {
            mTxLevelSlider->setValue(static_cast<int>(tx.applied_level > 10000U ? 10000U : tx.applied_level));
        }
    }
    mTxLevelSlider->setToolTip(tx_reason.isEmpty() ? mTxLevelSlider->accessibleName() : tx_reason);
    mTxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(mTxLevelSlider->value())));
}

void AudioWorkspace::send_rx_level()
{
    if (mUpdatingControls || mCommands == nullptr || !mAudioSnapshot || !mAleSubscriber)
    {
        return;
    }
    // Fresh copied scopes at dispatch time; the host revalidates both.
    const auto result = mCommands->set_rx_software_level(mAudioSnapshot->input.source, *mAleSubscriber,
                                                         static_cast<std::uint32_t>(mRxLevelSlider->value()));
    // Refusals surface through this separate feedback line; the readout
    // itself never carries pending/suffix state.
    show_command_feedback(result);
    if (result.status == ModuleStatus::ok)
    {
        // Admitted: hold the draft until a snapshot NEWER than this one.
        mRxLevelAdmittedRevision = mAudioSnapshot->revision;
        mRxLevelRefused = false;
    }
    else
    {
        // Refused: the cached applied level IS authoritative for this
        // request; restore at once unless the thumb is still held.
        mRxLevelRefused = true;
        if (!mRxLevelSlider->isSliderDown())
        {
            const QSignalBlocker block{mRxLevelSlider};
            const auto applied = mAudioSnapshot->rx_software_level.applied_level;
            mRxLevelSlider->setValue(static_cast<int>(applied > 10000U ? 10000U : applied));
            mRxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(mRxLevelSlider->value())));
        }
    }
}

void AudioWorkspace::send_tx_level()
{
    if (mUpdatingControls || mCommands == nullptr || !mAudioSnapshot || mAudioSnapshot->native.playback_stream == 0U)
    {
        return;
    }
    const auto result = mCommands->set_tx_software_level(mAudioSnapshot->native.playback_stream,
                                                         static_cast<std::uint32_t>(mTxLevelSlider->value()));
    show_command_feedback(result);
    if (result.status == ModuleStatus::ok)
    {
        mTxLevelAdmittedRevision = mAudioSnapshot->revision;
        mTxLevelRefused = false;
    }
    else
    {
        mTxLevelRefused = true;
        if (!mTxLevelSlider->isSliderDown())
        {
            const QSignalBlocker block{mTxLevelSlider};
            const auto applied = mAudioSnapshot->tx_software_level.applied_level;
            mTxLevelSlider->setValue(static_cast<int>(applied > 10000U ? 10000U : applied));
            mTxLevelValue->setText(level_percent_text(static_cast<std::uint32_t>(mTxLevelSlider->value())));
        }
    }
}

void AudioWorkspace::send_monitor()
{
    if (mUpdatingControls || mCommands == nullptr || !mAudioSnapshot)
    {
        return;
    }
    // Parameter-only session preference, latest wins; no source or endpoint
    // and never a start or stop of listening.
    show_command_feedback(mCommands->set_monitor_level(static_cast<std::uint8_t>(mMonitorVolume->value()), mMonitorMute->isChecked()));
}

void AudioWorkspace::show_command_feedback(const AudioActionResult& result)
{
    if (result.status == ModuleStatus::ok && result.detail.empty())
    {
        mCommandFeedback->setVisible(false);
        return;
    }
    const auto prefix = result.status == ModuleStatus::ok ? QString{} : view_text("Command rejected: ");
    mCommandFeedback->setText(prefix + from_utf8(result.detail));
    mCommandFeedback->setVisible(true);
}

} // namespace modem_app::terminal
