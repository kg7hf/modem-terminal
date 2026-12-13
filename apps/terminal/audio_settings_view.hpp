/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_panel_contract.hpp"

#include <QWidget>

#include <array>
#include <cstddef>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QPushButton;

namespace modem_app::terminal
{

// The Audio page for the framework Settings entry (ST07B-audio-v1.md §8):
// source kind, capture/playback/monitor device and format selection, and
// desired hardware levels where the device reports the capability. Pure
// configuration: the page edits an AudioSettingsDraft copy and hands it to
// AudioPanelCommands::apply_settings with the snapshot's settings revision;
// loading, editing or cancelling never opens a device or starts I/O, and the
// host revalidates everything at Apply. Selecting a device issues only the
// inert request_formats query; the keyed AudioFormatChoices results arrive
// through set_format_choices and are shown only for the matching device, with
// pending and failed queries stated. Selectable devices, formats and level
// ranges come only from the copied snapshot; nothing is hardcoded, and
// truncated enumerations are stated. Without bound commands, Apply stays
// disabled with its reason shown.
class AudioSettingsView final : public QWidget
{
public:
    explicit AudioSettingsView(QWidget* parent = nullptr);
    AudioSettingsView(AudioPanelCommands& commands, QWidget* parent = nullptr);

    // Reset the draft and the selectable lists from a copied snapshot.
    void open_draft(const AudioPanelSnapshot& snapshot);
    void refresh_catalog(const AudioPanelSnapshot& snapshot);
    // Refresh one endpoint's keyed format-query result without touching the
    // edited draft.
    void set_format_choices(AudioFormatTarget target, const AudioFormatChoices& choices);
    // Refresh only Apply availability while the page stays open.
    void set_apply_state(const AudioActionState& apply_state);
    // Live capture level while adjusting (frozen GUI seam): renders the copied
    // snapshot meter on the page without rebuilding the edited draft. Absent
    // means unmeasured and empties the bar; the view never invents a level.
    void set_capture_meter(const std::optional<AudioMeter>& meter);

private:
    AudioSettingsView(AudioPanelCommands* commands, QWidget* parent);

    struct EndpointRow
    {
        QComboBox* device{};
        QComboBox* format{};
        std::vector<AudioDeviceDescriptor> devices{};
        std::vector<AudioFormat> formats{};
        AudioFormatChoices choices{};
    };

    void reset_fields(bool keep_draft = false);
    void apply_draft();
    void refresh_apply();
    void device_changed(std::size_t row_index);
    void update_level_row(std::size_t endpoint_index);
    void render_choices(std::size_t row_index, const AudioFormatChoices& choices, const std::optional<AudioFormat>& keep);
    [[nodiscard]] std::optional<AudioDeviceId> selected_device(const EndpointRow& row) const;
    [[nodiscard]] std::optional<AudioFormat> selected_format(const EndpointRow& row) const;
    [[nodiscard]] std::optional<AudioEndpointSelection> selection(const EndpointRow& row) const;

    AudioPanelCommands* mCommands{};
    AudioPanelSnapshot mOpened{};
    AudioActionState mApplyState{};
    std::optional<std::uint64_t> mSubmittedRevision{};
    bool mUpdating{};

    class AudioLevelBar* mCaptureMeterBar{};
    QLabel* mCaptureMeterText{};
    QLabel* mSourceKind{};
    void refresh_source_label();
    std::array<EndpointRow, 3U> mEndpoints{}; // capture, playback, monitor
    QLabel* mTruncationNote{};
    QFormLayout* mForm{};
    QCheckBox* mCaptureLevelEnabled{};
    QDoubleSpinBox* mCaptureLevel{};
    QCheckBox* mPlaybackLevelEnabled{};
    QDoubleSpinBox* mPlaybackLevel{};
    // A device without hardware level control hides its pair entirely; the
    // one note sends routine RX/TX level adjustment to the Audio page.
    QLabel* mSoftwareLevelNote{};
    std::array<bool, 2U> mLevelRowHidden{};
    QLabel* mApplyReason{};
    QLabel* mFeedback{};
    QPushButton* mApplyButton{};
    QPushButton* mCancelButton{};
};

} // namespace modem_app::terminal
