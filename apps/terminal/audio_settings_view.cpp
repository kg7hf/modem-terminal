/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_settings_view.hpp"
#include "settings_page_layout.hpp"

#include "audio_level_bar.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include <cstring>

namespace modem_app::terminal
{
namespace
{

QString view_text(const char* text)
{
    return QCoreApplication::translate("AudioSettingsView", text);
}

QString from_utf8(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

template <std::size_t N> QString from_owned(const std::array<char, N>& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(::strnlen(text.data(), text.size())));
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

// The exact selectable format, including valid-vs-container width.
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

QString unit_suffix(AudioLevelUnit unit)
{
    return unit == AudioLevelUnit::decibels ? view_text(" dB") : view_text(" %");
}

// The Settings page paints the same self-consistent light panel as the Audio
// and Operator pages: those pages hard-set the ink color, so the background
// must be hard-set too, or a dark native palette renders dark-ink-on-dark
// unreadable. Scoped to this page only; the hosting dialog stays untouched.
constexpr auto kSettingsStyle = R"(
    #audioSettingsPage {
        background-color: #f3f6f8;
        color: #142b40;
    }
    #audioSettingsPage QLabel, #audioSettingsPage QCheckBox { color: #142b40; }
    #audioSettingsPage QComboBox, #audioSettingsPage QDoubleSpinBox {
        background-color: #ffffff;
        color: #142b40;
        border: 1px solid #d4dee7;
        padding: 2px 6px;
    }
    #audioSettingsPage QComboBox QAbstractItemView {
        background-color: #ffffff;
        color: #142b40;
        selection-background-color: #cfe9e4;
        selection-color: #142b40;
    }
    #audioSettingsPage QComboBox:disabled, #audioSettingsPage QDoubleSpinBox:disabled {
        background-color: #eef2f5;
        color: #8ba0b2;
        border-color: #d4dee7;
    }
    #audioSettingsPage QLabel:disabled, #audioSettingsPage QCheckBox:disabled { color: #8ba0b2; }
    #audioSettingsPage QPushButton {
        background-color: #ffffff;
        color: #142b40;
        border: 1px solid #d4dee7;
        padding: 4px 10px;
    }
    #audioSettingsPage QPushButton:disabled {
        background-color: #eef2f5;
        color: #8ba0b2;
    }
)";

constexpr std::size_t capture_row = 0U;
constexpr std::size_t playback_row = 1U;
constexpr std::size_t monitor_row = 2U;

constexpr std::array<AudioFormatTarget, 3U> row_targets{AudioFormatTarget::capture, AudioFormatTarget::playback, AudioFormatTarget::monitor};
constexpr std::array<const char*, 3U> endpoint_names{"capture", "playback", "monitor"};

constexpr std::size_t target_row(AudioFormatTarget target)
{
    return static_cast<std::size_t>(target);
}

} // namespace

AudioSettingsView::AudioSettingsView(QWidget* parent) : AudioSettingsView(nullptr, parent) {}

AudioSettingsView::AudioSettingsView(AudioPanelCommands& commands, QWidget* parent) : AudioSettingsView(&commands, parent) {}

AudioSettingsView::AudioSettingsView(AudioPanelCommands* commands, QWidget* parent) : QWidget(parent), mCommands(commands)
{
    setObjectName(QStringLiteral("audioSettingsPage"));
    setAttribute(Qt::WA_StyledBackground, true);
    setStyleSheet(QString::fromLatin1(kSettingsStyle));

    SettingsPageLayout page_layout{this};
    auto* column = page_layout.content;
    column->setContentsMargins(16, 16, 16, 12);
    column->setSpacing(10);

    auto* note = new QLabel(view_text("Choose your devices and formats. Applying a capture selection starts continuous audio input."), this);
    note->setObjectName(QStringLiteral("audioSettingsNote"));
    note->setTextFormat(Qt::PlainText);
    note->setWordWrap(true);
    column->addWidget(note);

    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft);
    form->setSpacing(8);

    // The effective source derives from the capture selection: a selected
    // physical device is the source, and only without one does saved-file
    // replay apply. There is no separate source picker; this line is readback.
    mSourceKind = new QLabel(this);
    mSourceKind->setObjectName(QStringLiteral("audioSettingsSourceKind"));
    mSourceKind->setTextFormat(Qt::PlainText);
    mSourceKind->setWordWrap(true);
    form->addRow(view_text("Source"), mSourceKind);

    const std::array<const char*, 3U> row_labels{"Capture device", "Playback device", "Monitor device"};
    const std::array<const char*, 3U> device_names{"audioSettingsCaptureDevice", "audioSettingsPlaybackDevice", "audioSettingsMonitorDevice"};
    const std::array<const char*, 3U> format_labels{"Capture format", "Playback format", "Monitor format"};
    const std::array<const char*, 3U> format_names{"audioSettingsCaptureFormat", "audioSettingsPlaybackFormat", "audioSettingsMonitorFormat"};
    for (std::size_t i = 0U; i < mEndpoints.size(); ++i)
    {
        mEndpoints[i].device = new QComboBox(this);
        mEndpoints[i].device->setObjectName(QLatin1String(device_names[i]));
        form->addRow(view_text(row_labels[i]), mEndpoints[i].device);
        mEndpoints[i].format = new QComboBox(this);
        mEndpoints[i].format->setObjectName(QLatin1String(format_names[i]));
        form->addRow(view_text(format_labels[i]), mEndpoints[i].format);
        connect(mEndpoints[i].device, &QComboBox::currentIndexChanged, this, [this, i](int) { device_changed(i); });
    }

    mCaptureLevelEnabled = new QCheckBox(view_text("Set capture hardware level"), this);
    mCaptureLevelEnabled->setObjectName(QStringLiteral("audioSettingsCaptureLevelEnabled"));
    mCaptureLevel = new QDoubleSpinBox(this);
    mCaptureLevel->setObjectName(QStringLiteral("audioSettingsCaptureLevel"));
    form->addRow(mCaptureLevelEnabled, mCaptureLevel);
    mPlaybackLevelEnabled = new QCheckBox(view_text("Set playback hardware level"), this);
    mPlaybackLevelEnabled->setObjectName(QStringLiteral("audioSettingsPlaybackLevelEnabled"));
    mPlaybackLevel = new QDoubleSpinBox(this);
    mPlaybackLevel->setObjectName(QStringLiteral("audioSettingsPlaybackLevel"));
    form->addRow(mPlaybackLevelEnabled, mPlaybackLevel);
    connect(mCaptureLevelEnabled, &QCheckBox::toggled, mCaptureLevel, &QDoubleSpinBox::setEnabled);
    connect(mPlaybackLevelEnabled, &QCheckBox::toggled, mPlaybackLevel, &QDoubleSpinBox::setEnabled);
    mForm = form;
    mSoftwareLevelNote = new QLabel(view_text("This device reports no hardware level control. Routine RX and TX level adjustment is software, on the Audio page."), this);
    mSoftwareLevelNote->setObjectName(QStringLiteral("audioSettingsSoftwareLevelNote"));
    mSoftwareLevelNote->setTextFormat(Qt::PlainText);
    mSoftwareLevelNote->setWordWrap(true);
    form->addRow(mSoftwareLevelNote);
    mSoftwareLevelNote->setVisible(false);

    // Live capture level while adjusting, rendered purely from the copied
    // snapshot meter the host forwards through set_capture_meter: absent
    // means unmeasured and stays empty, never simulated or decayed.
    auto* live_row = new QWidget(this);
    auto* live_layout = new QVBoxLayout(live_row);
    live_layout->setContentsMargins(0, 0, 0, 0);
    live_layout->setSpacing(2);
    mCaptureMeterBar = new AudioLevelBar(live_row);
    mCaptureMeterBar->setObjectName(QStringLiteral("audioSettingsCaptureMeterBar"));
    live_layout->addWidget(mCaptureMeterBar);
    mCaptureMeterText = new QLabel(view_text("Level not measured."), live_row);
    mCaptureMeterText->setObjectName(QStringLiteral("audioSettingsCaptureMeterText"));
    mCaptureMeterText->setTextFormat(Qt::PlainText);
    live_layout->addWidget(mCaptureMeterText);
    form->addRow(view_text("Live capture level"), live_row);

    column->addLayout(form);

    mTruncationNote = new QLabel(this);
    mTruncationNote->setObjectName(QStringLiteral("audioSettingsTruncation"));
    mTruncationNote->setTextFormat(Qt::PlainText);
    mTruncationNote->setWordWrap(true);
    mTruncationNote->setVisible(false);
    column->addWidget(mTruncationNote);

    mApplyReason = new QLabel(this);
    mApplyReason->setObjectName(QStringLiteral("audioSettingsApplyReason"));
    mApplyReason->setTextFormat(Qt::PlainText);
    mApplyReason->setWordWrap(true);
    mApplyReason->setVisible(false);
    page_layout.footer->addWidget(mApplyReason);

    mFeedback = new QLabel(this);
    mFeedback->setObjectName(QStringLiteral("audioSettingsFeedback"));
    mFeedback->setTextFormat(Qt::PlainText);
    mFeedback->setWordWrap(true);
    mFeedback->setVisible(false);
    page_layout.footer->addWidget(mFeedback);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    mCancelButton = new QPushButton(view_text("Cancel"), this);
    mCancelButton->setObjectName(QStringLiteral("audioSettingsCancel"));
    mCancelButton->setAutoDefault(false);
    buttons->addWidget(mCancelButton);
    mApplyButton = new QPushButton(view_text("Apply"), this);
    mApplyButton->setObjectName(QStringLiteral("audioSettingsApply"));
    mApplyButton->setAutoDefault(false);
    buttons->addWidget(mApplyButton);
    page_layout.footer->addLayout(buttons);
    column->addStretch();

    // Cancel drops the edited draft back to the opened settings; nothing is
    // sent and nothing starts or stops.
    connect(mCancelButton, &QPushButton::clicked, this, [this] { reset_fields(); });
    connect(mApplyButton, &QPushButton::clicked, this, [this] { apply_draft(); });

    open_draft(AudioPanelSnapshot{});
}

void AudioSettingsView::open_draft(const AudioPanelSnapshot& snapshot)
{
    // A submit is confirmed applied only by a later snapshot whose settings
    // revision advanced; admission to the host queue is never shown as saved.
    const bool confirmed = mSubmittedRevision.has_value() && snapshot.settings_revision > *mSubmittedRevision;
    mOpened = snapshot;
    mApplyState = snapshot.apply_settings;
    mFeedback->setVisible(false);
    reset_fields();
    if (confirmed)
    {
        mSubmittedRevision.reset();
        // Saved is all this page may claim: the source streams continuously
        // under the host's lifecycle, and what is actually streaming shows
        // separately from the snapshot's actual endpoint/format.
        mFeedback->setText(view_text("Selection saved. The actually streaming device and format are shown on the Audio page."));
        mFeedback->setVisible(true);
    }
}

void AudioSettingsView::refresh_catalog(const AudioPanelSnapshot& snapshot)
{
    mOpened.capture_devices = snapshot.capture_devices;
    mOpened.playback_devices = snapshot.playback_devices;
    mOpened.capture_formats = snapshot.capture_formats;
    mOpened.playback_formats = snapshot.playback_formats;
    mOpened.monitor_formats = snapshot.monitor_formats;
    mOpened.devices_truncated = snapshot.devices_truncated;
    reset_fields(true);
}

void AudioSettingsView::set_apply_state(const AudioActionState& apply_state)
{
    mApplyState = apply_state;
    refresh_apply();
}

void AudioSettingsView::set_capture_meter(const std::optional<AudioMeter>& meter)
{
    mCaptureMeterBar->set_meter(meter);
    if (!meter)
    {
        mCaptureMeterText->setText(view_text("Level not measured."));
        return;
    }
    auto text = view_text("Peak %1 dBFS · RMS %2 dBFS").arg(meter->peak_dbfs, 0, 'f', 1).arg(meter->rms_dbfs, 0, 'f', 1);
    if (meter->clipped_samples != 0U)
    {
        text += QStringLiteral(" · ") + view_text("CLIPPING (%1 samples)").arg(meter->clipped_samples);
    }
    mCaptureMeterText->setText(text);
}

void AudioSettingsView::reset_fields(bool keep_draft)
{
    mUpdating = true;
    const auto& snapshot = mOpened;

    const std::array<const std::vector<AudioDeviceDescriptor>*, 3U> device_lists{&snapshot.capture_devices, &snapshot.playback_devices, &snapshot.playback_devices};
    const std::array<const AudioFormatChoices*, 3U> choice_lists{&snapshot.capture_formats, &snapshot.playback_formats, &snapshot.monitor_formats};
    const std::array<const std::optional<AudioEndpointSelection>*, 3U> selected{&snapshot.settings.capture, &snapshot.settings.playback, &snapshot.settings.monitor};

    for (std::size_t i = 0U; i < mEndpoints.size(); ++i)
    {
        auto& row = mEndpoints[i];
        const auto& configured = *selected[i];
        const auto keep_device = keep_draft ? selected_device(row) : configured ? std::optional{configured->device} : std::nullopt;
        const auto keep_format = keep_draft ? selected_format(row) : configured ? std::optional{configured->format} : std::nullopt;
        row.devices = *device_lists[i];

        row.device->clear();
        row.device->addItem(view_text("(no device selected)"));
        int device_index = 0;
        for (const auto& descriptor : row.devices)
        {
            auto name = from_owned(descriptor.name);
            if (name.isEmpty())
            {
                name = from_owned(descriptor.id.value);
            }
            if (descriptor.is_default)
            {
                name += QStringLiteral(" ") + view_text("(system default)");
            }
            row.device->addItem(name);
            if (keep_device && descriptor.id == *keep_device)
            {
                device_index = row.device->count() - 1;
            }
        }
        if (keep_device && device_index == 0)
        {
            const auto direction = i == capture_row ? AudioDirection::capture : AudioDirection::playback;
            row.devices.push_back(AudioDeviceDescriptor{*keep_device, {}, direction, false});
            const auto label = keep_draft ? view_text("Selected device (not in the current list): ") :
                                          view_text("Configured device (not in the current list): ");
            row.device->addItem(label + from_owned(keep_device->value));
            device_index = row.device->count() - 1;
        }
        row.device->setCurrentIndex(device_index);
        const bool has_choices = !row.devices.empty();
        row.device->setEnabled(has_choices);
        if (!has_choices)
        {
            row.device->setItemText(0, view_text("(no devices reported)"));
        }

        // Discovery queries the applied endpoints. Keep the last keyed
        // choices for an unsaved selection unless this refresh queried it.
        const auto& refreshed = *choice_lists[i];
        const auto& choices = keep_draft && keep_device && refreshed.device != *keep_device ? row.choices : refreshed;
        render_choices(i, choices, keep_format);
    }

    if (!keep_draft)
    {
        update_level_row(capture_row);
        update_level_row(playback_row);
    }

    if (snapshot.devices_truncated || snapshot.capture_formats.truncated || snapshot.playback_formats.truncated || snapshot.monitor_formats.truncated)
    {
        mTruncationNote->setText(view_text("The device or format list was truncated at the enumeration limit; further entries exist but are not shown."));
        mTruncationNote->setVisible(true);
    }
    else
    {
        mTruncationNote->setVisible(false);
    }

    mUpdating = false;
    refresh_source_label();
    refresh_apply();
}

void AudioSettingsView::refresh_source_label()
{
    if (selected_device(mEndpoints[capture_row]).has_value())
    {
        mSourceKind->setText(view_text("Live capture device (derived from the capture selection)."));
    }
    else
    {
        mSourceKind->setText(view_text("Saved-file replay: no capture device selected."));
    }
}

void AudioSettingsView::render_choices(std::size_t row_index, const AudioFormatChoices& choices, const std::optional<AudioFormat>& keep)
{
    auto& row = mEndpoints[row_index];
    const auto device = selected_device(row);
    row.choices = choices;

    row.formats.clear();
    row.format->clear();
    row.format->addItem(view_text("(no format selected)"));
    int format_index = 0;

    // Choices are keyed by the queried device; a result for another device is
    // never shown as this one's capabilities.
    const bool matches = device.has_value() && choices.device == *device;
    if (!device)
    {
        row.format->setItemText(0, view_text("(select a device first)"));
    }
    else if (!matches || choices.phase == AudioFormatQueryPhase::idle)
    {
        row.format->setItemText(0, view_text("(formats not yet queried for this device)"));
    }
    else if (choices.phase == AudioFormatQueryPhase::pending)
    {
        row.format->setItemText(0, view_text("(querying supported formats...)"));
    }
    else if (choices.phase == AudioFormatQueryPhase::failed)
    {
        row.format->setItemText(0, view_text("(format query failed: %1)").arg(choices.reason.empty() ? view_text("no reason reported") : from_utf8(choices.reason)));
    }
    else
    {
        row.formats = choices.formats;
        for (const auto& format : row.formats)
        {
            row.format->addItem(format_text(format));
            if (keep.has_value() && format == *keep)
            {
                format_index = row.format->count() - 1;
            }
        }
    }

    // The draft's chosen format for this device survives idle, pending and
    // failed query states as itself; it is never silently dropped. A
    // SUCCESSFUL authoritative list it is missing from is different: the
    // saved format then shows only as clearly unavailable context (disabled,
    // never submittable), the selection falls back to "(no format selected)"
    // so an explicit valid choice is required, and no other rate is ever
    // chosen silently in its place.
    if (keep.has_value() && format_index == 0 && device.has_value())
    {
        if (matches && choices.phase == AudioFormatQueryPhase::ready)
        {
            row.format->addItem(view_text("(saved format not supported by this device: %1)").arg(format_text(*keep)));
            if (auto* model = qobject_cast<QStandardItemModel*>(row.format->model()))
            {
                model->item(row.format->count() - 1)->setEnabled(false);
            }
        }
        else
        {
            row.formats.push_back(*keep);
            row.format->addItem(view_text("Selected format: ") + format_text(*keep));
            format_index = row.format->count() - 1;
        }
    }
    row.format->setCurrentIndex(format_index);
    row.format->setEnabled(row.format->count() > 1);
}

void AudioSettingsView::set_format_choices(AudioFormatTarget target, const AudioFormatChoices& choices)
{
    const auto i = target_row(target);
    auto& row = mEndpoints[i];
    // A result keyed to a different device than the one currently selected is
    // ignored rather than clearing the active list.
    const auto device = selected_device(row);
    if (!device || !(choices.device == *device))
    {
        return;
    }
    // The user's current draft format survives the refresh.
    const auto keep = selected_format(row);
    mUpdating = true;
    render_choices(i, choices, keep);
    mUpdating = false;
}

void AudioSettingsView::device_changed(std::size_t row_index)
{
    if (mUpdating)
    {
        return;
    }
    // Selecting a device only queries its formats; nothing opens or applies.
    // The previous device's formats and level capabilities are invalidated,
    // never reused as the new device's.
    const AudioFormatChoices unqueried{};
    mUpdating = true;
    render_choices(row_index, unqueried, std::nullopt);
    if (row_index == capture_row || row_index == playback_row)
    {
        update_level_row(row_index);
    }
    mUpdating = false;
    if (row_index == capture_row)
    {
        refresh_source_label();
    }
    const auto device = selected_device(mEndpoints[row_index]);
    if (mCommands != nullptr && device)
    {
        const auto result = mCommands->request_formats(row_targets[row_index], *device);
        if (result.status != ModuleStatus::ok && !result.detail.empty())
        {
            mFeedback->setText(view_text("Format query rejected: ") + from_utf8(result.detail));
            mFeedback->setVisible(true);
        }
    }
}

void AudioSettingsView::update_level_row(std::size_t endpoint_index)
{
    auto* enabled = endpoint_index == capture_row ? mCaptureLevelEnabled : mPlaybackLevelEnabled;
    auto* spin = endpoint_index == capture_row ? mCaptureLevel : mPlaybackLevel;
    const auto& capability = endpoint_index == capture_row ? mOpened.capture_level : mOpened.playback_level;
    const auto& stored = endpoint_index == capture_row ? mOpened.settings.capture_level : mOpened.settings.playback_level;
    const auto& configured = endpoint_index == capture_row ? mOpened.settings.capture : mOpened.settings.playback;

    // The pair shows only where a hardware level is real or already stored; a
    // device that reports none hides it (set_row_hidden below), and the one
    // shared note sends routine RX/TX adjustment to the Audio page.
    const auto set_row_hidden = [this, spin, endpoint_index](bool hidden)
    {
        mLevelRowHidden[endpoint_index == capture_row ? 0U : 1U] = hidden;
        mForm->setRowVisible(spin, !hidden);
        mSoftwareLevelNote->setVisible(mLevelRowHidden[0] || mLevelRowHidden[1]);
    };

    // Capabilities and the stored desired level belong to the configured
    // device. A different selected device gets no inherited range, unit or
    // value, and no level is submitted for it. The contract cannot yet say
    // whether the NEW device supports a hardware level, so the pair stays
    // visible and says the capability is unknown; nothing is invented.
    const auto device = selected_device(mEndpoints[endpoint_index]);
    const bool same_device = (device.has_value() == configured.has_value()) && (!device || configured->device == *device);
    if (!same_device)
    {
        set_row_hidden(false);
        enabled->setEnabled(false);
        enabled->setChecked(false);
        enabled->setToolTip(view_text("Hardware level capabilities of the newly selected device are unknown; apply the device first."));
        spin->setEnabled(false);
        spin->setSuffix({});
        spin->setRange(0.0, 0.0);
        spin->setValue(0.0);
        return;
    }

    if (capability)
    {
        set_row_hidden(false);
        enabled->setEnabled(true);
        enabled->setToolTip({});
        spin->setRange(capability->minimum, capability->maximum);
        if (capability->step > 0.0)
        {
            spin->setSingleStep(capability->step);
        }
        spin->setSuffix(unit_suffix(capability->unit));
        enabled->setChecked(stored.has_value());
        spin->setEnabled(stored.has_value());
        spin->setValue(stored ? stored->value : capability->current);
        return;
    }

    if (stored)
    {
        // Hardware readback is temporarily unavailable: the stored desired
        // level is kept, shown read-only, and applied unchanged, not dropped.
        set_row_hidden(false);
        enabled->setEnabled(false);
        enabled->setChecked(true);
        enabled->setToolTip(view_text("Hardware readback is unavailable; the stored desired level is kept and applied unchanged."));
        spin->setEnabled(false);
        spin->setRange(stored->value, stored->value);
        spin->setSuffix(unit_suffix(stored->unit));
        spin->setValue(stored->value);
        return;
    }

    // No hardware level and nothing stored: the pair disappears instead of
    // sitting disabled, and the note names where level adjustment lives.
    enabled->setEnabled(false);
    enabled->setChecked(false);
    enabled->setToolTip({});
    spin->setEnabled(false);
    spin->setSuffix({});
    spin->setRange(0.0, 0.0);
    spin->setValue(0.0);
    set_row_hidden(true);
}

void AudioSettingsView::refresh_apply()
{
    const bool bound = mCommands != nullptr;
    mApplyButton->setEnabled(bound && mApplyState.available);
    QString reason;
    if (!bound)
    {
        reason = view_text("Audio commands are not bound; Apply is unavailable.");
    }
    else if (!mApplyState.available && !mApplyState.reason.empty())
    {
        reason = from_utf8(mApplyState.reason);
    }
    mApplyReason->setText(reason);
    mApplyReason->setVisible(!reason.isEmpty());
}

std::optional<AudioDeviceId> AudioSettingsView::selected_device(const EndpointRow& row) const
{
    const auto device_index = row.device->currentIndex();
    if (device_index <= 0 || static_cast<std::size_t>(device_index - 1) >= row.devices.size())
    {
        return std::nullopt;
    }
    return row.devices[static_cast<std::size_t>(device_index - 1)].id;
}

std::optional<AudioFormat> AudioSettingsView::selected_format(const EndpointRow& row) const
{
    const auto format_index = row.format->currentIndex();
    if (format_index <= 0 || static_cast<std::size_t>(format_index - 1) >= row.formats.size())
    {
        return std::nullopt;
    }
    return row.formats[static_cast<std::size_t>(format_index - 1)];
}

std::optional<AudioEndpointSelection> AudioSettingsView::selection(const EndpointRow& row) const
{
    const auto device = selected_device(row);
    if (!device)
    {
        return std::nullopt;
    }
    const auto format = selected_format(row);
    if (!format)
    {
        return std::nullopt;
    }
    return AudioEndpointSelection{*device, *format};
}

void AudioSettingsView::apply_draft()
{
    if (mCommands == nullptr || !mApplyState.available)
    {
        return;
    }

    // An endpoint whose device is selected but whose format is still pending
    // or unselected blocks Apply locally: nullopt is reserved for an explicit
    // no-device choice and never produced by an incomplete selection.
    for (std::size_t i = 0U; i < mEndpoints.size(); ++i)
    {
        if (selected_device(mEndpoints[i]).has_value() && !selected_format(mEndpoints[i]).has_value())
        {
            mFeedback->setText(view_text("The %1 device has no selected format yet (query pending or none chosen); pick a format or set the device to none.").arg(view_text(endpoint_names[i])));
            mFeedback->setVisible(true);
            return;
        }
    }

    AudioSettingsDraft draft{};
    draft.capture = selection(mEndpoints[capture_row]);
    // The source kind is derived, never picked: a selected capture device is
    // the live source; without one the saved-file developer path applies.
    draft.source_kind = draft.capture.has_value() ? AudioSourceKind::device : AudioSourceKind::file;
    draft.playback = selection(mEndpoints[playback_row]);
    draft.monitor = selection(mEndpoints[monitor_row]);

    // Levels: only for the configured device. A stored desired level with
    // unavailable readback passes through unchanged; a newly selected device
    // gets none, since its hardware support is unknown.
    const auto level_for = [this](std::size_t i) -> std::optional<AudioLevelSetting>
    {
        const auto* enabled = i == capture_row ? mCaptureLevelEnabled : mPlaybackLevelEnabled;
        const auto* spin = i == capture_row ? mCaptureLevel : mPlaybackLevel;
        const auto& capability = i == capture_row ? mOpened.capture_level : mOpened.playback_level;
        const auto& stored = i == capture_row ? mOpened.settings.capture_level : mOpened.settings.playback_level;
        const auto& configured = i == capture_row ? mOpened.settings.capture : mOpened.settings.playback;
        const auto device = selected_device(mEndpoints[i]);
        const bool same_device = (device.has_value() == configured.has_value()) && (!device || configured->device == *device);
        if (!same_device || !enabled->isChecked())
        {
            return std::nullopt;
        }
        if (capability)
        {
            return AudioLevelSetting{capability->unit, spin->value()};
        }
        return stored; // kept unchanged while readback is unavailable
    };
    draft.capture_level = level_for(capture_row);
    draft.playback_level = level_for(playback_row);

    const auto result = mCommands->apply_settings(mOpened.settings_revision, draft);
    if (result.status == ModuleStatus::ok)
    {
        // Admission to the host queue only; persistence is confirmed by a
        // later snapshot with an advanced settings revision.
        mSubmittedRevision = mOpened.settings_revision;
        mFeedback->setText(result.detail.empty() ? view_text("Selection submitted; waiting for the host to validate and save it.") : from_utf8(result.detail));
    }
    else
    {
        mFeedback->setText(view_text("Apply rejected: ") + (result.detail.empty() ? view_text("the host refused the draft.") : from_utf8(result.detail)));
    }
    mFeedback->setVisible(true);
}

} // namespace modem_app::terminal
