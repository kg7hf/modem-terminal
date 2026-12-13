/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07B: focused acceptance for the Audio tab and Audio Settings page alone,
// against the frozen AudioPanelSnapshot/AudioPanelCommands contract. The
// recording commands object below is a TEST-ONLY presenter; no provider,
// module, device or window code is involved and no audio I/O can occur.
#include "ale_plan_view.hpp"
#include "audio_settings_view.hpp"
#include "audio_setup_view.hpp"
#include "audio_workspace.hpp"
#include "exchange_history_view.hpp"
#include "module_setup_view.hpp"
#include "operator_workspace.hpp"
#include "radio_models.hpp"
#include "station_settings_dialog.hpp"

#include <QFont>
#include <QFontDatabase>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QDialogButtonBox>
#include <QDir>
#include <QPalette>
#include <QSpinBox>
#include <QStackedWidget>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSlider>
#include <QStandardItemModel>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QToolButton>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{

using namespace modem_app::terminal;

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

// TEST-ONLY presenter: records every admitted command and answers with a
// configurable result. It never opens devices or starts streams.
struct RecordingCommands final : AudioPanelCommands
{
    struct ApplyCall
    {
        std::uint64_t revision{};
        AudioSettingsDraft draft{};
    };
    struct MonitorCall
    {
        AudioSourceStamp source{};
        bool enabled{};
        std::uint8_t volume{};
        bool muted{};
    };

    struct FormatQuery
    {
        AudioFormatTarget target{};
        AudioDeviceId device{};
    };

    std::vector<std::string> calls{};
    std::vector<ApplyCall> applied{};
    std::vector<MonitorCall> monitor_calls{};
    std::vector<FormatQuery> format_queries{};
    AudioActionResult next{};

    AudioActionResult refresh_devices() override
    {
        calls.emplace_back("refresh");
        return next;
    }
    AudioActionResult request_formats(AudioFormatTarget target, const AudioDeviceId& device) override
    {
        calls.emplace_back("request_formats");
        format_queries.push_back({target, device});
        return next;
    }
    AudioActionResult apply_settings(std::uint64_t expected_revision, const AudioSettingsDraft& draft) override
    {
        calls.emplace_back("apply");
        applied.push_back({expected_revision, draft});
        return next;
    }
    AudioActionResult open_file(const std::filesystem::path&) override
    {
        calls.emplace_back("open_file");
        return next;
    }
    AudioActionResult start() override
    {
        calls.emplace_back("start");
        return next;
    }
    AudioActionResult pause_resume(AudioSourceStamp) override
    {
        calls.emplace_back("pause_resume");
        return next;
    }
    AudioActionResult stop() override
    {
        calls.emplace_back("stop");
        return next;
    }
    struct RouteCall
    {
        AudioSourceStamp source{};
        SubscriptionId subscriber{};
        bool enabled{};
    };
    std::vector<RouteCall> route_calls{};

    AudioActionResult route_subscriber(AudioSourceStamp source, SubscriptionId subscriber, bool enabled) override
    {
        calls.emplace_back("route");
        route_calls.push_back({source, subscriber, enabled});
        return next;
    }
    AudioActionResult abort_playback(AudioPlaybackToken) override
    {
        calls.emplace_back("abort");
        return next;
    }
    AudioActionResult set_monitor(AudioSourceStamp source, bool enabled) override
    {
        calls.emplace_back("monitor");
        monitor_calls.push_back({source, enabled, 0U, false});
        return next;
    }

    struct MonitorLevelCall
    {
        std::uint8_t volume{};
        bool muted{};
    };
    std::vector<MonitorLevelCall> monitor_level_calls{};

    AudioActionResult set_monitor_level(std::uint8_t volume_percent, bool muted) override
    {
        calls.emplace_back("monitor_level");
        monitor_level_calls.push_back({volume_percent, muted});
        return next;
    }

    struct RecordCall
    {
        AudioSourceStamp source{};
        std::filesystem::path destination{};
    };
    std::vector<RecordCall> record_calls{};

    AudioActionResult start_recording(AudioSourceStamp source, const std::filesystem::path& destination) override
    {
        calls.emplace_back("start_recording");
        record_calls.push_back({source, destination});
        return next;
    }
    AudioActionResult stop_recording() override
    {
        calls.emplace_back("stop_recording");
        return next;
    }

    struct RxLevelCall
    {
        AudioSourceStamp source{};
        SubscriptionId subscriber{};
        std::uint32_t level{};
    };
    std::vector<RxLevelCall> rx_levels{};
    AudioActionResult set_rx_software_level(AudioSourceStamp source, SubscriptionId subscriber, std::uint32_t level) override
    {
        calls.emplace_back("rx_level");
        rx_levels.push_back({source, subscriber, level});
        return next;
    }

    struct TxLevelCall
    {
        std::uint64_t stream{};
        std::uint32_t level{};
    };
    std::vector<TxLevelCall> tx_levels{};
    AudioActionResult set_tx_software_level(std::uint64_t stream, std::uint32_t level) override
    {
        calls.emplace_back("tx_level");
        tx_levels.push_back({stream, level});
        return next;
    }
};

[[nodiscard]] AudioFormat make_format(std::uint32_t rate, std::uint8_t channels, AudioEncoding encoding = AudioEncoding::signed_pcm, std::uint8_t bits = 16U)
{
    AudioFormat format{};
    format.sample_rate_hz = rate;
    format.encoding = encoding;
    format.container_bits = bits;
    format.valid_bits = bits;
    format.channels = channels;
    return format;
}

[[nodiscard]] AudioDeviceDescriptor make_device(const char* id, const char* name, AudioDirection direction, bool is_default = false)
{
    AudioDeviceDescriptor descriptor{};
    std::snprintf(descriptor.id.value.data(), descriptor.id.value.size(), "%s", id);
    std::snprintf(descriptor.name.data(), descriptor.name.size(), "%s", name);
    descriptor.direction = direction;
    descriptor.is_default = is_default;
    return descriptor;
}

[[nodiscard]] std::array<QAction*, operator_action_count> no_actions()
{
    return {};
}

int check_workspace_defaults()
{
    AudioWorkspace workspace(no_actions());
    const auto* capture_device = workspace.findChild<QLabel*>(QStringLiteral("audioCaptureDevice"));
    const auto* capture_meter = workspace.findChild<QLabel*>(QStringLiteral("audioCaptureMeter"));
    const auto* mute = workspace.findChild<QCheckBox*>(QStringLiteral("audioMonitorMute"));
    const auto* volume = workspace.findChild<QSlider*>(QStringLiteral("audioMonitorVolume"));
    const auto* start = workspace.findChild<QToolButton*>(QStringLiteral("audioStart"));
    const auto* reason = workspace.findChild<QLabel*>(QStringLiteral("audioTransportReason"));
    const auto* fault = workspace.findChild<QLabel*>(QStringLiteral("audioStreamFault"));
    const auto* owner = workspace.findChild<QLabel*>(QStringLiteral("audioPlaybackOwner"));
    auto* developer_toggle = workspace.findChild<QToolButton*>(QStringLiteral("audioDeveloperToggle"));
    const auto* developer_panel = workspace.findChild<QFrame*>(QStringLiteral("audioDeveloperPanel"));
    if (!capture_device || !capture_meter || !mute || !volume || !start || !reason || !fault || !owner || !developer_toggle || !developer_panel)
    {
        return fail("Audio workspace widgets were not found by object name.");
    }
    if (capture_device->text() != QStringLiteral("No device selected.") || capture_meter->text() != QStringLiteral("Level not measured."))
    {
        return fail("Defaults invented a device or a level.");
    }
    if (mute->isEnabled() || volume->isEnabled() || start->isEnabled() || reason->text().isEmpty() || fault->isVisible())
    {
        return fail("Unbound defaults left a control enabled, hid the reason, or showed a fault.");
    }
    if (owner->text() != QStringLiteral("No playback owner."))
    {
        return fail("Defaults invented a playback owner.");
    }
    // WAV replay is a developer tool and stays collapsed by default.
    if (developer_panel->isVisibleTo(&workspace))
    {
        return fail("The developer file-tools area was expanded by default.");
    }
    developer_toggle->setChecked(true);
    if (!developer_panel->isVisibleTo(&workspace) || workspace.findChild<QToolButton*>(QStringLiteral("audioStartRecording")))
    {
        return fail("Audio developer tools did not retain replay or still exposed Recording.");
    }
    return 0;
}

int check_workspace_rendering()
{
    AudioWorkspace workspace(no_actions());

    // Idle widget: with neither a capture device nor a loaded file, the page
    // says no input is selected, and an unselected endpoint claims no level
    // capability (unknown until a device is chosen).
    workspace.set_audio_snapshot(AudioPanelSnapshot{});
    const auto* idle_source_kind = workspace.findChild<QLabel*>(QStringLiteral("audioSourceKind"));
    const auto* idle_capture_level = workspace.findChild<QLabel*>(QStringLiteral("audioCaptureLevel"));
    if (!idle_source_kind->text().startsWith(QStringLiteral("No input selected")) ||
        idle_capture_level->text().contains(QStringLiteral("not supported")))
    {
        return fail("The idle empty state invented a source or a level capability.");
    }

    AudioPanelSnapshot snapshot{};
    snapshot.source_kind = AudioSourceKind::file;
    snapshot.source_name = "capture-2026-11-21.wav";
    snapshot.original_file_format = make_format(44100U, 1U, AudioEncoding::ieee_float, 32U);
    snapshot.total_file_frames = 441000U;
    snapshot.settings.capture = AudioEndpointSelection{make_device("usb-1", "USB Codec", AudioDirection::capture).id, make_format(48000U, 1U)};
    snapshot.native.actual_capture = AudioEndpointSelection{make_device("usb-1", "USB Codec", AudioDirection::capture).id, make_format(44100U, 1U)};
    snapshot.capture_devices.push_back(make_device("usb-1", "USB Codec", AudioDirection::capture));
    snapshot.input.phase = AudioStreamPhase::eof;
    snapshot.input.delivered_frames = 441000U;
    snapshot.input.overrun_events = 2U;
    snapshot.input.discarded_frames = 128U;
    AudioMeter meter{};
    meter.peak_dbfs = -1.2;
    meter.rms_dbfs = -14.6;
    meter.clipped_samples = 7U;
    snapshot.input.meter = meter;
    snapshot.monitor.state = AudioMonitorState::running;
    snapshot.monitor.volume_percent = 40U;
    snapshot.monitor.muted = false;
    snapshot.playback_owner = "ALE transmitter";
    snapshot.fault = "capture device was removed";
    snapshot.actions[static_cast<std::size_t>(AudioPanelAction::monitor)] = {true, {}};

    workspace.set_audio_snapshot(snapshot);

    const auto* source_format = workspace.findChild<QLabel*>(QStringLiteral("audioSourceFormat"));
    const auto* capture_format = workspace.findChild<QLabel*>(QStringLiteral("audioCaptureFormat"));
    const auto* input_state = workspace.findChild<QLabel*>(QStringLiteral("audioInputState"));
    const auto* capture_meter = workspace.findChild<QLabel*>(QStringLiteral("audioCaptureMeter"));
    const auto* counters = workspace.findChild<QLabel*>(QStringLiteral("audioCaptureCounters"));
    const auto* mute = workspace.findChild<QCheckBox*>(QStringLiteral("audioMonitorMute"));
    const auto* volume = workspace.findChild<QSlider*>(QStringLiteral("audioMonitorVolume"));
    const auto* fault = workspace.findChild<QLabel*>(QStringLiteral("audioStreamFault"));
    const auto* owner = workspace.findChild<QLabel*>(QStringLiteral("audioPlaybackOwner"));
    const auto* playback_meter = workspace.findChild<QLabel*>(QStringLiteral("audioPlaybackMeter"));

    if (!source_format->text().contains(QStringLiteral("44100")) || !source_format->text().contains(QStringLiteral("float")))
    {
        return fail("The original file format was not rendered exactly.");
    }
    if (!capture_format->text().contains(QStringLiteral("Requested")) || !capture_format->text().contains(QStringLiteral("Actual")) ||
        !capture_format->text().contains(QStringLiteral("differs from requested")))
    {
        return fail("A requested/actual format difference was not made explicit.");
    }
    if (!input_state->text().contains(QStringLiteral("End of file")))
    {
        return fail("EOF was not rendered as its own capture state.");
    }
    if (!capture_meter->text().contains(QStringLiteral("-1.2")) || !capture_meter->text().contains(QStringLiteral("CLIPPING")))
    {
        return fail("The measured capture meter or clipping flag was not rendered.");
    }
    // The graphical live meter renders the same copied meter fields; absent
    // means an empty bar (idle snapshot above), never a simulated level.
    const auto* capture_bar = workspace.findChild<QWidget*>(QStringLiteral("audioCaptureMeterBar"));
    const auto* playback_bar = workspace.findChild<QWidget*>(QStringLiteral("audioPlaybackMeterBar"));
    if (!capture_bar || !playback_bar)
    {
        return fail("The live meter bars were not found by object name.");
    }
    if (!capture_bar->property("meter_present").toBool() || !capture_bar->property("clipped").toBool() ||
        capture_bar->property("rms_dbfs").toDouble() != -14.6 || playback_bar->property("meter_present").toBool())
    {
        return fail("The live meter bars did not render the copied meter fields truthfully.");
    }
    // The chosen device name renders bold and readable (descriptor name over
    // the internal id), escaped as rich text.
    const auto* capture_device_line = workspace.findChild<QLabel*>(QStringLiteral("audioCaptureDevice"));
    if (!capture_device_line->text().contains(QStringLiteral("<b>USB Codec</b>")) || capture_device_line->text().contains(QStringLiteral("usb-1")))
    {
        return fail("The selected device name was not rendered bold and readable.");
    }
    // Stop output stays on screen while a playback owner is reported, and only
    // then; the idle snapshot above must leave it hidden.
    const auto* stop_output = workspace.findChild<QToolButton*>(QStringLiteral("audioAbortPlayback"));
    if (!stop_output->isVisibleTo(&workspace))
    {
        return fail("Stop output was hidden while an owner holds the output.");
    }
    workspace.set_audio_snapshot(AudioPanelSnapshot{});
    if (stop_output->isVisibleTo(&workspace))
    {
        return fail("Stop output stayed visible with no playback owner.");
    }
    workspace.set_audio_snapshot(snapshot);
    if (!counters->isVisible() && counters->text().isEmpty())
    {
        return fail("Capture loss counters were not rendered.");
    }
    // No ALE routing or decoder controls on the Audio page.
    if (workspace.findChild<QToolButton*>(QStringLiteral("audioSubscriberToggle")) != nullptr || workspace.findChild<QLabel*>(QStringLiteral("audioSubscribers")) != nullptr)
    {
        return fail("ALE subscription controls appeared on the Audio page.");
    }
    // With a capture device selected, file replay is unreachable.
    const auto* open_file = workspace.findChild<QToolButton*>(QStringLiteral("audioOpenFile"));
    if (open_file->isEnabled())
    {
        return fail("Open File stayed available while a capture device is selected.");
    }
    if (mute->isEnabled() || volume->isEnabled() || volume->value() != 40)
    {
        return fail("Unbound monitor controls were enabled, or the copied volume was not shown.");
    }
    if (fault->text() != QStringLiteral("capture device was removed") || !owner->text().contains(QStringLiteral("ALE transmitter")))
    {
        return fail("The fault or playback owner was not rendered.");
    }
    if (playback_meter->text() != QStringLiteral("Level not measured."))
    {
        return fail("An absent playback meter was not reported as unmeasured.");
    }
    return 0;
}

int check_workspace_commands()
{
    RecordingCommands commands{};
    std::array<QAction*, operator_action_count> actions{};
    AudioWorkspace workspace(actions, commands);

    AudioPanelSnapshot snapshot{};
    snapshot.input.source = AudioSourceStamp{{}, 11U, 3U};
    snapshot.monitor.state = AudioMonitorState::running;
    snapshot.monitor.volume_percent = 55U;
    snapshot.monitor.level_adjustment = {true, {}};
    for (auto& state : snapshot.actions)
    {
        state = {true, {}};
    }
    workspace.set_audio_snapshot(snapshot);

    auto* start = workspace.findChild<QToolButton*>(QStringLiteral("audioStart"));
    auto* stop = workspace.findChild<QToolButton*>(QStringLiteral("audioStop"));
    auto* mute = workspace.findChild<QCheckBox*>(QStringLiteral("audioMonitorMute"));
    if (!mute->isEnabled())
    {
        return fail("Available bound actions were not enabled.");
    }
    // The sound card streams continuously: the page offers no native
    // Start/Stop controls in any mode. Saved WAV playback is a developer
    // tool; its file transport dispatches the contract actions in file mode.
    auto* file_start = workspace.findChild<QToolButton*>(QStringLiteral("audioFileStart"));
    auto* file_stop = workspace.findChild<QToolButton*>(QStringLiteral("audioFileStop"));
    if (!file_start || !file_stop)
    {
        return fail("The developer file transport buttons were not found by object name.");
    }
    if (start->isVisibleTo(&workspace) || stop->isVisibleTo(&workspace))
    {
        return fail("Native Start/Stop controls exist although the source streams continuously.");
    }
    if (!file_start->isEnabled() || !file_stop->isEnabled())
    {
        return fail("The developer file transport was unavailable in file mode.");
    }
    // Without a selected capture device the file developer tool is available;
    // selecting one makes file replay unreachable even with the action open.
    auto* open_file = workspace.findChild<QToolButton*>(QStringLiteral("audioOpenFile"));
    if (!open_file->isEnabled())
    {
        return fail("Open File was unavailable although no capture device is selected.");
    }
    auto with_device = snapshot;
    AudioEndpointSelection capture{};
    capture.device.value[0] = 'u';
    with_device.settings.capture = capture;
    workspace.set_audio_snapshot(with_device);
    if (open_file->isEnabled())
    {
        return fail("Open File stayed enabled while a capture device is selected.");
    }
    // Device mode: still no native Start/Stop (continuous streaming), and the
    // file transport is parked while a live device is the source.
    if (start->isVisibleTo(&workspace) || stop->isVisibleTo(&workspace) || file_start->isEnabled() || file_stop->isEnabled())
    {
        return fail("Device mode exposed a transport it must not.");
    }
    workspace.set_audio_snapshot(snapshot);
    file_start->click();
    file_stop->click();
    if (commands.calls != std::vector<std::string>{"start", "stop"})
    {
        return fail("File transport clicks did not reach the commands in order.");
    }

    // The mute toggle is a parameter-only session preference: it carries
    // the current volume draft and never a source or a transport change.
    mute->setChecked(true);
    if (commands.monitor_level_calls.size() != 1U || !commands.monitor_level_calls.back().muted ||
        commands.monitor_level_calls.back().volume != 55U || commands.calls.back() != "monitor_level")
    {
        return fail("The mute toggle did not send the parameter-only level command.");
    }

    // A snapshot refresh must not echo a monitor command back.
    const auto before = commands.monitor_level_calls.size();
    workspace.set_audio_snapshot(snapshot);
    if (commands.monitor_level_calls.size() != before || commands.monitor_calls.size() != 0U)
    {
        return fail("Rendering a snapshot sent a monitor command.");
    }

    return 0;
}

int check_settings_view()
{
    RecordingCommands commands{};
    AudioSettingsView view(commands);

    auto* source_kind = view.findChild<QLabel*>(QStringLiteral("audioSettingsSourceKind"));
    auto* capture_device = view.findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureDevice"));
    auto* capture_format = view.findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureFormat"));
    auto* capture_level_enabled = view.findChild<QCheckBox*>(QStringLiteral("audioSettingsCaptureLevelEnabled"));
    auto* apply = view.findChild<QPushButton*>(QStringLiteral("audioSettingsApply"));
    auto* cancel = view.findChild<QPushButton*>(QStringLiteral("audioSettingsCancel"));
    auto* feedback = view.findChild<QLabel*>(QStringLiteral("audioSettingsFeedback"));
    auto* reason = view.findChild<QLabel*>(QStringLiteral("audioSettingsApplyReason"));
    if (!source_kind || !capture_device || !capture_format || !capture_level_enabled || !apply || !cancel || !feedback || !reason)
    {
        return fail("Settings widgets were not found by object name.");
    }

    // The page hard-sets its own readable panel (background and ink), so a
    // dark native palette can never render it dark-on-dark.
    if (!view.styleSheet().contains(QStringLiteral("background-color")) || !view.testAttribute(Qt::WA_StyledBackground))
    {
        return fail("The Settings page does not paint its own readable panel.");
    }
    // The live capture meter renders only what set_capture_meter hands it.
    auto* settings_bar = view.findChild<QWidget*>(QStringLiteral("audioSettingsCaptureMeterBar"));
    auto* settings_meter_text = view.findChild<QLabel*>(QStringLiteral("audioSettingsCaptureMeterText"));
    if (!settings_bar || !settings_meter_text || settings_bar->property("meter_present").toBool())
    {
        return fail("The Settings live meter was missing or invented a level.");
    }
    AudioMeter live{};
    live.peak_dbfs = -3.5;
    live.rms_dbfs = -20.0;
    live.clipped_samples = 0U;
    view.set_capture_meter(live);
    if (!settings_bar->property("meter_present").toBool() || settings_bar->property("clipped").toBool() ||
        !settings_meter_text->text().contains(QStringLiteral("-20.0")))
    {
        return fail("The Settings live meter did not render the forwarded meter.");
    }
    view.set_capture_meter(std::nullopt);
    if (settings_bar->property("meter_present").toBool() || settings_meter_text->text() != QStringLiteral("Level not measured."))
    {
        return fail("Clearing the Settings live meter did not return to unmeasured.");
    }

    // The empty default reports no capabilities and cannot apply.
    if (apply->isEnabled() || capture_device->itemText(0) != QStringLiteral("(no devices reported)") || capture_level_enabled->isEnabled())
    {
        return fail("The empty settings default invented devices, levels or an available Apply.");
    }

    AudioPanelSnapshot snapshot{};
    snapshot.settings_revision = 9U;
    snapshot.apply_settings = {true, {}};
    snapshot.capture_devices.push_back(make_device("usb-1", "USB Codec", AudioDirection::capture, true));
    snapshot.capture_devices.push_back(make_device("hdmi-0", "HDMI capture", AudioDirection::capture));
    snapshot.settings.capture = AudioEndpointSelection{snapshot.capture_devices.front().id, make_format(44100U, 2U)};
    snapshot.capture_formats.device = snapshot.capture_devices.front().id;
    snapshot.capture_formats.phase = AudioFormatQueryPhase::ready;
    snapshot.capture_formats.formats.push_back(make_format(44100U, 2U));
    snapshot.capture_formats.formats.push_back(make_format(96000U, 1U, AudioEncoding::ieee_float, 32U));
    AudioHardwareLevel level{};
    level.unit = AudioLevelUnit::decibels;
    level.minimum = -30.0;
    level.maximum = 12.0;
    level.step = 1.5;
    level.current = 0.0;
    snapshot.capture_level = level;
    view.open_draft(snapshot);

    // The selectable rates come from the keyed query result, not a hardcoded
    // 48 kHz, and the configured format is preselected.
    if (capture_format->count() != 3 || !capture_format->itemText(1).contains(QStringLiteral("44100")) || !capture_format->itemText(2).contains(QStringLiteral("96000")) ||
        capture_format->currentIndex() != 1)
    {
        return fail("Capability-reported formats were not offered exactly.");
    }

    // Changing the device issues only the inert format query and shows that
    // this device's formats are not known yet.
    capture_device->setCurrentIndex(2);
    if (commands.format_queries.size() != 1U || commands.format_queries.back().target != AudioFormatTarget::capture ||
        std::strcmp(commands.format_queries.back().device.value.data(), "hdmi-0") != 0)
    {
        return fail("Selecting a device did not issue exactly the keyed format query.");
    }
    if (capture_format->count() != 1 || !capture_format->itemText(0).contains(QStringLiteral("not yet queried")))
    {
        return fail("The old device's formats were shown for the newly selected device.");
    }

    // The derived source line follows the capture selection; a device with a
    // pending format blocks Apply locally and never reaches the host.
    if (!source_kind->text().contains(QStringLiteral("Live capture device")))
    {
        return fail("The derived source line did not follow the capture selection.");
    }
    apply->click();
    if (!commands.applied.empty() || !feedback->text().contains(QStringLiteral("no selected format")))
    {
        return fail("A device without a chosen format reached the host.");
    }

    // The keyed query result arrives and only then offers the new formats.
    AudioFormatChoices ready{};
    ready.device = snapshot.capture_devices.back().id;
    ready.phase = AudioFormatQueryPhase::ready;
    ready.formats.push_back(make_format(96000U, 1U, AudioEncoding::ieee_float, 32U));
    view.set_format_choices(AudioFormatTarget::capture, ready);
    if (capture_format->count() != 2 || !capture_format->itemText(1).contains(QStringLiteral("96000")))
    {
        return fail("The arrived keyed query result was not offered.");
    }

    // The configured device's level capability is never inherited by the
    // newly selected device: editing is invalidated and nothing is submitted.
    if (capture_level_enabled->isEnabled() || capture_level_enabled->isChecked())
    {
        return fail("The old device's level capability stayed editable for the new device.");
    }

    capture_format->setCurrentIndex(1);
    apply->click();
    if (commands.applied.size() != 1U)
    {
        return fail("A complete draft did not reach the host exactly once.");
    }
    const auto& call = commands.applied.back();
    if (call.revision != 9U || call.draft.source_kind != AudioSourceKind::device || !call.draft.capture ||
        std::strcmp(call.draft.capture->device.value.data(), "hdmi-0") != 0 || call.draft.capture->format.sample_rate_hz != 96000U ||
        call.draft.capture_level.has_value() || call.draft.playback.has_value())
    {
        return fail("The applied draft did not carry the exact selections and revision.");
    }
    // Admission is reported as submitted, not as saved.
    if (!feedback->text().contains(QStringLiteral("submitted")))
    {
        return fail("Queue admission was presented as persistence.");
    }

    // A rejected Apply preserves the edited draft and shows the host's reason.
    commands.next = {ModuleStatus::unsupported, "capture format is not supported"};
    apply->click();
    if (commands.applied.size() != 2U || !feedback->text().contains(QStringLiteral("capture format is not supported")) ||
        capture_device->currentIndex() != 2)
    {
        return fail("A rejected Apply lost the draft or the host's reason.");
    }

    // Cancel drops the edits back to the opened draft without any command.
    const auto calls_before = commands.calls.size();
    cancel->click();
    if (commands.calls.size() != calls_before || capture_device->currentIndex() != 1 ||
        !capture_format->itemText(capture_format->currentIndex()).contains(QStringLiteral("44100")))
    {
        return fail("Cancel sent a command or kept the dropped draft.");
    }

    // Apply availability tracks the live state while the page stays open.
    view.set_apply_state({false, "stop the running source first"});
    if (apply->isEnabled() || reason->text() != QStringLiteral("stop the running source first"))
    {
        return fail("An unavailable Apply hid its reason.");
    }
    view.set_apply_state({true, {}});

    // A SUCCESSFUL authoritative refresh that no longer lists the chosen
    // format does not reinsert it as a choice: it stays visible only as
    // disabled unavailable context, no other rate is chosen silently, and
    // Apply needs an explicit valid selection again.
    capture_format->setCurrentIndex(1); // 44100 on usb-1 (the opened draft)
    AudioFormatChoices refreshed{};
    refreshed.device = snapshot.capture_devices.front().id;
    refreshed.phase = AudioFormatQueryPhase::ready;
    refreshed.formats.push_back(make_format(96000U, 1U, AudioEncoding::ieee_float, 32U));
    view.set_format_choices(AudioFormatTarget::capture, refreshed);
    if (capture_format->currentIndex() != 0)
    {
        return fail("An authoritative refresh silently chose a format.");
    }
    const auto unavailable_index = capture_format->count() - 1;
    const auto* capture_model = qobject_cast<const QStandardItemModel*>(capture_format->model());
    if (!capture_format->itemText(unavailable_index).contains(QStringLiteral("44100")) ||
        !capture_format->itemText(unavailable_index).contains(QStringLiteral("not supported")) ||
        !capture_model || capture_model->item(unavailable_index)->isEnabled())
    {
        return fail("The unsupported saved format was not kept as disabled context.");
    }
    const auto authoritative_applies = commands.applied.size();
    apply->click();
    if (commands.applied.size() != authoritative_applies || !feedback->text().contains(QStringLiteral("no selected format")))
    {
        return fail("Apply proceeded without an explicit valid format selection.");
    }
    capture_format->setCurrentIndex(1); // the explicit valid 96000 choice
    AudioFormatChoices foreign{};
    foreign.device = snapshot.capture_devices.back().id; // hdmi-0, not selected
    foreign.phase = AudioFormatQueryPhase::ready;
    foreign.formats.push_back(make_format(8000U, 1U));
    const auto items_before = capture_format->count();
    view.set_format_choices(AudioFormatTarget::capture, foreign);
    if (capture_format->count() != items_before || !capture_format->itemText(capture_format->currentIndex()).contains(QStringLiteral("96000")))
    {
        return fail("A result keyed to a different device replaced the active list.");
    }

    // An endpoint with a device but a pending/unselected format blocks Apply
    // locally; an incomplete selection never becomes an explicit none.
    capture_format->setCurrentIndex(0);
    const auto applies_before = commands.applied.size();
    apply->click();
    if (commands.applied.size() != applies_before || !feedback->text().contains(QStringLiteral("no selected format")))
    {
        return fail("A device without a chosen format reached the host as nullopt.");
    }
    capture_format->setCurrentIndex(1);

    // Persistence is confirmed only by a later snapshot with an advanced
    // settings revision.
    commands.next = {};
    apply->click();
    if (!feedback->text().contains(QStringLiteral("submitted")))
    {
        return fail("The second admission was presented as persistence.");
    }
    auto confirmed = snapshot;
    confirmed.settings_revision = 10U;
    view.open_draft(confirmed);
    // The acknowledgement is "saved", never a live-apply claim: the source
    // streams continuously and the actual state shows on the Audio page.
    if (!feedback->isVisibleTo(&view) || !feedback->text().contains(QStringLiteral("Selection saved")) ||
        feedback->text().contains(QStringLiteral("applied")))
    {
        return fail("The confirmed submit was not acknowledged as a saved selection.");
    }
    // Meter ticks while adjusting must preserve the edited draft.
    auto* capture_combo = view.findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureDevice"));
    const auto draft_index = capture_combo->currentIndex();
    const auto draft_text = capture_combo->currentText();
    AudioMeter tick{};
    tick.rms_dbfs = -18.0;
    tick.peak_dbfs = -2.0;
    view.set_capture_meter(tick);
    view.set_capture_meter(std::nullopt);
    if (capture_combo->currentIndex() != draft_index || capture_combo->currentText() != draft_text)
    {
        return fail("A meter tick rebuilt or changed the edited draft.");
    }

    // A stored desired level with unavailable readback is kept read-only and
    // passed through unchanged, never silently dropped.
    auto unobserved = snapshot;
    unobserved.capture_level.reset();
    unobserved.settings.capture_level = AudioLevelSetting{AudioLevelUnit::decibels, -3.0};
    view.open_draft(unobserved);
    auto* capture_level_spin = view.findChild<QDoubleSpinBox*>(QStringLiteral("audioSettingsCaptureLevel"));
    if (!capture_level_enabled->isChecked() || capture_level_enabled->isEnabled() || capture_level_spin->isEnabled() || capture_level_spin->value() != -3.0)
    {
        return fail("A stored desired level with unavailable readback was not kept read-only.");
    }
    apply->click();
    if (commands.applied.empty() || !commands.applied.back().draft.capture_level ||
        commands.applied.back().draft.capture_level->value != -3.0 || commands.applied.back().draft.capture_level->unit != AudioLevelUnit::decibels)
    {
        return fail("The stored desired level was dropped instead of passing through unchanged.");
    }
    return 0;
}

// The hardware level pairs show only where a hardware level is real or
// already stored: an unsupported endpoint hides its pair and the one note
// sends routine RX/TX adjustment to the Audio page, while a stored value
// survives unseen capability loss unchanged and an unknown new device keeps
// the existing explain-unknown fields.
int check_settings_hardware_level_rows()
{
    RecordingCommands commands{};
    AudioSettingsView view(commands);

    auto* capture_enabled = view.findChild<QCheckBox*>(QStringLiteral("audioSettingsCaptureLevelEnabled"));
    auto* capture_spin = view.findChild<QDoubleSpinBox*>(QStringLiteral("audioSettingsCaptureLevel"));
    auto* playback_enabled = view.findChild<QCheckBox*>(QStringLiteral("audioSettingsPlaybackLevelEnabled"));
    auto* playback_spin = view.findChild<QDoubleSpinBox*>(QStringLiteral("audioSettingsPlaybackLevel"));
    auto* note = view.findChild<QLabel*>(QStringLiteral("audioSettingsSoftwareLevelNote"));
    auto* capture_device = view.findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureDevice"));
    auto* apply = view.findChild<QPushButton*>(QStringLiteral("audioSettingsApply"));
    if (!capture_enabled || !capture_spin || !playback_enabled || !playback_spin || !note || !capture_device || !apply)
    {
        return fail("Hardware level widgets were not found by object name.");
    }

    // No capability and nothing stored anywhere: both pairs disappear and the
    // single note names where level adjustment lives.
    if (!capture_enabled->isHidden() || !capture_spin->isHidden() || !playback_enabled->isHidden() || !note->isVisibleTo(&view))
    {
        return fail("Unsupported hardware level pairs did not hide behind the Audio note.");
    }
    if (!note->text().contains(QStringLiteral("Audio")))
    {
        return fail("The software level note does not name the Audio page.");
    }

    // A real capture capability shows that pair with the device's own range;
    // the unsupported playback pair stays hidden, so the note stays.
    AudioPanelSnapshot snapshot{};
    snapshot.settings_revision = 4U;
    snapshot.apply_settings = {true, {}};
    snapshot.capture_devices.push_back(make_device("usb-1", "USB Codec", AudioDirection::capture, true));
    snapshot.settings.capture = AudioEndpointSelection{snapshot.capture_devices.front().id, make_format(48000U, 1U)};
    snapshot.capture_formats.device = snapshot.capture_devices.front().id;
    snapshot.capture_formats.phase = AudioFormatQueryPhase::ready;
    snapshot.capture_formats.formats.push_back(make_format(48000U, 1U));
    AudioHardwareLevel level{};
    level.unit = AudioLevelUnit::decibels;
    level.minimum = -30.0;
    level.maximum = 12.0;
    level.step = 1.5;
    level.current = 0.0;
    snapshot.capture_level = level;
    view.open_draft(snapshot);
    if (capture_enabled->isHidden() || capture_spin->isHidden() || capture_spin->minimum() != -30.0 || capture_spin->maximum() != 12.0)
    {
        return fail("A genuine hardware level control was hidden or lost its range.");
    }
    if (!playback_enabled->isHidden() || !note->isVisibleTo(&view))
    {
        return fail("The unsupported playback pair resurfaced or dropped the note.");
    }

    // A stored playback level with readback unavailable stays VISIBLE,
    // checked and read-only, and Apply submits it unchanged - never erased.
    auto preserved = snapshot;
    preserved.playback_devices.push_back(make_device("out-1", "Line out", AudioDirection::playback, true));
    preserved.settings.playback = AudioEndpointSelection{preserved.playback_devices.front().id, make_format(48000U, 2U)};
    preserved.playback_formats.device = preserved.playback_devices.front().id;
    preserved.playback_formats.phase = AudioFormatQueryPhase::ready;
    preserved.playback_formats.formats.push_back(make_format(48000U, 2U));
    preserved.settings.playback_level = AudioLevelSetting{AudioLevelUnit::decibels, -6.0};
    view.open_draft(preserved);
    if (playback_enabled->isHidden() || !playback_enabled->isChecked() || playback_enabled->isEnabled() || playback_spin->value() != -6.0)
    {
        return fail("A stored level without readback was hidden, unchecked or editable.");
    }
    if (note->isVisibleTo(&view))
    {
        return fail("The Audio note stayed once every visible pair was real or stored.");
    }
    apply->click();
    if (commands.applied.size() != 1U || !commands.applied.back().draft.playback_level || commands.applied.back().draft.playback_level->value != -6.0 ||
        commands.applied.back().draft.capture_level.has_value())
    {
        return fail("Apply did not preserve the stored level exactly, untouched.");
    }

    // A newly selected, not-yet-applied device cannot say whether it supports
    // a hardware level: the pair stays visible and explains unknown.
    auto two_devices = snapshot;
    two_devices.capture_devices.push_back(make_device("hdmi-0", "HDMI capture", AudioDirection::capture));
    view.open_draft(two_devices);
    capture_device->setCurrentIndex(2);
    if (capture_enabled->isHidden() || capture_enabled->isEnabled() || capture_enabled->toolTip().isEmpty())
    {
        return fail("An unknown new device's level pair was hidden instead of explained.");
    }
    return 0;
}

int check_operator_route_loss()
{
    // The route's own source-delivery losses render beside the ALE receive
    // route controls, separate from decoder/vote quality and the activity
    // table's dropped observations.
    std::array<QAction*, operator_action_count> actions{};
    OperatorWorkspace workspace(actions);
    const auto* loss = workspace.findChild<QLabel*>(QStringLiteral("operatorRouteLoss"));
    if (!loss)
    {
        return fail("The route loss line was not found by object name.");
    }
    OperatorSnapshot snapshot{};
    snapshot.ale_dropped_source_frames = 42U;
    snapshot.ale_source_gap_events = 7U;
    snapshot.dropped_observations = 999U;
    workspace.set_snapshot(snapshot);
    if (!loss->text().contains(QStringLiteral("42")) || !loss->text().contains(QStringLiteral("7")) ||
        loss->text().contains(QStringLiteral("999")))
    {
        return fail("The route loss counts were not rendered from their own fields.");
    }
    return 0;
}

// TEST-ONLY station presenter: records every admitted typed command and
// answers with a configurable result. No radio, device or transmit occurs.
struct RecordingStationCommands final : StationPanelCommands
{
    struct SoundArgs
    {
        std::uint64_t scope{};
        StationSounding kind{};
    };
    struct CallArgs
    {
        std::uint64_t scope{};
        std::string peer{};
        bool lqa{};
    };

    std::vector<std::string> calls{};
    std::vector<StationPlanDraft> plans{};
    std::vector<StationScanAction> scans{};
    std::vector<SoundArgs> sounds{};
    std::vector<CallArgs> call_args{};
    std::vector<std::uint64_t> unlink_scopes{};
    StationCommandResult next{ModuleStatus::ok, {}};

    StationCommandResult configure_channels(const StationPlanDraft& plan) override
    {
        calls.emplace_back("configure");
        plans.push_back(plan);
        return next;
    }
    StationCommandResult scan(StationScanAction action) override
    {
        calls.emplace_back("scan");
        scans.push_back(action);
        return next;
    }
    StationCommandResult set_transmit_enabled(bool enabled) override
    {
        calls.emplace_back(enabled ? "arm" : "disarm");
        return next;
    }
    StationCommandResult sound(std::uint64_t scope, StationSounding kind) override
    {
        calls.emplace_back("sound");
        sounds.push_back({scope, kind});
        return next;
    }
    StationCommandResult call(std::uint64_t scope, std::string_view peer, bool request_lqa) override
    {
        calls.emplace_back("call");
        call_args.push_back({scope, std::string{peer}, request_lqa});
        return next;
    }
    StationCommandResult unlink(std::uint64_t scope) override
    {
        calls.emplace_back("unlink");
        unlink_scopes.push_back(scope);
        return next;
    }

    struct AmdCall
    {
        std::uint64_t scope{};
        std::string peer{};
        std::string text{};
    };
    std::vector<AmdCall> amd_calls{};
    std::vector<AmdCall> linked_messages{};

    StationCommandResult send_message(std::uint64_t scope, std::string_view peer, std::string_view text) override
    {
        calls.emplace_back("send_message");
        linked_messages.push_back({scope, std::string{peer}, std::string{text}});
        return next;
    }

    StationCommandResult call_with_message(std::uint64_t scope, std::string_view peer, std::string_view text) override
    {
        calls.emplace_back("call_with_message");
        amd_calls.push_back({scope, std::string{peer}, std::string{text}});
        return next;
    }
};

void add_test_group(StationPlanDraft& plan)
{
    StationScanGroup group{.id = "test", .name = "TEST group", .channel_ids = {}};
    for (std::size_t i = 0U; i < plan.channels.size(); ++i)
    {
        auto& channel = plan.channels[i];
        if (channel.id.empty())
        {
            channel.id = "ch" + std::to_string(i + 1U);
        }
        group.channel_ids.push_back(channel.id);
    }
    plan.groups = {group};
    plan.selected_group_id = group.id;
}

int check_station_wiring()
{
    std::array<QAction*, operator_action_count> actions{};
    OperatorWorkspace workspace(actions);
    RecordingStationCommands commands{};
    workspace.set_station_commands(&commands);

    StationPanelSnapshot snapshot{};
    snapshot.command_scope = 77U;
    snapshot.transmit_armed = false;
    StationChannel ch1{};
    ch1.name = "CH1";
    ch1.frequency_hz = 5357000U;
    StationChannel ch2{};
    ch2.name = "CH2";
    ch2.frequency_hz = 7102000U;
    snapshot.plan.channels = {ch1, ch2};
    add_test_group(snapshot.plan);
    snapshot.plan.groups.front().channel_ids = {"ch2", "ch1"};
    snapshot.current_channel = 1U;
    snapshot.scan = StationScanPhase::scanning;
    snapshot.link = StationLinkPhase::idle;
    for (auto& state : snapshot.actions)
    {
        state = {true, {}};
    }
    snapshot.actions[static_cast<std::size_t>(StationAction::sound_twas)] = {false, "TX is disabled"};
    workspace.set_station_snapshot(snapshot);

    auto* link_line = workspace.findChild<QLabel*>(QStringLiteral("operatorLinkState"));
    auto* channels = workspace.findChild<QTableWidget*>(QStringLiteral("operatorChannels"));
    auto* scan_start = workspace.findChild<QToolButton*>(QStringLiteral("operatorScanStart"));
    auto* arm = workspace.findChild<QToolButton*>(QStringLiteral("operatorArmTransmit"));
    auto* disarm = workspace.findChild<QToolButton*>(QStringLiteral("operatorDisarmTransmit"));
    auto* twas = workspace.findChild<QToolButton*>(QStringLiteral("operatorSoundTwas"));
    auto* tis = workspace.findChild<QToolButton*>(QStringLiteral("operatorSoundTis"));
    auto* unlink = workspace.findChild<QToolButton*>(QStringLiteral("operatorUnlink"));
    auto* call_button = workspace.findChild<QToolButton*>(QStringLiteral("operatorStationCall"));
    auto* peer_edit = workspace.findChild<QLineEdit*>(QStringLiteral("operatorCallPeer"));
    auto* request_lqa = workspace.findChild<QCheckBox*>(QStringLiteral("operatorRequestLqa"));
    auto* peer_report = workspace.findChild<QLabel*>(QStringLiteral("operatorPeerReport"));
    if (!link_line || !channels || !scan_start || !arm || !disarm || !twas || !tis || !unlink || !call_button || !peer_edit || !request_lqa || !peer_report)
    {
        return fail("Station wiring widgets were not found by object name.");
    }
    // The lifecycle line and plan render from the copied snapshot alone.
    if (!link_line->text().contains(QStringLiteral("Scanning")) || !link_line->text().contains(QStringLiteral("on CH2")) ||
        !channels->isVisibleTo(&workspace) || channels->rowCount() != 2 || channels->item(0, 0)->text() != QStringLiteral("> CH2"))
    {
        return fail("The station snapshot did not render the scan and plan truthfully.");
    }
    auto* group_caption = workspace.findChild<QLabel*>(QStringLiteral("operatorChannelEntry"));
    auto empty_group = snapshot;
    empty_group.plan.groups.front().channel_ids.clear();
    workspace.set_station_snapshot(empty_group);
    if (channels->rowCount() != 0 || !group_caption->text().contains(QStringLiteral("TEST group")))
    {
        return fail("An empty selected group was confused with no selection.");
    }
    empty_group.plan.selected_group_id.clear();
    workspace.set_station_snapshot(empty_group);
    if (group_caption->text() != QStringLiteral("No network / scan group selected.") || !commands.calls.empty())
    {
        return fail("No selection invented a group or dispatched a command.");
    }
    workspace.set_station_snapshot(snapshot);
    // Availability gates each typed control; a snapshot reason is the tooltip.
    if (!scan_start->isEnabled() || twas->isEnabled() || twas->toolTip() != QStringLiteral("TX is disabled") || !tis->isEnabled())
    {
        return fail("Action availability did not gate the typed controls.");
    }
    // One transmit toggle at a time.
    if (!arm->isVisibleTo(&workspace) || disarm->isVisibleTo(&workspace))
    {
        return fail("The transmit toggle did not follow the disarmed state.");
    }
    scan_start->click();
    arm->click();
    if (commands.scans != std::vector<StationScanAction>{StationScanAction::start} || commands.calls != std::vector<std::string>{"scan", "arm"})
    {
        return fail("Scan start and arm did not reach the typed commands.");
    }

    if (arm->text() != QStringLiteral("Enable TX") || disarm->text() != QStringLiteral("Disable TX") || !arm->isVisibleTo(&workspace))
    {
        return fail("TX wording or acknowledged-only state was incorrect.");
    }
    const auto prior_calls = commands.calls.size();
    const auto prior_scans = commands.scans.size();
    auto stopped_permission = snapshot;
    stopped_permission.scan = StationScanPhase::stopped;
    stopped_permission.current_channel.reset();
    stopped_permission.command_scope = 0U;
    stopped_permission.actions[static_cast<std::size_t>(StationAction::call)] = {false, "No ready channel"};
    workspace.set_station_snapshot(stopped_permission);
    arm->click();
    if (commands.calls.size() != prior_calls + 1U || commands.calls.back() != "arm" || commands.scans.size() != prior_scans || call_button->isEnabled())
    {
        return fail("Global TX incorrectly required a channel or dispatched a scan operation.");
    }
    auto enabled_scanning = snapshot;
    enabled_scanning.transmit_armed = true;
    enabled_scanning.command_scope = 0U; // permission does not acquire a channel scope
    workspace.set_station_snapshot(enabled_scanning);
    disarm->click();
    if (commands.calls.size() != prior_calls + 2U || commands.calls.back() != "disarm" || commands.scans.size() != prior_scans || !disarm->isVisibleTo(&workspace))
    {
        return fail("Disable TX changed scan intent or optimistically changed the acknowledged permission.");
    }
    auto cleanup_pending = stopped_permission;
    cleanup_pending.transmit_cleanup_pending = true;
    cleanup_pending.link = StationLinkPhase::retiring;
    cleanup_pending.detail = "Transmit cleanup failed; Disable TX retries cleanup.";
    workspace.set_station_snapshot(cleanup_pending);
    if (!disarm->isVisibleTo(&workspace) || !disarm->isEnabled() || !arm->isVisibleTo(&workspace))
    {
        return fail("Pending TX cleanup hid the checked Disable TX retry while permission was off.");
    }
    disarm->click();
    arm->click();
    if (commands.calls.size() != prior_calls + 4U || commands.calls.back() != "arm" ||
        commands.calls[commands.calls.size() - 2U] != "disarm" || commands.scans.size() != prior_scans ||
        !disarm->isVisibleTo(&workspace) || call_button->isEnabled())
    {
        return fail("Cleanup retry changed scan intent or Enable TX optimistically cleared pending cleanup.");
    }
    workspace.set_station_snapshot(snapshot);

    // Linked with a peer report: fields render with availability; Unlink and
    // the directed-LQA Call dispatch with the snapshot's scope.
    auto linked = snapshot;
    linked.command_scope = 78U;
    linked.link = StationLinkPhase::linked;
    linked.peer = "K7ABC";
    linked.transmit_armed = true;
    StationPeerLqa lqa{};
    lqa.ber_code = 12U;
    lqa.multipath_ms = 3U;
    linked.peer_lqa = lqa;
    workspace.set_station_snapshot(linked);
    if (!link_line->text().contains(QStringLiteral("LINKED to K7ABC")) || !link_line->text().contains(QStringLiteral("TX enabled")) ||
        !unlink->isVisibleTo(&workspace) || arm->isVisibleTo(&workspace) || !disarm->isVisibleTo(&workspace))
    {
        return fail("The linked snapshot did not render the lifecycle and toggles.");
    }
    if (!peer_report->text().contains(QStringLiteral("BER code: 12")) || !peer_report->text().contains(QStringLiteral("SINAD: not reported")) ||
        !peer_report->text().contains(QStringLiteral("Multipath: 3 ms")))
    {
        return fail("The peer LQA fields were not rendered with their availability.");
    }
    peer_edit->setText(QStringLiteral("AB1CD"));
    call_button->click();
    unlink->click();
    const auto twas_disabled_clicks = commands.sounds.size();
    twas->click(); // disabled: must not dispatch
    if (commands.call_args.size() != 1U || commands.call_args.back().scope != 78U || commands.call_args.back().peer != "AB1CD" ||
        !commands.call_args.back().lqa || commands.unlink_scopes != std::vector<std::uint64_t>{78U} || commands.sounds.size() != twas_disabled_clicks)
    {
        return fail("Call/unlink did not carry the snapshot scope, or a disabled control dispatched.");
    }
    tis->click();
    if (commands.sounds.size() != 1U || commands.sounds.back().kind != StationSounding::tis || commands.sounds.back().scope != 78U)
    {
        return fail("Sound TIS did not reach the typed command with the scope.");
    }
    if (workspace.findChild<QToolButton*>(QStringLiteral("operatorTuneAntenna")) ||
        workspace.findChild<QToolButton*>(QStringLiteral("operatorStopTuning")))
    {
        return fail("Manual antenna tuning controls remain on the ALE page.");
    }
    return 0;
}

int check_plan_editor()
{
    RecordingStationCommands commands{};
    AlePlanView view(commands);
    StationPlanDraft plan{};
    StationChannel ch{};
    ch.name = "CH1";
    ch.frequency_hz = 5357001U;
    plan.channels.push_back(ch);
    add_test_group(plan);
    view.open_plan(plan, {true, {}});

    auto* table = view.findChild<QTableWidget*>(QStringLiteral("alePlanTable"));
    auto* add = view.findChild<QPushButton*>(QStringLiteral("alePlanAddRow"));
    auto* apply = view.findChild<QPushButton*>(QStringLiteral("alePlanApply"));
    auto* dwell = view.findChild<QSpinBox*>(QStringLiteral("alePlanDwell"));
    auto* feedback = view.findChild<QLabel*>(QStringLiteral("alePlanFeedback"));
    if (!table || !add || !apply || !dwell || !feedback)
    {
        return fail("Plan editor widgets were not found by object name.");
    }
    if (table->rowCount() != 1 || dwell->value() != 1200 || !apply->isEnabled() ||
        table->horizontalHeaderItem(1)->text() != QStringLiteral("Frequency (MHz)") ||
        table->item(0, 1)->text() != QStringLiteral("5.357001"))
    {
        return fail("The opened plan was not rendered.");
    }
    auto* park = view.findChild<QCheckBox*>(QStringLiteral("alePlanParkVfoB"));
    auto* park_frequency = view.findChild<QLineEdit*>(QStringLiteral("alePlanParkFrequency"));
    if (!park || !park_frequency || park->isChecked() || park_frequency->isEnabled() ||
        view.findChild<QComboBox*>(QStringLiteral("alePlanTunerPolicy")) || view.findChild<QSpinBox*>(QStringLiteral("alePlanTuneHold")))
    {
        return fail("ALE B park defaults changed or obsolete tuner controls remain.");
    }
    // An incomplete row blocks Apply locally with the reason; nothing is sent.
    add->click();
    apply->click();
    if (!commands.calls.empty() || !feedback->text().contains(QStringLiteral("enter MHz")))
    {
        return fail("An incomplete row reached the host.");
    }
    table->item(1, 0)->setText(QStringLiteral("CH2"));
    for (const auto* invalid : {"7.1020001", "7,102", "7.102 MHz", "7e0", "18446744073709.551616"})
    {
        table->item(1, 1)->setText(QString::fromLatin1(invalid));
        apply->click();
        if (!commands.calls.empty() || !feedback->text().contains(QStringLiteral("enter MHz")))
        {
            return fail("Malformed or inexact MHz reached the host.");
        }
    }
    table->item(1, 1)->setText(QStringLiteral("7.102"));
    table->item(1, 3)->setCheckState(Qt::Checked);
    add->click();
    table->item(2, 0)->setText(QStringLiteral("CH3"));
    table->item(2, 1)->setText(QStringLiteral("10.1455"));
    park->setChecked(true);
    park_frequency->setText(QStringLiteral("7.1020001"));
    apply->click();
    if (!commands.calls.empty() || !feedback->text().contains(QStringLiteral("B park")))
    {
        return fail("An inexact B park frequency reached the host.");
    }
    park_frequency->setText(QStringLiteral("7.102001"));
    dwell->setValue(1500);
    apply->click();
    // configure_channels and NOTHING else: no transmit, no scan on Apply.
    if (commands.calls != std::vector<std::string>{"configure"} || commands.plans.size() != 1U)
    {
        return fail("Apply sent something other than configure_channels.");
    }
    const auto& sent = commands.plans.back();
    if (sent.parked_vfo_b_hz != 7102001U ||
        sent.channels.size() != 3U || sent.groups.front().dwell_ms != 1500U || sent.channels[0].name != "CH1" || sent.channels[0].frequency_hz != 5357001U ||
        sent.groups.front().channel_ids != std::vector<std::string>{"ch1", "ch2", "ch3"} || sent.channels[0].transmit_allowed || sent.channels[1].name != "CH2" ||
        sent.channels[1].frequency_hz != 7102000U || !sent.channels[1].transmit_allowed || sent.channels[2].frequency_hz != 10145500U)
    {
        return fail("The applied plan did not carry the exact edited rows.");
    }
    if (!feedback->text().contains(QStringLiteral("submitted")))
    {
        return fail("Plan admission was not reported as submitted.");
    }
    // F05 scan order: Move up / Move down move the WHOLE row - raw unsaved
    // text, a temporarily invalid frequency and both check states - settle an
    // open cell editor first, follow the channel with the selection, disable
    // at the boundaries and with no selection, and never dispatch a station
    // command; only Apply submits, and Cancel restores the ORIGINAL order.
    auto* move_up = view.findChild<QPushButton*>(QStringLiteral("alePlanMoveUp"));
    auto* move_down = view.findChild<QPushButton*>(QStringLiteral("alePlanMoveDown"));
    auto* cancel = view.findChild<QPushButton*>(QStringLiteral("alePlanCancel"));
    if (!move_up || !move_down || !cancel)
    {
        return fail("The move buttons were not found by object name.");
    }
    StationPlanDraft ordered{};
    StationChannel alpha{};
    alpha.name = "ALPHA";
    alpha.frequency_hz = 5357000U;
    alpha.id = "alpha";
    StationChannel bravo{};
    bravo.name = "BRAVO";
    bravo.frequency_hz = 7102000U;
    bravo.id = "bravo";
    bravo.transmit_allowed = true;
    StationChannel charlie{};
    charlie.id = "charlie";
    charlie.name = "CHARLIE";
    charlie.frequency_hz = 14109000U;
    ordered.channels = {alpha, bravo, charlie};
    add_test_group(ordered);
    view.open_plan(ordered, {true, {}});
    const auto dispatched_before_moves = commands.calls.size();
    if (move_up->isEnabled() || move_down->isEnabled())
    {
        return fail("Move buttons were enabled with no selection.");
    }
    table->setCurrentCell(0, 0);
    if (move_up->isEnabled() || !move_down->isEnabled())
    {
        return fail("The top row did not disable Move up only.");
    }
    // BRAVO gets raw unsaved edits: an invalid frequency, a ticked Scan, and
    // an OPEN name editor with typed text that must settle into the move.
    table->item(1, 1)->setText(QStringLiteral("not-a-number"));
    table->item(1, 2)->setCheckState(Qt::Checked);
    table->setCurrentCell(1, 0);
    table->editItem(table->item(1, 0));
    const auto editors = table->viewport()->findChildren<QLineEdit*>();
    if (editors.isEmpty())
    {
        return fail("The open cell editor was not created for the settle case.");
    }
    editors.front()->setText(QStringLiteral("BRAVO-9"));
    move_up->click();
    if (table->item(0, 0)->text() != QStringLiteral("BRAVO-9") || table->item(0, 1)->text() != QStringLiteral("not-a-number") ||
        table->item(0, 2)->checkState() != Qt::Checked || table->item(0, 3)->checkState() != Qt::Checked ||
        table->item(1, 0)->text() != QStringLiteral("ALPHA") || table->item(1, 2)->checkState() != Qt::Checked)
    {
        return fail("Move up did not carry all four cells with the settled editor text.");
    }
    if (table->currentRow() != 0 || move_up->isEnabled() || !move_down->isEnabled())
    {
        return fail("The selection did not follow the moved channel to the top.");
    }
    move_down->click();
    move_down->click();
    if (table->item(2, 0)->text() != QStringLiteral("BRAVO-9") || table->currentRow() != 2 || move_down->isEnabled() || !move_up->isEnabled())
    {
        return fail("Move down did not reach the bottom with the boundary disabled.");
    }
    if (commands.calls.size() != dispatched_before_moves)
    {
        return fail("A move dispatched a station command.");
    }
    // Apply submits the chosen order through the ONE existing configure
    // command, once the raw invalid frequency is corrected.
    table->item(2, 1)->setText(QStringLiteral("7.102"));
    apply->click();
    if (commands.plans.size() != 2U || commands.calls.size() != dispatched_before_moves + 1U)
    {
        return fail("Apply after moves did not submit exactly once.");
    }
    const auto reordered = commands.plans.back();
    if (reordered.channels.size() != 3U || reordered.channels[0].name != "ALPHA" || reordered.channels[1].name != "BRAVO-9" ||
        reordered.channels[2].name != "CHARLIE" || !reordered.channels[1].transmit_allowed ||
        reordered.groups.front().channel_ids != std::vector<std::string>{"alpha", "charlie", "bravo"} || reordered.groups.front().dwell_ms != 1200U)
    {
        return fail("The applied plan did not carry the chosen scan order.");
    }
    // Cancel restores the ORIGINAL opened order and contents.
    cancel->click();
    if (table->rowCount() != 3 || table->item(0, 0)->text() != QStringLiteral("ALPHA") || table->item(1, 0)->text() != QStringLiteral("BRAVO") ||
        table->item(1, 1)->text() != QStringLiteral("7.102000") || table->item(1, 2)->checkState() != Qt::Checked ||
        table->item(2, 0)->text() != QStringLiteral("CHARLIE"))
    {
        return fail("Cancel did not restore the original order.");
    }

    auto* persistence = view.findChild<QLabel*>(QStringLiteral("alePlanPersistence"));
    if (!persistence)
    {
        return fail("The plan persistence feedback was not mounted.");
    }
    table->item(1, 0)->setText(QStringLiteral("Unsaved draft"));
    view.update_persistence(reordered, {StationPlanPhase::pending, "Saving channel plan..."});
    view.update_persistence(reordered, {StationPlanPhase::saved, "Channel plan saved."});
    if (table->item(1, 0)->text() != QStringLiteral("Unsaved draft") ||
        persistence->text() != QStringLiteral("Channel plan saved."))
    {
        return fail("Plan confirmation did not appear or reset an edit.");
    }
    cancel->click();
    if (table->item(1, 0)->text() != QStringLiteral("CHARLIE"))
    {
        return fail("Cancel did not use the most recently confirmed saved plan.");
    }
    table->item(1, 0)->setText(QStringLiteral("Retry draft"));
    view.update_persistence(reordered, {StationPlanPhase::failed, "The plan could not be saved."});
    if (table->item(1, 0)->text() != QStringLiteral("Retry draft") ||
        persistence->text() != QStringLiteral("The plan could not be saved."))
    {
        return fail("Plan save failure did not remain visible beside the draft.");
    }

    // A local refusal must suppress old successful save text on every
    // snapshot; a worker rejection preserves the parked draft until Cancel.
    view.open_plan(ordered, {true, {}});
    view.update_persistence(ordered, {StationPlanPhase::failed, "The saved channel plan could not be loaded. The saved file is preserved."});
    if (persistence->text() != QStringLiteral("The saved channel plan could not be loaded. The saved file is preserved."))
    {
        return fail("An initial load failure was incorrectly described as a failed Apply.");
    }
    view.update_persistence(ordered, {StationPlanPhase::saved, "Channel plan saved."});
    const auto before_park_error = commands.calls.size();
    park->setChecked(true);
    park_frequency->setText(QStringLiteral("18.1060001"));
    apply->click();
    for (unsigned refresh = 0U; refresh < 2U; ++refresh)
    {
        view.update_persistence(ordered, {StationPlanPhase::saved, "Channel plan saved."});
        if (commands.calls.size() != before_park_error || !persistence->isHidden() ||
            !feedback->text().startsWith(QStringLiteral("Plan not saved:")) ||
            !park->isChecked() || park_frequency->text() != QStringLiteral("18.1060001"))
        {
            return fail("An old saved snapshot obscured a local park error or discarded its draft.");
        }
    }
    park_frequency->setText(QStringLiteral("18.106"));
    apply->click();
    if (!persistence->isHidden() || !feedback->text().contains(QStringLiteral("submitted")))
    {
        return fail("Submitting a corrected park draft left the previous saved result visible.");
    }
    view.update_persistence(ordered, {StationPlanPhase::pending, "Saving channel plan..."});
    for (unsigned refresh = 0U; refresh < 2U; ++refresh)
    {
        view.update_persistence(ordered, {StationPlanPhase::failed, "VFO B park frequency must differ from the active scan group."});
        if (persistence->isHidden() || !persistence->text().startsWith(QStringLiteral("Plan not saved:")) ||
            !persistence->text().contains(QStringLiteral("Previous saved plan unchanged.")) || !feedback->isHidden() ||
            !park->isChecked() || park_frequency->text() != QStringLiteral("18.106"))
        {
            return fail("A refused save did not retain the parked draft with explicit failure feedback.");
        }
    }
    cancel->click();
    if (park->isChecked() || !park_frequency->text().isEmpty())
    {
        return fail("Cancel after a refused park save did not restore the last confirmed plan.");
    }

    // Group switches keep raw shared edits plus each independent ordered
    // membership, dwell and permission draft; only Apply sends anything.
    auto grouped = ordered;
    grouped.groups.front().channel_ids = {"alpha", "bravo"};
    grouped.groups.push_back({.id = "other", .name = "Other", .channel_ids = {"charlie", "alpha"}, .dwell_ms = 80U});
    view.open_plan(grouped, {true, {}});
    auto* group = view.findChild<QComboBox*>(QStringLiteral("alePlanGroup"));
    auto* group_tx = view.findChild<QCheckBox*>(QStringLiteral("alePlanGroupTx"));
    auto* group_sound = view.findChild<QCheckBox*>(QStringLiteral("alePlanGroupSounding"));
    const auto before_groups = commands.calls.size();
    park->setChecked(true);
    park_frequency->setText(QStringLiteral("raw park draft"));
    table->item(0, 1)->setText(QStringLiteral("unfinished"));
    table->setCurrentCell(0, 0);
    table->editItem(table->item(0, 0));
    QLineEdit* active_name_editor{};
    for (auto* editor : table->viewport()->findChildren<QLineEdit*>())
    {
        if (!editor->isHidden())
        {
            active_name_editor = editor;
        }
    }
    if (!active_name_editor)
    {
        return fail("The group-switch fixture did not open the name editor.");
    }
    active_name_editor->setText(QStringLiteral("Shared alpha"));
    dwell->setValue(1600);
    group_tx->setChecked(true);
    group_sound->setChecked(true);
    group->setCurrentIndex(group->findData(QStringLiteral("other")));
    if (!park->isChecked() || park_frequency->text() != QStringLiteral("raw park draft") ||
        table->item(1, 0)->text() != QStringLiteral("Shared alpha") || table->item(1, 1)->text() != QStringLiteral("unfinished") ||
        dwell->value() != 80 || group_tx->isChecked() || group_sound->isChecked())
    {
        return fail("Switching groups lost a raw shared edit or mixed group policies.");
    }
    table->setCurrentCell(1, 0);
    move_up->click();
    table->item(0, 1)->setText(QStringLiteral("5.357001"));
    group->setCurrentIndex(group->findData(QStringLiteral("test")));
    if (table->item(0, 0)->text() != QStringLiteral("Shared alpha") || dwell->value() != 1600 || !group_tx->isChecked() || !group_sound->isChecked() ||
        commands.calls.size() != before_groups)
    {
        return fail("Group selection changed the operating plan or lost this group's draft.");
    }
    park_frequency->setText(QStringLiteral("10.145501"));
    view.set_configure_state({false, "The station is busy."});
    if (park->isEnabled() || park_frequency->isEnabled() ||
        park_frequency->text() != QStringLiteral("10.145501"))
    {
        return fail("Busy station options stayed editable or lost the draft.");
    }
    view.set_configure_state({true, {}});
    apply->click();
    const auto combined = commands.plans.back();
    if (combined.parked_vfo_b_hz != 10145501U ||
        combined.channels.size() != 3U || combined.channels.front().name != "Shared alpha" || combined.channels.front().frequency_hz != 5357001U ||
        combined.groups[0].channel_ids != std::vector<std::string>{"alpha", "bravo"} || combined.groups[1].channel_ids != std::vector<std::string>{"alpha", "charlie"} ||
        combined.groups[0].dwell_ms != 1600U || combined.groups[1].dwell_ms != 80U || !combined.groups[0].transmit_allowed || combined.groups[1].transmit_allowed)
    {
        return fail("Apply did not preserve independent groups and one shared catalog.");
    }
    cancel->click();
    group->setCurrentIndex(group->findData(QStringLiteral("other")));
    if (park->isChecked() || !park_frequency->text().isEmpty() ||
        table->item(0, 0)->text() != QStringLiteral("CHARLIE") || table->item(1, 0)->text() != QStringLiteral("ALPHA"))
    {
        return fail("Cancel did not restore the whole opened configuration.");
    }
    // Removing membership leaves the shared channel; Delete channel removes
    // every reference. Group CRUD is likewise draft-only and reversible.
    table->item(1, 2)->setCheckState(Qt::Unchecked);
    apply->click();
    if (commands.plans.back().channels.size() != 3U || commands.plans.back().groups[0].channel_ids.size() != 2U ||
        commands.plans.back().groups[1].channel_ids != std::vector<std::string>{"charlie"})
    {
        return fail("Unchecking Scan deleted the shared channel or another membership.");
    }
    table->setCurrentCell(1, 0);
    view.findChild<QPushButton*>(QStringLiteral("alePlanRemoveRow"))->click();
    apply->click();
    if (commands.plans.back().channels.size() != 2U || commands.plans.back().groups[0].channel_ids != std::vector<std::string>{"bravo"})
    {
        return fail("Global channel deletion retained a dangling group reference.");
    }
    const auto enter_group_name = [](const QString& name)
    {
        QTimer::singleShot(0, [name]
        {
            if (auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget()))
            {
                prompt->setTextValue(name);
                prompt->accept();
            }
        });
    };
    const auto before_group_crud = commands.calls.size();
    enter_group_name(QStringLiteral("New network"));
    view.findChild<QPushButton*>(QStringLiteral("alePlanAddGroup"))->click();
    const auto created_id = group->currentData();
    if (group_tx->isChecked() || group_sound->isChecked() || dwell->value() != 1200)
    {
        return fail("A new group's label inferred TX or sounding permission.");
    }
    enter_group_name(QStringLiteral("Renamed network"));
    view.findChild<QPushButton*>(QStringLiteral("alePlanRenameGroup"))->click();
    if (group->currentData() != created_id || group->currentText() != QStringLiteral("Renamed network"))
    {
        return fail("Renaming a group changed its stable identity.");
    }
    view.findChild<QPushButton*>(QStringLiteral("alePlanRemoveGroup"))->click();
    if (group->currentData().toString() != QString{} || commands.calls.size() != before_group_crud)
    {
        return fail("Removing a group selected an operating replacement or sent a command.");
    }
    cancel->click();
    add->click();
    table->item(2, 1)->setText(QStringLiteral("18.1"));
    if (table->item(2, 0)->text() != QStringLiteral("18.1 MHz"))
    {
        return fail("A frequency-only new channel did not get a useful default name.");
    }

    // The capacity is stated, never silently truncated.
    StationPlanDraft full{};
    full.channels.assign(station_channel_capacity, ch);
    add_test_group(full);
    view.open_plan(full, {true, {}});
    add->click();
    if (table->rowCount() != static_cast<int>(station_channel_capacity) || !feedback->text().contains(QStringLiteral("32")))
    {
        return fail("The 32-row capacity was not enforced with its reason.");
    }
    // Unbound commands leave the editor display-only with the reason shown.
    AlePlanView unbound{};
    unbound.open_plan(plan, {true, {}});
    auto* unbound_apply = unbound.findChild<QPushButton*>(QStringLiteral("alePlanApply"));
    auto* unbound_reason = unbound.findChild<QLabel*>(QStringLiteral("alePlanApplyReason"));
    if (unbound_apply->isEnabled() || !unbound_reason->text().contains(QStringLiteral("not bound")))
    {
        return fail("An unbound plan editor stayed operable.");
    }
    return 0;
}

// PREVIEW/TEST DATA ONLY: labelled widget grabs for layout inspection at
// compact and normal desktop sizes. Nothing here is physical or live
// evidence; every value is marked test data.
int write_preview_grabs(const QString& directory)
{
    // Harness-only readable text: the offscreen platform on this box finds
    // no system font (glyphs render as boxes), so the grabs load Windows'
    // own Segoe UI for this process alone; production fonts are untouched.
    const auto font_id = QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    if (font_id >= 0)
    {
        const auto families = QFontDatabase::applicationFontFamilies(font_id);
        if (!families.isEmpty())
        {
            QApplication::setFont(QFont(families.front(), 9));
        }
    }

    auto dark = QApplication::palette();
    dark.setColor(QPalette::Window, QColor{32, 32, 32});
    dark.setColor(QPalette::Base, QColor{32, 32, 32});
    dark.setColor(QPalette::WindowText, Qt::white);
    dark.setColor(QPalette::Text, Qt::white);
    QApplication::setPalette(dark);

    // Actual named actions, so the legacy strip renders honest labels in the
    // grabs instead of empty buttons (the window owns these in the real app).
    const std::array<const char*, operator_action_count> action_labels{
        "Open replay...", "Pause replay", "Stop replay", "Settings...", "Scan",
        "Sound", "Monitor audio", "Call", "Send message", "Enable ALE receive"};
    std::array<QAction*, operator_action_count> actions{};
    for (std::size_t i = 0U; i < operator_action_count; ++i)
    {
        actions[i] = new QAction(QString::fromLatin1(action_labels[i]), QApplication::instance());
    }
    OperatorWorkspace workspace(actions);
    RecordingStationCommands commands{};
    workspace.set_station_commands(&commands);

    StationPanelSnapshot snapshot{};
    snapshot.command_scope = 1U;
    for (auto& state : snapshot.actions)
    {
        state = {true, {}};
    }
    for (int i = 0; i < 6; ++i)
    {
        StationChannel channel{};
        channel.name = "TEST CH" + std::to_string(i + 1);
        channel.frequency_hz = 5000000U + static_cast<std::uint64_t>(i) * 351000U;
        channel.transmit_allowed = i == 2;
        snapshot.plan.channels.push_back(channel);
    }
    add_test_group(snapshot.plan);
    snapshot.plan.groups.front().channel_ids = {"ch1", "ch3", "ch5"};
    snapshot.current_channel = 2U;
    snapshot.plan.parked_vfo_b_hz = 7102001U;
    snapshot.scan = StationScanPhase::scanning;
    snapshot.link = StationLinkPhase::linked;
    snapshot.peer = "TESTPEER";
    snapshot.transmit_armed = true;
    StationPeerLqa lqa{};
    lqa.ber_code = 9U;
    lqa.sinad_db = 21U;
    snapshot.peer_lqa = lqa;
    snapshot.detail = "preview/test data";
    workspace.set_station_snapshot(snapshot);

    // ST08B composer + history, labelled test data: a drafted message and
    // heard traffic carrying typed AMD commands for the Received messages
    // tab (the frozen action is available in the snapshot above).
    OperatorSnapshot preview_activity{};
    preview_activity.input_name = "preview/test data";
    AleRxObservation heard{};
    heard.sequence = 1U;
    std::snprintf(heard.origin_address.data(), heard.origin_address.size(), "TESTPEER");
    std::snprintf(heard.destination_address.data(), heard.destination_address.size(), "TESTOWN");
    modem_app::AleReceivedFrameDetails heard_frame{};
    heard_frame.origin_complete = true;
    heard_frame.destination_complete = true;
    heard_frame.commands[0].kind = modem_app::AleCommandKind::amd;
    heard_frame.commands[0].valid = true;
    std::snprintf(heard_frame.commands[0].text.data(), heard_frame.commands[0].text.size(), "QTH GRID DN06 PWR 100W");
    heard_frame.command_count = 1U;
    heard.frame = heard_frame;
    preview_activity.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(std::vector{heard});
    workspace.set_snapshot(preview_activity);
    if (auto* peer_edit = workspace.findChild<QLineEdit*>(QStringLiteral("operatorCallPeer")))
    {
        peer_edit->setText(QStringLiteral("TESTPEER"));
    }
    if (auto* lqa_tick = workspace.findChild<QCheckBox*>(QStringLiteral("operatorRequestLqa")))
    {
        lqa_tick->setChecked(false);
    }
    if (auto* message_edit = workspace.findChild<QLineEdit*>(QStringLiteral("operatorMessageEdit")))
    {
        message_edit->setText(QStringLiteral("TEST DATA MSG 1/90 SET"));
    }

    AlePlanView plan_view(commands);
    plan_view.open_plan(snapshot.plan, {true, {}});

    struct Size
    {
        int width;
        int height;
        const char* tag;
    };
    for (const auto& size : {Size{1366, 700, "1366x768"}, Size{1920, 1000, "1920x1080"}})
    {
        workspace.resize(size.width, size.height);
        if (!workspace.grab().save(directory + QStringLiteral("/preview-testdata-operator-") + QLatin1String(size.tag) + QStringLiteral(".png")))
        {
            return fail("Could not save the operator preview grab.");
        }
        plan_view.resize(size.width > 1500 ? 1000 : 720, size.width > 1500 ? 680 : 520);
        if (!plan_view.grab().save(directory + QStringLiteral("/preview-testdata-plan-editor-") + QLatin1String(size.tag) + QStringLiteral(".png")))
        {
            return fail("Could not save the plan editor preview grab.");
        }
    }
    // One extra compact grab with the Received messages tab fronted, the
    // detail pane scrolled to it, and the test message selected so the
    // plain-text viewer and meta line are in frame.
    if (auto* message_history = workspace.findChild<QWidget*>(QStringLiteral("operatorMessageHistory")))
    {
        if (auto* tabs = qobject_cast<QTabWidget*>(message_history->parentWidget()->parentWidget()))
        {
            tabs->setCurrentWidget(message_history);
        }
        if (auto* received_list = workspace.findChild<QListWidget*>(QStringLiteral("receivedList")))
        {
            received_list->setCurrentRow(0);
        }
        workspace.resize(1366, 700);
        static_cast<void>(workspace.grab()); // realize the layout so the scroll range is real
        for (auto* parent = message_history->parentWidget(); parent != nullptr; parent = parent->parentWidget())
        {
            if (auto* scroll = qobject_cast<QScrollArea*>(parent))
            {
                scroll->ensureWidgetVisible(message_history, 0, 0);
                break;
            }
        }
        if (!workspace.grab().save(directory + QStringLiteral("/preview-testdata-operator-messages-1366x768.png")))
        {
            return fail("Could not save the message history preview grab.");
        }
    }

    // Settings dialog pages (ALE plan + Radio), labelled test data only.
    const auto apply_station = [](const StationDraft&) { return SettingsResult{true, {}}; };
    RadioPanelCommands radio{};
    radio.apply_setup = [](const RadioSetupDraft&) { return SettingsResult{true, {}}; };
    RecordingStationCommands station_commands{};
    StationSettingsDialog dialog(apply_station, nullptr, nullptr, &station_commands, radio);
    RadioModelChoice model{};
    model.id = "preview-test";
    model.name = "TEST RADIO (preview data)";
    model.tuner_control = true;
    model.baud_rates = {19200U};
    model.framings = {SerialFraming::n81};
    model.flow_controls = {SerialFlowControl::none};
    model.ptt_methods = {PttMethod::cat};
    dialog.set_radio_models({model});
    dialog.set_radio_ports({"COM7"});
    dialog.open_station_plan(snapshot.plan, {true, {}});
    RadioSetupDraft preview_setup{};
    preview_setup.model_id = "preview-test";
    preview_setup.device = "COM7";
    preview_setup.tuner_control = true;
    dialog.open_radio_draft(preview_setup, {true, {}});
    // Pages change through the ACTUAL navigation, as a user would: the
    // selected nav row matches the grabbed page, and the dialog's own
    // page-dependent chrome (global station Apply only on the ALE station
    // page, Cancel vs Close) renders honestly.
    auto* navigation = dialog.findChild<QTreeWidget*>(QStringLiteral("stationSettingsNavigation"));
    if (navigation == nullptr)
    {
        return fail("The settings navigation was not found for the preview grabs.");
    }
    dialog.resize(900, 640);
    navigation->setCurrentItem(navigation->topLevelItem(2)); // ALE channel plan
    if (!dialog.grab().save(directory + QStringLiteral("/preview-testdata-settings-plan-900x640.png")))
    {
        return fail("Could not save the settings plan page grab.");
    }
    dialog.resize(580, 420);
    static_cast<void>(dialog.grab());
    auto* plan_page = dialog.findChild<QWidget*>(QStringLiteral("alePlanPage"));
    auto* plan_scroll = plan_page->findChild<QScrollArea*>(QStringLiteral("settingsPageScroll"));
    for (const bool bottom : {false, true})
    {
        plan_scroll->verticalScrollBar()->setValue(bottom ? plan_scroll->verticalScrollBar()->maximum() : 0);
        if (!dialog.grab().save(directory + (bottom ? QStringLiteral("/preview-settings-group-bottom-580x420.png") : QStringLiteral("/preview-settings-group-top-580x420.png"))))
        {
            return fail("Could not save compact group Settings preview.");
        }
    }
    plan_scroll->verticalScrollBar()->setValue(0);
    auto* group = dialog.findChild<QComboBox*>(QStringLiteral("alePlanGroup"));
    group->showPopup();
    static_cast<void>(group->view()->window()->grab().save(directory + QStringLiteral("/preview-group-popup-dark.png")));
    group->hidePopup();
    QTimer::singleShot(0, [&directory]
    {
        if (auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget()))
        {
            static_cast<void>(prompt->grab().save(directory + QStringLiteral("/preview-group-name-dark.png")));
            prompt->reject();
        }
    });
    dialog.findChild<QPushButton*>(QStringLiteral("alePlanAddGroup"))->click();
    dialog.resize(900, 640);
    navigation->setCurrentItem(navigation->topLevelItem(3)); // Radio
    if (!dialog.grab().save(directory + QStringLiteral("/preview-testdata-settings-radio-900x640.png")))
    {
        return fail("Could not save the settings radio page grab.");
    }
    dialog.resize(580, 420);
    static_cast<void>(dialog.grab());
    auto* radio_page = dialog.findChild<QWidget*>(QStringLiteral("radioSettingsPage"));
    auto* radio_scroll = radio_page->findChild<QScrollArea*>(QStringLiteral("settingsPageScroll"));
    radio_scroll->verticalScrollBar()->setValue(radio_scroll->verticalScrollBar()->maximum());
    if (!dialog.grab().save(directory + QStringLiteral("/preview-settings-radio-tuner-580x420.png")))
    {
        return fail("Could not save compact Radio tuner Settings preview.");
    }
    return 0;
}

// Every new interactive control must be reachable over the keyboard: it
// takes Tab focus somewhere in its widget's focus chain.
int check_keyboard_reachability()
{
    const auto reachable = [](QWidget& root, const char* object_name)
    {
        const auto* target = root.findChild<QWidget*>(QLatin1String(object_name));
        if (target == nullptr || !(target->focusPolicy() & Qt::TabFocus))
        {
            return false;
        }
        auto* walker = root.nextInFocusChain();
        while (walker != nullptr && walker != &root)
        {
            if (walker == target)
            {
                return true;
            }
            walker = walker->nextInFocusChain();
        }
        return false;
    };

    std::array<QAction*, operator_action_count> actions{};
    OperatorWorkspace workspace(actions);
    for (const auto* name : {"operatorScanStart", "operatorScanHold", "operatorScanResume", "operatorScanStop", "operatorArmTransmit", "operatorDisarmTransmit",
                             "operatorSoundTwas", "operatorSoundTis", "operatorUnlink", "operatorCallPeer", "operatorRequestLqa", "operatorStationCall"})
    {
        if (!reachable(workspace, name))
        {
            return fail("An operator strip/call control is not keyboard reachable.");
        }
    }
    RecordingStationCommands commands{};
    AlePlanView plan_view(commands);
    for (const auto* name : {"alePlanTable", "alePlanAddRow", "alePlanRemoveRow", "alePlanDwell", "alePlanApply", "alePlanCancel"})
    {
        if (!reachable(plan_view, name))
        {
            return fail("A plan editor control is not keyboard reachable.");
        }
    }
    return 0;
}

// The receive route's own blocked reason renders beside its control,
// independent of Scan prerequisites: an operator with streaming Audio and a
// missing callsign sees WHY receive is blocked, not only "add scan channels",
// and a valid identity shows receive available while Scan stays blocked.
int check_receive_readiness()
{
    std::array<QAction*, operator_action_count> actions{};
    OperatorWorkspace workspace(actions);
    RecordingStationCommands commands{};
    workspace.set_station_commands(&commands);

    auto* receive_readiness = workspace.findChild<QLabel*>(QStringLiteral("operatorReceiveReadiness"));
    auto* scan_readiness = workspace.findChild<QLabel*>(QStringLiteral("operatorStationReadiness"));
    if (!receive_readiness || !scan_readiness || receive_readiness->isVisibleTo(&workspace))
    {
        return fail("The receive readiness line was missing or invented a blocked reason.");
    }

    // Active audio, no channels, missing callsign: the typed receive reason
    // shows beside the receive controls, and the scan-plan reason stays on
    // the Scan readiness line - neither stands in for the other.
    StationPanelSnapshot station{};
    station.scan = StationScanPhase::stopped;
    station.actions[static_cast<std::size_t>(StationAction::scan_start)] = {false, "Connect the Radio and add scan channels."};
    workspace.set_station_snapshot(station);
    OperatorSnapshot blocked{};
    blocked.input_name = "USB Codec"; // audio is streaming
    blocked.actions[static_cast<std::size_t>(OperatorAction::route_ale)] = {false, "Set the station callsign to enable ALE receive."};
    workspace.set_snapshot(blocked);
    if (!receive_readiness->isVisibleTo(&workspace) || receive_readiness->text() != QStringLiteral("ALE receive: Set the station callsign to enable ALE receive."))
    {
        return fail("The blocked receive reason did not render beside the receive controls.");
    }
    if (receive_readiness->text().contains(QStringLiteral("channel")) || !scan_readiness->isVisibleTo(&workspace) || !scan_readiness->text().contains(QStringLiteral("scan channels")))
    {
        return fail("Receive readiness implied a scan plan, or displaced the Scan reason.");
    }

    // Identity set: receive is available and its line disappears, while Scan
    // stays honestly blocked on its own prerequisite.
    auto ready = blocked;
    ready.actions[static_cast<std::size_t>(OperatorAction::route_ale)] = {true, ""};
    workspace.set_snapshot(ready);
    if (receive_readiness->isVisibleTo(&workspace) || !scan_readiness->isVisibleTo(&workspace))
    {
        return fail("A valid identity did not clear the receive line or wrongly cleared Scan.");
    }
    return 0;
}

int check_peer_edit_and_typed_captions()
{
    std::array<QAction*, operator_action_count> actions{};
    OperatorWorkspace workspace(actions);
    RecordingStationCommands commands{};
    workspace.set_station_commands(&commands);

    OperatorSnapshot legacy{};
    legacy.input_name = "test input";
    AleRxObservation first{};
    first.sequence = 1U;
    std::snprintf(first.origin_address.data(), first.origin_address.size(), "AAA111");
    AleRxObservation second{};
    second.sequence = 2U;
    std::snprintf(second.origin_address.data(), second.origin_address.size(), "BBB222");
    legacy.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(std::vector{first, second});
    workspace.set_snapshot(legacy);

    auto* activity = workspace.findChild<QTableWidget*>(QStringLiteral("operatorActivity"));
    auto* peer_edit = workspace.findChild<QLineEdit*>(QStringLiteral("operatorCallPeer"));
    if (!activity || activity->rowCount() != 2 || !peer_edit)
    {
        return fail("The activity table or peer edit was not composed.");
    }
    // A true selection prefills the peer; a manual edit then SURVIVES a
    // snapshot refresh that keeps the same selection.
    activity->selectRow(0);
    const auto prefilled = peer_edit->text();
    if (prefilled.isEmpty())
    {
        return fail("Selecting a heard station did not aim the Call at it.");
    }
    peer_edit->setText(QStringLiteral("EDITED1"));
    workspace.set_snapshot(legacy);
    if (peer_edit->text() != QStringLiteral("EDITED1"))
    {
        return fail("A snapshot refresh rewrote the operator's manual peer edit.");
    }
    // Changing the selection is a true change and prefills again.
    activity->selectRow(1);
    const auto reprefilled = peer_edit->text();
    if (reprefilled == QStringLiteral("EDITED1") || reprefilled.isEmpty() || reprefilled == prefilled)
    {
        return fail("A true selection change did not re-aim the Call.");
    }

    // Typed station state replaces the legacy placeholders, and a later
    // legacy snapshot cannot reintroduce them.
    StationPanelSnapshot station{};
    station.command_scope = 5U;
    StationChannel channel{};
    channel.name = "CH1";
    channel.frequency_hz = 5357000U;
    station.plan.channels.push_back(channel);
    add_test_group(station.plan);
    station.link = StationLinkPhase::linked;
    station.peer = "K7ABC";
    station.transmit_armed = true;
    station.confirmed_frequency_hz = 5357000U;
    for (auto& state : station.actions)
    {
        state = {true, {}};
    }
    workspace.set_station_snapshot(station);
    const auto* exchange = workspace.findChild<QLabel*>(QStringLiteral("operatorExchangeState"));
    const auto* channel_entry = workspace.findChild<QLabel*>(QStringLiteral("operatorChannelEntry"));
    const auto legacy_buttons = workspace.findChildren<QToolButton*>(QStringLiteral("operatorActionButton"));
    const auto visible_legacy = [&]
    {
        int count = 0;
        for (const auto* button : legacy_buttons)
        {
            count += button->isVisibleTo(&workspace) ? 1 : 0;
        }
        return count;
    };
    // The linked message button belongs to the typed composer. Of the
    // remaining legacy buttons only route_ale and monitor_audio stay visible.
    if (!exchange->text().contains(QStringLiteral("Linked exchange with K7ABC")) || visible_legacy() != 2 ||
        !channel_entry->text().contains(QStringLiteral("Network / scan group: TEST group")))
    {
        return fail("The typed station state did not replace the legacy placeholders.");
    }
    bool armed_policy = false;
    for (const auto* caption : workspace.findChildren<QLabel*>(QStringLiteral("operatorCaption")))
    {
        armed_policy = armed_policy || caption->text().contains(QStringLiteral("TX enabled."));
    }
    if (!armed_policy)
    {
        return fail("The TX policy caption did not state global permission.");
    }
    // The strip frequency is the typed confirmed readback, and a hidden
    // legacy duplicate's unavailability reason never steals the strip
    // caption; both must survive a later ordinary legacy snapshot.
    const auto* frequency = workspace.findChild<QLabel*>(QStringLiteral("operatorFrequency"));
    const auto* strip_reason = workspace.findChild<QLabel*>(QStringLiteral("operatorReason"));
    if (!frequency->text().contains(QStringLiteral("5.357")))
    {
        return fail("The confirmed frequency did not reach the strip.");
    }
    auto noisy_legacy = legacy;
    noisy_legacy.actions[static_cast<std::size_t>(OperatorAction::scan)] = {false, "legacy scan module not loaded"};
    workspace.set_snapshot(noisy_legacy);
    if (!exchange->text().contains(QStringLiteral("Linked exchange with K7ABC")) || visible_legacy() != 2 ||
        !channel_entry->text().contains(QStringLiteral("Network / scan group: TEST group")) ||
        !frequency->text().contains(QStringLiteral("5.357")) ||
        strip_reason->text().contains(QStringLiteral("legacy scan module")))
    {
        return fail("A later legacy snapshot reintroduced stale captions, frequency or reasons.");
    }
    // An unconfirmed typed frequency is said so, never a declared substitute.
    auto unconfirmed = station;
    unconfirmed.confirmed_frequency_hz.reset();
    workspace.set_station_snapshot(unconfirmed);
    if (!frequency->text().contains(QStringLiteral("not confirmed")))
    {
        return fail("An unconfirmed frequency was substituted or hidden.");
    }
    return 0;
}

int check_plan_editor_availability()
{
    // Availability-only refresh never rebuilds or loses the edited draft, and
    // the diagnostic labels render plain text literally.
    RecordingStationCommands commands{};
    AlePlanView view(commands);
    StationPlanDraft plan{};
    StationChannel channel{};
    channel.name = "CH<1>&";
    channel.frequency_hz = 5357000U;
    plan.channels.push_back(channel);
    add_test_group(plan);
    view.open_plan(plan, {true, {}});
    auto* table = view.findChild<QTableWidget*>(QStringLiteral("alePlanTable"));
    auto* apply = view.findChild<QPushButton*>(QStringLiteral("alePlanApply"));
    auto* reason = view.findChild<QLabel*>(QStringLiteral("alePlanApplyReason"));
    auto* feedback = view.findChild<QLabel*>(QStringLiteral("alePlanFeedback"));
    table->item(0, 0)->setText(QStringLiteral("DRAFT<b>&"));
    view.set_configure_state({false, "scan is running"});
    if (apply->isEnabled() || reason->text() != QStringLiteral("scan is running") || table->item(0, 0)->text() != QStringLiteral("DRAFT<b>&"))
    {
        return fail("The availability refresh rebuilt the draft or hid its reason.");
    }
    view.set_configure_state({true, {}});
    if (!apply->isEnabled() || table->item(0, 0)->text() != QStringLiteral("DRAFT<b>&"))
    {
        return fail("Restored availability lost the edited draft.");
    }
    // Validation text carries the markup-laden name literally (plain text).
    table->item(0, 1)->setText(QString{});
    apply->click();
    if (feedback->textFormat() != Qt::PlainText || reason->textFormat() != Qt::PlainText ||
        !feedback->text().contains(QStringLiteral("DRAFT<b>&")))
    {
        return fail("Diagnostic labels interpreted markup or dropped the literal name.");
    }
    return 0;
}

int check_operator_demo_scaffold()
{
    std::array<QAction*, operator_action_count> actions{};
    OperatorWorkspace workspace(actions);
    auto* link_line = workspace.findChild<QLabel*>(QStringLiteral("operatorLinkState"));
    auto* twas = workspace.findChild<QToolButton*>(QStringLiteral("operatorSoundTwas"));
    auto* tis = workspace.findChild<QToolButton*>(QStringLiteral("operatorSoundTis"));
    auto* unlink = workspace.findChild<QToolButton*>(QStringLiteral("operatorUnlink"));
    auto* channels = workspace.findChild<QTableWidget*>(QStringLiteral("operatorChannels"));
    auto* peer = workspace.findChild<QLabel*>(QStringLiteral("operatorPeerReport"));
    if (!link_line || !twas || !tis || !unlink || !channels || !peer)
    {
        return fail("Demo scaffold widgets were not found by object name.");
    }
    // Honest defaults: unknown link state, unbound sound commands, no channel
    // plan (table hidden, the module explainer stays), no peer report.
    if (!link_line->text().contains(QStringLiteral("not reported")) || twas->isEnabled() || tis->isEnabled() ||
        unlink->isVisibleTo(&workspace) || channels->isVisibleTo(&workspace) ||
        peer->text() != QStringLiteral("No peer report received."))
    {
        return fail("The demo scaffold defaults invented state.");
    }
    // Link lifecycle: linked shows the peer and the Unlink cleanup control,
    // unlinking keeps it, idle hides it.
    LinkStateView linked{};
    linked.phase = LinkStateView::Phase::linked;
    linked.station = QStringLiteral("K7ABC");
    workspace.set_link_state(linked);
    if (!link_line->text().contains(QStringLiteral("LINKED to K7ABC")) || !unlink->isVisibleTo(&workspace))
    {
        return fail("A linked state did not show the peer and the Unlink control.");
    }
    LinkStateView unlinking{};
    unlinking.phase = LinkStateView::Phase::unlinking;
    unlinking.station = QStringLiteral("K7ABC");
    workspace.set_link_state(unlinking);
    if (!unlink->isVisibleTo(&workspace))
    {
        return fail("Unlink was hidden during teardown.");
    }
    LinkStateView idle{};
    idle.phase = LinkStateView::Phase::idle;
    workspace.set_link_state(idle);
    if (unlink->isVisibleTo(&workspace))
    {
        return fail("Unlink stayed after the link was gone.");
    }
    // The channel plan renders real rows, current one marked, absent values
    // stated; an absent plan returns to the explainer-only state.
    std::vector<ChannelRowView> plan(2U);
    plan[0].name = QStringLiteral("CH1");
    plan[0].frequency_hz = 5357000U;
    plan[0].in_scan_set = true;
    plan[1].name = QStringLiteral("CH2");
    plan[1].is_current = true;
    workspace.set_channel_plan(plan);
    if (!channels->isVisibleTo(&workspace) || channels->rowCount() != 2 ||
        !channels->item(0, 1)->text().contains(QStringLiteral("5.357")) ||
        !channels->item(1, 0)->text().contains(QStringLiteral("CH2")) ||
        channels->item(1, 1)->text() != QStringLiteral("not declared") ||
        channels->item(0, 2)->text() != QStringLiteral("scan"))
    {
        return fail("The channel plan rows were not rendered truthfully.");
    }
    workspace.set_channel_plan(std::nullopt);
    if (channels->isVisibleTo(&workspace))
    {
        return fail("An absent channel plan kept a table on screen.");
    }
    // The peer report renders real fields with their availability, never one
    // invented score; clearing returns to the honest empty state.
    PeerReportView report{};
    report.station = QStringLiteral("K7ABC");
    report.fields.push_back({QStringLiteral("BER"), QStringLiteral("12"), true});
    report.fields.push_back({QStringLiteral("SINAD"), QString{}, false});
    workspace.set_peer_report(report);
    if (!peer->text().contains(QStringLiteral("From K7ABC")) || !peer->text().contains(QStringLiteral("BER: 12")) ||
        !peer->text().contains(QStringLiteral("SINAD: not reported")))
    {
        return fail("The peer report fields were not rendered with their availability.");
    }
    workspace.set_peer_report(std::nullopt);
    if (peer->text() != QStringLiteral("No peer report received."))
    {
        return fail("Clearing the peer report did not return to the honest empty state.");
    }
    return 0;
}

int check_settings_dialog_composition()
{
    // With the typed station bound, Settings grows the ALE channel plan page
    // (opened once per dialog opening; ticks adjust eligibility only) and the
    // old channel explainer says where editing lives. Without the service the
    // honest unavailable text stays and no plan page exists.
    std::vector<StationDraft> station_applies{};
    const auto apply = [&station_applies](const StationDraft& draft)
    {
        station_applies.push_back(draft);
        return SettingsResult{true, {}};
    };
    RecordingStationCommands station{};
    StationSettingsDialog dialog(apply, nullptr, nullptr, &station);
    auto* call_scan = dialog.findChild<QSpinBox*>(QStringLiteral("stationCallScanDuration"));
    auto* sounding = dialog.findChild<QSpinBox*>(QStringLiteral("stationSoundingDuration"));
    auto* station_apply = dialog.findChild<QPushButton*>(QStringLiteral("stationSettingsApply"));
    dialog.open_draft(StationDraft{}, {true, {}});
    if (!call_scan || !sounding || !station_apply || call_scan->value() != 30 || sounding->value() != 30 ||
        call_scan->minimum() != 5 || call_scan->maximum() != 60)
    {
        return fail("Station call scan time did not load its independent default and bounds.");
    }
    call_scan->setValue(20);
    sounding->setValue(35);
    station_apply->click();
    if (station_applies.size() != 1U || station_applies.back().call_scan_duration_s != 20U ||
        station_applies.back().sounding_duration_s != 35U)
    {
        return fail("Apply did not preserve independent call and sounding durations.");
    }
    call_scan->setValue(45);
    sounding->setValue(10);
    dialog.reject();
    if (call_scan->value() != 20 || sounding->value() != 35 || station_applies.size() != 1U)
    {
        return fail("Cancel did not restore both independently applied durations.");
    }
    dialog.open_draft(station_applies.back(), {false, "Wait for the current exchange."});
    call_scan->setValue(25);
    sounding->setValue(40);
    dialog.open_draft(StationDraft{}, {false, "Wait for the current exchange."});
    station_apply->click();
    if (station_apply->isEnabled() || station_applies.size() != 1U || call_scan->value() != 25 || sounding->value() != 40)
    {
        return fail("A busy settings refresh lost the duration drafts or applied them.");
    }
    dialog.set_apply_state({true, {}});
    station_apply->click();
    if (station_applies.size() != 2U || station_applies.back().call_scan_duration_s != 25U ||
        station_applies.back().sounding_duration_s != 40U)
    {
        return fail("Re-enabled Apply lost one of the independent duration drafts.");
    }
    dialog.reject();
    auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("alePlanTable"));
    auto* plan_apply = dialog.findChild<QPushButton*>(QStringLiteral("alePlanApply"));
    if (!table || !plan_apply)
    {
        return fail("The bound Settings dialog did not mount the plan editor.");
    }
    bool moved_note = false;
    for (const auto* label : dialog.findChildren<QLabel*>())
    {
        moved_note = moved_note || label->text().contains(QStringLiteral("ALE channel plan page"));
    }
    if (!moved_note)
    {
        return fail("The channel explainer does not say where editing lives.");
    }
    StationPlanDraft plan{};
    StationChannel channel{};
    channel.name = "CH1";
    channel.frequency_hz = 5357000U;
    plan.channels.push_back(channel);
    add_test_group(plan);
    dialog.open_station_plan(plan, {true, {}});
    if (table->rowCount() != 1 || !plan_apply->isEnabled())
    {
        return fail("Opening the station plan did not load the editor.");
    }
    table->item(0, 0)->setText(QStringLiteral("EDITED"));
    dialog.update_station_availability({false, "scan is running"});
    if (plan_apply->isEnabled() || table->item(0, 0)->text() != QStringLiteral("EDITED"))
    {
        return fail("An availability tick rebuilt the dialog's plan draft.");
    }

    dialog.await_station_plan();
    if (table->isEnabled() || plan_apply->isEnabled())
    {
        return fail("The first-open plan was editable before its snapshot.");
    }
    StationPanelSnapshot restored{};
    restored.plan = plan;
    restored.plan.groups.front().dwell_ms = 1700U;
    restored.plan_persistence = {StationPlanPhase::loaded, "Saved channel plan loaded."};
    restored.actions[static_cast<std::size_t>(StationAction::configure_channels)] = {true, {}};
    dialog.refresh_station_plan(restored);
    const auto* restored_dwell = dialog.findChild<QSpinBox*>(QStringLiteral("alePlanDwell"));
    if (!table->isEnabled() || table->rowCount() != 1 || table->item(0, 0)->text() != QStringLiteral("CH1") ||
        !plan_apply->isEnabled() || !restored_dwell || restored_dwell->value() != 1700)
    {
        return fail("The first plan snapshot did not hydrate the waiting Settings page.");
    }

    // The Radio setup page mounts when the controller's apply surface is
    // bound; the draft loads on open and an eligibility tick preserves edits.
    RadioPanelCommands radio{};
    std::vector<RadioSetupDraft> radio_applies{};
    radio.apply_setup = [&radio_applies](const RadioSetupDraft& draft)
    {
        radio_applies.push_back(draft);
        return SettingsResult{true, {}};
    };
    StationSettingsDialog with_radio(apply, nullptr, nullptr, &station, radio);
    auto* radio_page = with_radio.findChild<QWidget*>(QStringLiteral("radioSettingsPage"));
    auto* radio_apply = with_radio.findChild<QPushButton*>(QStringLiteral("radioSettingsApply"));
    auto* radio_device = with_radio.findChild<QComboBox*>(QStringLiteral("radioSettingsDevice"));
    if (!radio_page || !radio_apply || !radio_device)
    {
        return fail("The bound dialog did not mount the Radio setup page.");
    }
    // Without any model the page honestly refuses Apply whatever the
    // eligibility says; with a described model the boundary rule governs.
    with_radio.open_radio_draft(RadioSetupDraft{}, {true, {}});
    if (radio_apply->isEnabled())
    {
        return fail("Apply was offered although no radio modules are available.");
    }
    // The ACTUAL composition catalog, not a test-only injection: the window
    // wires supported_radio_models() once at startup, so the dialog must
    // reach an enabled Apply with the real supported profile and a port.
    with_radio.set_radio_models(supported_radio_models());
    auto* radio_model = with_radio.findChild<QComboBox*>(QStringLiteral("radioSettingsModel"));
    if (radio_model->count() != 2 || !radio_model->itemText(0).contains(QStringLiteral("IC-9100")) || !radio_model->itemText(1).contains(QStringLiteral("FT-817")))
    {
        return fail("The authoritative radio catalog was not offered.");
    }
    RadioSetupDraft setup{};
    setup.model_id = icom_ic9100_model_id;
    setup.device = "COM7";
    with_radio.open_radio_draft(setup, {true, {}});
    if (radio_device->currentText() != QStringLiteral("COM7") || !radio_apply->isEnabled())
    {
        return fail("The supported model with a port did not reach an enabled Apply.");
    }
    radio_device->setCurrentText(QStringLiteral("COM9"));
    with_radio.update_radio_availability({false, "Disconnect the radio before changing its setup."});
    if (radio_apply->isEnabled() || radio_device->currentText() != QStringLiteral("COM9"))
    {
        return fail("A radio eligibility tick rebuilt the edited setup draft.");
    }
    with_radio.update_radio_availability({true, {}});
    if (!radio_apply->isEnabled() || radio_device->currentText() != QStringLiteral("COM9"))
    {
        return fail("Restored radio eligibility lost the edited draft.");
    }

    StationSettingsDialog unbound(apply);
    if (unbound.findChild<QTableWidget*>(QStringLiteral("alePlanTable")) != nullptr)
    {
        return fail("An unbound dialog mounted a plan editor for a missing service.");
    }
    if (unbound.findChild<QWidget*>(QStringLiteral("radioSettingsPage")) != nullptr)
    {
        return fail("An unbound dialog mounted a Radio page for a missing service.");
    }
    bool honest_absent = false;
    for (const auto* label : unbound.findChildren<QLabel*>())
    {
        honest_absent = honest_absent || label->text().contains(QStringLiteral("not available yet"));
    }
    if (!honest_absent)
    {
        return fail("The missing station service lost its honest explainer.");
    }
    return 0;
}

// Deferred saves exercise the actual dialog without a disk, controller thread or
// device: admission, completion failure, retry, and edits made during a save.
int check_deferred_station_settings()
{
    std::vector<StationDraft> station_applies;
    std::vector<AnswerPolicyDraft> answer_applies;
    const auto apply = [&station_applies](const StationDraft& draft)
    {
        station_applies.push_back(draft);
        return SettingsResult{true, {}};
    };
    const auto answer = [&answer_applies](const AnswerPolicyDraft& draft)
    {
        answer_applies.push_back(draft);
        return SettingsResult{true, {}};
    };
    StationSettingsDialog dialog(apply, nullptr, nullptr, nullptr, {}, {}, {}, {}, {}, answer, true);
    auto* profile = dialog.findChild<QLineEdit*>(QStringLiteral("stationProfileName"));
    auto* sounding = dialog.findChild<QSpinBox*>(QStringLiteral("stationSoundingDuration"));
    auto* auto_answer = dialog.findChild<QCheckBox*>(QStringLiteral("stationAutoAnswer"));
    auto* button = dialog.findChild<QPushButton*>(QStringLiteral("stationSettingsApply"));
    auto* feedback = dialog.findChild<QLabel*>(QStringLiteral("stationSettingsFeedback"));
    if (!profile || !sounding || !auto_answer || !button || !feedback)
    {
        return fail("The deferred station settings controls are missing.");
    }
    dialog.open_draft(StationDraft{"First", "ABC", {}}, {true, {}});
    dialog.open_answer_policy({true});
    profile->setText(QStringLiteral("Second"));
    auto_answer->setChecked(false);
    button->click();
    if (station_applies.size() != 1U || answer_applies.size() != 1U || button->isEnabled() || feedback->text() != QStringLiteral("Saving settings..."))
    {
        return fail("Admitted settings were presented as completed or could be resubmitted while saving.");
    }
    // A previous error cannot complete this pending save.
    dialog.update_station_save(true, "previous identity error", "previous answer error");
    profile->setText(QStringLiteral("Unsent edit"));
    dialog.update_station_save(false, "identity save failed", "answer save failed");
    if (!feedback->text().contains(QStringLiteral("identity save failed")) || !feedback->text().contains(QStringLiteral("answer save failed")) || !button->isEnabled() ||
        profile->text() != QStringLiteral("Unsent edit"))
    {
        return fail("A failed save did not surface immediately and preserve the editable draft.");
    }
    // Retry exactly the submitted values; no change is needed to make Apply work.
    profile->setText(QStringLiteral("Second"));
    button->click();
    if (station_applies.size() != 2U || answer_applies.size() != 2U || station_applies.back() != station_applies.front() || answer_applies.back().auto_answer)
    {
        return fail("The unchanged failed station/answer draft could not be retried.");
    }
    // Completion advances the saved baseline only, leaving the NEXT draft alone.
    profile->setText(QStringLiteral("Third"));
    sounding->setValue(35);
    auto_answer->setChecked(true);
    dialog.update_station_save(false, {}, {});
    if (feedback->text() != QStringLiteral("Settings applied.") || profile->text() != QStringLiteral("Third") || sounding->value() != 35 || !auto_answer->isChecked())
    {
        return fail("Successful completion replaced newer station or answer edits.");
    }
    dialog.reject();
    if (profile->text() != QStringLiteral("Second") || sounding->value() != 30 || auto_answer->isChecked())
    {
        return fail("Cancel did not restore the successfully completed submission.");
    }
    return 0;
}

int check_settings_discovery()
{
    RecordingCommands commands{};
    StationSettingsDialog dialog({}, nullptr, &commands);
    const StationDraft station{"Test station", "ABC", {}};
    AudioPanelSnapshot waiting{};
    dialog.open_draft(station, {true, {}}, &waiting);
    if (!commands.calls.empty())
    {
        return fail("Settings queried devices before discovery was available.");
    }

    auto ready = waiting;
    ready.apply_settings = {true, {}};
    ready.actions[static_cast<std::size_t>(AudioPanelAction::refresh_devices)] = {true, {}};
    dialog.update_audio(ready, &waiting);
    if (commands.calls != std::vector<std::string>{"refresh"})
    {
        return fail("Settings did not automatically request available device discovery.");
    }

    dialog.reject();
    dialog.open_draft(station, {true, {}}, &waiting);
    auto discovered = ready;
    discovered.capture_devices.push_back(make_device("0|test-source", "Test source", AudioDirection::capture));
    dialog.update_audio(discovered, &waiting);
    const auto* devices = dialog.findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureDevice"));
    if (!devices || devices->count() != 2 || devices->itemText(1) != QStringLiteral("Test source") ||
        commands.calls != std::vector<std::string>{"refresh"})
    {
        return fail("Reopening Settings discarded its pending discovery or queried twice.");
    }
    dialog.reject();

    // First-open discovery may be deferred while other Audio work is busy.
    // Edit all three endpoints before that discovery can run.
    const auto saved_capture = make_device("0|saved-input", "Saved input", AudioDirection::capture);
    const auto draft_capture = make_device("1|draft-input", "Draft input", AudioDirection::capture);
    const auto saved_output = make_device("2|saved-output", "Saved output", AudioDirection::playback);
    const auto draft_playback = make_device("3|draft-playback", "Draft playback", AudioDirection::playback);
    const auto draft_monitor = make_device("4|draft-monitor", "Draft monitor", AudioDirection::playback);
    const auto saved_format = make_format(48000U, 1U);
    const auto draft_format = make_format(44100U, 2U);
    auto busy = waiting;
    busy.capture_devices = {saved_capture, draft_capture};
    busy.playback_devices = {saved_output, draft_playback, draft_monitor};
    busy.settings.capture = AudioEndpointSelection{saved_capture.id, saved_format};
    busy.settings.playback = AudioEndpointSelection{saved_output.id, saved_format};
    busy.settings.monitor = AudioEndpointSelection{saved_output.id, saved_format};
    commands.calls.clear();
    dialog.open_draft(station, {true, {}}, &busy);

    const std::array draft_devices{
        dialog.findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureDevice")),
        dialog.findChild<QComboBox*>(QStringLiteral("audioSettingsPlaybackDevice")),
        dialog.findChild<QComboBox*>(QStringLiteral("audioSettingsMonitorDevice")),
    };
    const std::array draft_formats{
        dialog.findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureFormat")),
        dialog.findChild<QComboBox*>(QStringLiteral("audioSettingsPlaybackFormat")),
        dialog.findChild<QComboBox*>(QStringLiteral("audioSettingsMonitorFormat")),
    };
    auto* refresh = dialog.findChild<QPushButton*>(QStringLiteral("terminalSettingsRefreshAudio"));
    auto* cancel = dialog.findChild<QPushButton*>(QStringLiteral("audioSettingsCancel"));
    if (!refresh || !cancel || std::ranges::find(draft_devices, nullptr) != draft_devices.end() ||
        std::ranges::find(draft_formats, nullptr) != draft_formats.end())
    {
        return fail("The Audio discovery fixture could not find all edit controls.");
    }
    draft_devices[0]->setCurrentIndex(2);
    draft_devices[1]->setCurrentIndex(2);
    draft_devices[2]->setCurrentIndex(3);
    auto queried = busy;
    queried.capture_formats = {.device = draft_capture.id, .phase = AudioFormatQueryPhase::ready, .formats = {draft_format}};
    queried.playback_formats = {.device = draft_playback.id, .phase = AudioFormatQueryPhase::ready, .formats = {draft_format}};
    queried.monitor_formats = {.device = draft_monitor.id, .phase = AudioFormatQueryPhase::ready, .formats = {draft_format}};
    dialog.update_audio(queried, &busy);
    for (auto* format : draft_formats)
    {
        format->setCurrentIndex(1);
    }

    auto available = queried;
    available.apply_settings = {true, {}};
    available.actions[static_cast<std::size_t>(AudioPanelAction::refresh_devices)] = {true, {}};
    dialog.update_audio(available, &queried);
    if (commands.calls != std::vector<std::string>{"request_formats", "request_formats", "request_formats", "refresh"})
    {
        return fail("Deferred Audio discovery did not wait for the available snapshot.");
    }

    auto refreshed = available;
    refreshed.capture_devices = {make_device("1|draft-input", "Refreshed input", AudioDirection::capture), saved_capture};
    refreshed.playback_devices = {draft_monitor, saved_output, draft_playback};
    refreshed.capture_formats = {.device = saved_capture.id, .phase = AudioFormatQueryPhase::ready, .formats = {saved_format}};
    refreshed.playback_formats = {.device = saved_output.id, .phase = AudioFormatQueryPhase::ready, .formats = {saved_format}};
    refreshed.monitor_formats = refreshed.playback_formats;
    dialog.update_audio(refreshed, &available);
    const auto draft_format_kept = [](const QComboBox* combo) { return combo->currentText().contains(QStringLiteral("44100")); };
    if (draft_devices[0]->currentText() != QStringLiteral("Refreshed input") ||
        draft_devices[1]->currentText() != QStringLiteral("Draft playback") ||
        draft_devices[2]->currentText() != QStringLiteral("Draft monitor") ||
        !std::ranges::all_of(draft_formats, draft_format_kept))
    {
        return fail("Deferred Audio discovery overwrote unsaved device or format selections.");
    }

    // An explicit clear is also a draft choice, and Refresh must not restore
    // the previously applied output or issue Apply while preserving it.
    draft_devices[1]->setCurrentIndex(0);
    refresh->click();
    dialog.update_audio(refreshed, &refreshed);
    if (draft_devices[1]->currentIndex() != 0 || draft_devices[0]->currentText() != QStringLiteral("Refreshed input") ||
        !draft_format_kept(draft_formats[0]) || !draft_format_kept(draft_formats[2]) ||
        commands.calls != std::vector<std::string>{"request_formats", "request_formats", "request_formats", "refresh", "refresh"})
    {
        return fail("Explicit Audio refresh replaced a draft choice or issued another command.");
    }
    cancel->click();
    if (draft_devices[0]->currentText() != QStringLiteral("Saved input") ||
        draft_devices[1]->currentText() != QStringLiteral("Saved output") ||
        draft_devices[2]->currentText() != QStringLiteral("Saved output") ||
        !draft_formats[1]->currentText().contains(QStringLiteral("48000")))
    {
        return fail("Audio Cancel no longer returns to the actual applied selection.");
    }
    dialog.reject();
    return 0;
}

int check_amd_composer_and_history()
{
    QAction menu_send(QStringLiteral("Send message"));
    std::array<QAction*, operator_action_count> actions{};
    actions[static_cast<std::size_t>(OperatorAction::send_message)] = &menu_send;
    OperatorWorkspace workspace(actions);
    RecordingStationCommands commands{};
    workspace.set_station_commands(&commands);

    StationPanelSnapshot station{};
    station.command_scope = 9U;
    for (auto& state : station.actions)
    {
        state = {true, {}};
    }
    workspace.set_station_snapshot(station);

    auto* edit = workspace.findChild<QLineEdit*>(QStringLiteral("operatorMessageEdit"));
    auto* count = workspace.findChild<QLabel*>(QStringLiteral("operatorMessageCount"));
    auto* help = workspace.findChild<QLabel*>(QStringLiteral("operatorMessageHelp"));
    auto* button = workspace.findChild<QToolButton*>(QStringLiteral("operatorCallWithMessage"));
    auto* peer = workspace.findChild<QLineEdit*>(QStringLiteral("operatorCallPeer"));
    auto* lqa = workspace.findChild<QCheckBox*>(QStringLiteral("operatorRequestLqa"));
    if (!edit || !count || !help || !button || !peer || !lqa)
    {
        return fail("The AMD composer widgets were not found by object name.");
    }
    // A list refresh keeps the edit fields untouched. Explicit user selection
    // fills the two fields and sends no command or change to the LQA checkbox.
    auto* contacts = workspace.findChild<QComboBox*>(QStringLiteral("operatorContactPicker"));
    auto* presets = workspace.findChild<QComboBox*>(QStringLiteral("operatorAmdPresetPicker"));
    if (!contacts || !presets)
    {
        return fail("The inline contact and AMD preset pickers were not found.");
    }
    peer->setText(QStringLiteral("N0CALL"));
    edit->setText(QStringLiteral("OLD DRAFT"));
    const std::array contact_list{AleContact{"K7ABC", "Station A"}};
    const std::array preset_list{AmdPreset{"Greeting", "HELLO PAUL"}};
    workspace.set_operator_tools(contact_list, preset_list);
    if (peer->text() != QStringLiteral("N0CALL") || edit->text() != QStringLiteral("OLD DRAFT"))
    {
        return fail("Refreshing saved choices replaced a composer field.");
    }
    const auto contact = contacts->findText(QStringLiteral("K7ABC"), Qt::MatchContains);
    const auto preset = presets->findText(QStringLiteral("Greeting"), Qt::MatchContains);
    if (contact < 0 || preset < 0)
    {
        return fail("The configured contact or preset was missing.");
    }
    contacts->setCurrentIndex(contact);
    presets->setCurrentIndex(preset);
    if (peer->text() != QStringLiteral("N0CALL") || edit->text() != QStringLiteral("OLD DRAFT") || !commands.calls.empty())
    {
        return fail("Programmatic picker selection changed the draft or operated the station.");
    }
    contacts->activated(contact);
    presets->activated(preset);
    if (peer->text() != QStringLiteral("K7ABC") || edit->text() != QStringLiteral("HELLO PAUL") || !commands.calls.empty())
    {
        return fail("Selection did not fill the exact fields without operating the station.");
    }
    // The previous directed-LQA setting makes the AMD draft ineligible.
    if (button->isEnabled() || !help->text().contains(QStringLiteral("cannot combine")) || !lqa->isChecked())
    {
        return fail("The AMD/LQA exclusion was not visible or the policy was discarded.");
    }
    lqa->setChecked(false);
    if (!button->isEnabled() || count->text() != QStringLiteral("10/90"))
    {
        return fail("A valid draft did not enable Call with message with its count.");
    }
    // No silent conversion: lowercase is refused with the exact reason.
    edit->setText(QStringLiteral("hello"));
    if (button->isEnabled() || !help->text().contains(QStringLiteral("Lowercase")))
    {
        return fail("Lowercase was not refused visibly.");
    }
    // No silent truncation: overlength shows the real count and blocks.
    edit->setText(QString(91, QChar('A')));
    if (button->isEnabled() || count->text() != QStringLiteral("91/90") || !help->text().contains(QStringLiteral("91/90")))
    {
        return fail("An overlong draft was not blocked with its real count.");
    }
    // A valid dispatch carries the snapshot scope, the peer and the exact
    // text; the draft is RETAINED (admission is queued, never delivered).
    edit->setText(QStringLiteral("QSL 59 OR"));
    button->click();
    if (commands.amd_calls.size() != 1U || commands.amd_calls.back().scope != 9U || commands.amd_calls.back().peer != "K7ABC" ||
        commands.amd_calls.back().text != "QSL 59 OR" || edit->text() != QStringLiteral("QSL 59 OR"))
    {
        return fail("Call with message did not dispatch exactly, or lost the draft.");
    }

    auto* send = workspace.findChild<QToolButton*>(QStringLiteral("operatorSendMessage"));
    auto* message_status = workspace.findChild<QLabel*>(QStringLiteral("operatorSendMessageStatus"));
    if (!send || !message_status || send->isEnabled())
    {
        return fail("Linked AMD was available before a link.");
    }
    auto linked_send = station;
    linked_send.link = StationLinkPhase::linked;
    linked_send.command_scope = 10U;
    linked_send.peer = "K7ABC";
    linked_send.actions[static_cast<std::size_t>(StationAction::call_with_message)] = {false, "Already linked."};
    linked_send.actions[static_cast<std::size_t>(StationAction::send_message)] = {true, {}};
    peer->setText(QStringLiteral("OTHER"));
    workspace.set_station_snapshot(linked_send);
    if (send->isEnabled() || menu_send.isEnabled() || !send->toolTip().contains(QStringLiteral("K7ABC")))
    {
        return fail("Linked AMD accepted the wrong destination.");
    }
    peer->setText(QStringLiteral("K7ABC"));
    lqa->setChecked(true);
    if (!send->isEnabled() || !menu_send.isEnabled() || button->isEnabled())
    {
        return fail("Linked AMD incorrectly depended on the initial-call LQA option.");
    }
    menu_send.trigger();
    if (commands.linked_messages.size() != 1U || commands.linked_messages.back().scope != 10U ||
        commands.linked_messages.back().peer != "K7ABC" || commands.linked_messages.back().text != "QSL 59 OR")
    {
        return fail("Send message did not dispatch the exact linked scope, peer and text.");
    }
    linked_send.message = StationMessagePhase::pending;
    linked_send.actions[static_cast<std::size_t>(StationAction::send_message)] = {false, "Wait for the current message."};
    workspace.set_station_snapshot(linked_send);
    if (send->isEnabled() || !message_status->text().contains(QStringLiteral("Waiting for local transmit")))
    {
        return fail("An in-flight linked message admitted another send or hid its local progress.");
    }
    linked_send.message = StationMessagePhase::transmitted;
    workspace.set_station_snapshot(linked_send);
    if (!message_status->text().contains(QStringLiteral("Receipt is unconfirmed")))
    {
        return fail("Linked AMD completion did not distinguish local transmission from receipt.");
    }
    lqa->setChecked(false);
    workspace.set_station_snapshot(station);

    // Received-message history: rows derive from the activity's typed AMD
    // commands only, with real origin/destination/validity/source, and an
    // unchanged refresh inserts nothing.
    OperatorSnapshot legacy{};
    legacy.input_name = "test input";
    AleRxObservation first{};
    first.sequence = 1U;
    std::snprintf(first.origin_address.data(), first.origin_address.size(), "AAA111");
    std::snprintf(first.destination_address.data(), first.destination_address.size(), "BBB222");
    modem_app::AleReceivedFrameDetails frame{};
    frame.origin_complete = true;
    frame.destination_complete = true;
    frame.commands[0].kind = modem_app::AleCommandKind::amd;
    frame.commands[0].valid = true;
    std::snprintf(frame.commands[0].text.data(), frame.commands[0].text.size(), "MSG ONE");
    frame.commands[1].kind = modem_app::AleCommandKind::lqa;
    frame.commands[2].kind = modem_app::AleCommandKind::amd;
    frame.commands[2].valid = false;
    std::snprintf(frame.commands[2].text.data(), frame.commands[2].text.size(), "BAD MSG");
    frame.command_count = 3U;
    frame.estimated_snr = modem_app::AleEstimatedSnr{-3.2, 86U, 32U};
    first.frame = frame;
    AleRxObservation second{};
    second.sequence = 2U;
    std::snprintf(second.origin_address.data(), second.origin_address.size(), "CCC333");
    legacy.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(std::vector{first, second});
    workspace.set_snapshot(legacy);
    auto* history_list = workspace.findChild<QListWidget*>(QStringLiteral("receivedList"));
    auto* history_text = workspace.findChild<QPlainTextEdit*>(QStringLiteral("receivedText"));
    auto* history_meta = workspace.findChild<QLabel*>(QStringLiteral("receivedMeta"));
    auto* history_search = workspace.findChild<QLineEdit*>(QStringLiteral("receivedSearch"));
    if (!history_list || !history_text || !history_meta || !history_search || history_list->count() != 2)
    {
        return fail("The message history did not derive exactly the AMD commands.");
    }
    history_list->setCurrentRow(0);
    if (history_text->toPlainText() != QStringLiteral("MSG ONE") || !history_meta->text().contains(QStringLiteral("From AAA111 to BBB222")) ||
        !history_meta->text().contains(QStringLiteral("replay")) || history_meta->text().contains(QStringLiteral("validity not confirmed")))
    {
        return fail("A received message did not show its real origin/destination/validity/source.");
    }
    history_list->setCurrentRow(1);
    if (history_text->toPlainText() != QStringLiteral("BAD MSG") || !history_meta->text().contains(QStringLiteral("validity not confirmed")))
    {
        return fail("An invalid AMD was not marked as unconfirmed validity.");
    }
    // The panel's search filters inside the operator composition too.
    history_search->setText(QStringLiteral("bad"));
    if (history_list->count() != 1)
    {
        return fail("The message search did not filter inside the operator view.");
    }
    history_search->clear();
    workspace.set_snapshot(legacy);
    if (history_list->count() != 2)
    {
        return fail("An unchanged refresh duplicated history rows.");
    }

    // Scan readiness: while stopped with Scan unavailable, the host's own
    // prerequisite reason shows prominently under the toolbar, and the Audio
    // tab's listening-monitor reason can never stand in for it.
    auto* readiness = workspace.findChild<QLabel*>(QStringLiteral("operatorStationReadiness"));
    auto* strip_reason = workspace.findChild<QLabel*>(QStringLiteral("operatorReason"));
    if (!readiness || readiness->isVisibleTo(&workspace))
    {
        return fail("Readiness showed although scanning was available.");
    }
    auto not_ready = station;
    not_ready.scan = StationScanPhase::stopped;
    not_ready.actions[static_cast<std::size_t>(StationAction::scan_start)] = {false, "Connect the Radio and add scan channels."};
    workspace.set_station_snapshot(not_ready);
    auto noisy = legacy;
    noisy.actions[static_cast<std::size_t>(OperatorAction::monitor_audio)] = {false, "Use the listening monitor in Audio"};
    workspace.set_snapshot(noisy);
    if (!readiness->isVisibleTo(&workspace) || readiness->text() != QStringLiteral("Scan: Connect the Radio and add scan channels.") ||
        strip_reason->text().contains(QStringLiteral("listening monitor")))
    {
        return fail("Scan readiness was missing or overridden by the monitor reason.");
    }
    auto scanning = not_ready;
    scanning.scan = StationScanPhase::scanning;
    workspace.set_station_snapshot(scanning);
    if (readiness->isVisibleTo(&workspace))
    {
        return fail("Readiness stayed on screen while actually scanning.");
    }

    // Gap diagnostics are delivery health, not decoded calls: no station
    // traffic row; the health total is the host's authoritative
    // ale_source_gap_events (it may exceed the displayed gaps in a
    // sustained stream); the developer log holds recent detail once per
    // session+sequence, even for mixed-session retained gaps re-seen later.
    auto with_gap = noisy;
    AleRxObservation gap_a{};
    gap_a.kind = AleRxObservationKind::discontinuity;
    gap_a.session = SessionStamp{1U, 1U};
    gap_a.sequence = 3U;
    AleRxObservation gap_b{};
    gap_b.kind = AleRxObservationKind::discontinuity;
    gap_b.session = SessionStamp{2U, 1U};
    gap_b.sequence = 1U;
    second.session = SessionStamp{3U, 1U};
    second.source_kind = AudioSourceKind::device;
    second.observed_utc_unix_milliseconds = 1795541067512;
    second.confirmed_frequency_hz = 7102001U;
    with_gap.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(std::vector{first, second});
    with_gap.source_diagnostics = {{gap_a.session, gap_a.sequence, gap_a.sample_index}, {gap_b.session, gap_b.sequence, gap_b.sample_index}};
    with_gap.ale_source_gap_events = 7U; // sustained stream: more than shown
    with_gap.ale_route_status = "route running";
    workspace.set_snapshot(with_gap);
    auto* activity_table = workspace.findChild<QTableWidget*>(QStringLiteral("operatorActivity"));
    auto* health = workspace.findChild<QLabel*>(QStringLiteral("operatorSourceHealth"));
    auto* diag_log = workspace.findChild<QPlainTextEdit*>(QStringLiteral("operatorDiagnosticsLog"));
    if (!activity_table || !health || !diag_log || activity_table->rowCount() != 2 ||
        !health->isVisibleTo(&workspace) || !health->text().contains(QStringLiteral("7 total")) ||
        diag_log->document()->blockCount() != 2)
    {
        return fail("Gap diagnostics became traffic, or the health total is not the host's.");
    }
    activity_table->selectRow(0);
    auto* provenance = workspace.findChild<QLabel*>(QStringLiteral("operatorSelectedProvenance"));
    if (!provenance || !provenance->text().contains(QStringLiteral("confirmed 7.102001 MHz")) ||
        !activity_table->item(0, 0)->text().contains(QStringLiteral("17:24:27 UTC")) ||
        !activity_table->item(1, 0)->text().startsWith(QStringLiteral("Replay ")))
    {
        return fail("Retained traffic lost its actual UTC, frequency or replay provenance.");
    }
    auto* quality = workspace.findChild<QPlainTextEdit*>(QStringLiteral("operatorQualityDetail"));
    if (!quality || !quality->toPlainText().contains(QStringLiteral("Estimated SNR unavailable")))
    {
        return fail("An unmeasured selected reception did not explain unavailable SNR.");
    }
    activity_table->selectRow(1);
    if (!quality->toPlainText().contains(QStringLiteral("Estimated SNR: -3 dB (ALE tone bands).")))
    {
        return fail("The selected reception lost its signed ALE-band estimate.");
    }
    activity_table->selectRow(0);
    // Mixed-session retained gaps re-seen on a later rebuild: no re-log, no
    // second total; real traffic still grows.
    auto with_more = with_gap;
    AleRxObservation fourth{};
    fourth.session = SessionStamp{4U, 1U};
    fourth.sequence = second.sequence;
    std::snprintf(fourth.origin_address.data(), fourth.origin_address.size(), "DDD444");
    with_more.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(std::vector{first, second, fourth});
    workspace.set_snapshot(with_more);
    const auto selected_rows = activity_table->selectionModel()->selectedRows();
    if (!health->text().contains(QStringLiteral("7 total")) || activity_table->rowCount() != 3 ||
        diag_log->document()->blockCount() != 2 || selected_rows.size() != 1 || selected_rows.front().row() != 1 ||
        !provenance->text().contains(QStringLiteral("confirmed 7.102001 MHz")))
    {
        return fail("Mixed-session retained gaps were re-logged or the total drifted.");
    }
    // The health line follows the authoritative counter on EVERY snapshot,
    // same activity or not: a new count updates it, a reset hides it, and
    // the recent log stays historical.
    auto count_changed = with_more;
    count_changed.ale_source_gap_events = 9U;
    workspace.set_snapshot(count_changed);
    if (!health->isVisibleTo(&workspace) || !health->text().contains(QStringLiteral("9 total")) ||
        diag_log->document()->blockCount() != 2)
    {
        return fail("An unchanged-activity snapshot left a stale gap total.");
    }
    auto count_reset = with_more;
    count_reset.ale_source_gap_events = 0U;
    workspace.set_snapshot(count_reset);
    if (health->isVisibleTo(&workspace) || diag_log->document()->blockCount() != 2)
    {
        return fail("A reset gap counter left the health line on screen.");
    }
    auto with_saved = count_reset;
    auto saved = second;
    saved.session = {5U, 1U};
    saved.sequence = 1U;
    saved.frame.reset();
    saved.observed_utc_unix_milliseconds.reset();
    with_saved.restored_activity_session = saved.session;
    with_saved.restored_activity_count = 1U;
    with_saved.reception_restore_warning = "1 truncated row skipped.";
    with_saved.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(std::vector{saved, first, second, fourth});
    workspace.set_snapshot(with_saved);
    auto* restored_status = workspace.findChild<QLabel*>(QStringLiteral("operatorReceptionRestore"));
    if (!restored_status || !restored_status->text().contains(QStringLiteral("1 saved reception restored")) ||
        !restored_status->text().contains(QStringLiteral("1 truncated row skipped")) || activity_table->rowCount() != 4 ||
        activity_table->item(3, 0)->text() != QStringLiteral("Time unknown") ||
        !activity_table->item(3, 2)->text().contains(QStringLiteral("Saved reception")))
    {
        return fail("The saved reception and its startup status were not labeled.");
    }
    activity_table->selectRow(3);
    auto* amd = workspace.findChild<QPlainTextEdit*>(QStringLiteral("operatorMessageDetail"));
    auto* raw = workspace.findChild<QPlainTextEdit*>(QStringLiteral("operatorRawDetail"));
    if (!provenance->text().contains(QStringLiteral("Saved reception · Time unknown · confirmed 7.102001 MHz")) ||
        !quality || !amd || !raw ||
        !quality->toPlainText().contains(QStringLiteral("not recorded")) ||
        !amd->toPlainText().contains(QStringLiteral("not recorded")) ||
        !raw->toPlainText().contains(QStringLiteral("not recorded")) || history_list->count() != 2)
    {
        return fail("Saved details were presented as live decoder measurements or added to AMD history.");
    }

    // The typed panel owns the strip caption: the ordinary route snapshot
    // did not overwrite it.
    if (!strip_reason->text().isEmpty())
    {
        return fail("The ordinary snapshot overwrote the typed strip caption.");
    }
    return 0;
}

int check_live_levels()
{
    RecordingCommands commands{};
    std::array<QAction*, operator_action_count> actions{};
    AudioWorkspace workspace(actions, commands);

    AudioPanelSnapshot snapshot{};
    snapshot.input.source = AudioSourceStamp{{}, 11U, 3U};
    snapshot.native.playback_stream = 77U;
    AudioSubscriberSnapshot ale{};
    ale.id = SubscriptionId{5U};
    ale.name = "ALE receive";
    snapshot.subscribers.push_back(ale);
    snapshot.rx_software_level.applied_level = 10000U;
    snapshot.rx_software_level.adjustment = {true, {}};
    snapshot.tx_software_level.applied_level = 10000U;
    snapshot.tx_software_level.adjustment = {true, {}};
    AudioMeter adjusted{};
    adjusted.peak_dbfs = -5.0;
    adjusted.rms_dbfs = -20.0;
    snapshot.adjusted_rx_meter = adjusted;
    workspace.set_audio_snapshot(snapshot);

    auto* rx = workspace.findChild<QSlider*>(QStringLiteral("audioRxLevelSlider"));
    auto* rx_value = workspace.findChild<QLabel*>(QStringLiteral("audioRxLevelValue"));
    auto* ale_bar = workspace.findChild<QWidget*>(QStringLiteral("audioAleMeterBar"));
    auto* ale_text = workspace.findChild<QLabel*>(QStringLiteral("audioAleMeter"));
    auto* tx = workspace.findChild<QSlider*>(QStringLiteral("audioTxLevelSlider"));
    auto* tx_value = workspace.findChild<QLabel*>(QStringLiteral("audioTxLevelValue"));
    if (!rx || !rx_value || !ale_bar || !ale_text || !tx || !tx_value)
    {
        return fail("The live level controls were not found by object name.");
    }
    if (!rx->isEnabled() || rx->value() != 10000 || !rx_value->text().contains(QStringLiteral("100.0%")) ||
        !ale_bar->property("meter_present").toBool() || ale_bar->property("rms_dbfs").toDouble() != -20.0 ||
        !ale_text->text().contains(QStringLiteral("ALE input (adjusted)")))
    {
        return fail("The applied levels or the adjusted ALE meter were not rendered.");
    }
    // A user change dispatches with FRESH copied scopes; the readout tracks
    // the thumb smoothly as a plain percent — pending is internal only.
    rx->setValue(5000);
    if (commands.rx_levels.size() != 1U || commands.rx_levels.back().source.source != 11U ||
        !(commands.rx_levels.back().subscriber == SubscriptionId{5U}) || commands.rx_levels.back().level != 5000U ||
        rx_value->text() != QStringLiteral("50.0%"))
    {
        return fail("The RX level change did not dispatch with its scopes.");
    }
    // An admitted draft survives a STALE snapshot (same revision, old
    // applied level) even without a drag — the cached state can predate the
    // request, so only a NEWER snapshot settles the thumb.
    workspace.set_audio_snapshot(snapshot); // same revision, applied 10000
    if (rx->value() != 5000 || rx_value->text() != QStringLiteral("50.0%"))
    {
        return fail("A stale same-aged snapshot snapped back an admitted draft.");
    }
    // While the host has it pending, a newer refresh still keeps the draft.
    auto pending = snapshot;
    pending.revision = 2U;
    pending.rx_software_level.pending = true;
    workspace.set_audio_snapshot(pending);
    if (rx->value() != 5000 || rx_value->text() != QStringLiteral("50.0%"))
    {
        return fail("A pending refresh overwrote the dragged RX value or its readout.");
    }
    // A newer settled snapshot lands the host truth.
    auto settled = snapshot;
    settled.revision = 3U;
    settled.rx_software_level.applied_level = 5000U;
    workspace.set_audio_snapshot(settled);
    if (rx->value() != 5000 || rx_value->text() != QStringLiteral("50.0%"))
    {
        return fail("A settled level did not land on the slider cleanly.");
    }
    // TX dispatches on the opened output stream scope.
    tx->setValue(2500);
    if (commands.tx_levels.size() != 1U || commands.tx_levels.back().stream != 77U || commands.tx_levels.back().level != 2500U)
    {
        return fail("The TX level change did not dispatch on the output stream.");
    }
    // Zero is a plain stable numeral too.
    auto muted = settled;
    muted.revision = 4U;
    muted.rx_software_level.applied_level = 0U;
    workspace.set_audio_snapshot(muted);
    if (rx->value() != 0 || rx_value->text() != QStringLiteral("0.0%"))
    {
        return fail("A zero level was not shown as a plain 0.0%.");
    }
    // A held thumb with a REFUSED request keeps the smooth plain readout
    // (no suffix jumps, no mid-drag fight); releasing restores the cached
    // applied level at once — authoritative for a request that never landed.
    auto reset = snapshot;
    reset.revision = 5U; // applied 10000
    workspace.set_audio_snapshot(reset);
    rx->setSliderDown(true);
    commands.next = {ModuleStatus::unavailable, "level busy"};
    rx->setValue(5000); // refused while held
    commands.next = {};
    if (rx->value() != 5000 || rx_value->text() != QStringLiteral("50.0%"))
    {
        return fail("A held refused draft jumped or lost its plain readout.");
    }
    rx->setSliderDown(false); // release restores the authoritative level
    if (rx->value() != 10000 || rx_value->text() != QStringLiteral("100.0%"))
    {
        return fail("Releasing the refused thumb did not restore the applied level.");
    }
    // Releasing an ADMITTED drag moves nothing: the cached snapshot may
    // predate the request, so the thumb waits for the next fresh snapshot.
    rx->setSliderDown(true);
    rx->setValue(6000); // admitted at revision 5
    rx->setSliderDown(false);
    if (rx->value() != 6000)
    {
        return fail("Releasing an admitted drag snapped back to the cached snapshot.");
    }
    auto fresh = reset;
    fresh.revision = 6U;
    fresh.rx_software_level.applied_level = 6000U;
    workspace.set_audio_snapshot(fresh);
    if (rx->value() != 6000 || rx_value->text() != QStringLiteral("60.0%"))
    {
        return fail("The fresh host snapshot did not settle the admitted draft.");
    }
    // An actual refusal without a drag surfaces on the separate feedback
    // line and restores the applied value at once, never a readout suffix.
    auto* feedback_line = workspace.findChild<QLabel*>(QStringLiteral("audioCommandFeedback"));
    commands.next = {ModuleStatus::unavailable, "level busy"};
    rx->setValue(4000);
    commands.next = {};
    if (!feedback_line || !feedback_line->isVisibleTo(&workspace) || !feedback_line->text().contains(QStringLiteral("level busy")) ||
        rx->value() != 6000 || rx_value->text() != QStringLiteral("60.0%"))
    {
        return fail("A refusal did not surface on the feedback line and restore the applied value.");
    }

    // The monitor volume never snaps back mid-drag: the dragged value is the
    // draft the next command (a mute toggle included) sends; the copied
    // state lands once released.
    auto monitor_on = snapshot;
    monitor_on.monitor.state = AudioMonitorState::running;
    monitor_on.monitor.volume_percent = 40U;
    monitor_on.monitor.level_adjustment = {true, {}};
    monitor_on.actions[static_cast<std::size_t>(AudioPanelAction::monitor)] = {true, {}};
    workspace.set_audio_snapshot(monitor_on);
    auto* monitor_volume = workspace.findChild<QSlider*>(QStringLiteral("audioMonitorVolume"));
    auto* monitor_mute = workspace.findChild<QCheckBox*>(QStringLiteral("audioMonitorMute"));
    if (!monitor_volume || monitor_volume->value() != 40)
    {
        return fail("The monitor volume did not load the copied state.");
    }
    monitor_volume->setSliderDown(true);
    monitor_volume->setValue(70);
    workspace.set_audio_snapshot(monitor_on); // refresh still carries 40
    if (monitor_volume->value() != 70)
    {
        return fail("A refresh snapped the dragged monitor volume back.");
    }
    monitor_mute->setChecked(true);
    if (commands.monitor_level_calls.empty() || commands.monitor_level_calls.back().volume != 70U ||
        !commands.monitor_level_calls.back().muted)
    {
        return fail("A checkbox action did not carry the latest dragged volume.");
    }
    monitor_volume->setSliderDown(false);
    workspace.set_audio_snapshot(monitor_on);
    if (monitor_volume->value() != 40)
    {
        return fail("The released monitor volume did not land on the copied state.");
    }
    // While the host still has a level change pending, the stale read-back
    // never overwrites the preference draft even without a drag.
    monitor_volume->setValue(65);
    auto level_pending = monitor_on;
    level_pending.monitor.level_pending = true;
    workspace.set_audio_snapshot(level_pending);
    if (monitor_volume->value() != 65)
    {
        return fail("A pending level read-back overwrote the preference draft.");
    }

    // Host refusal gates the control with its reason; no subscriber or no
    // output stream disables honestly too.
    auto refused = settled;
    refused.rx_software_level.adjustment = {false, "level busy"};
    refused.subscribers.clear();
    refused.native.playback_stream = 0U;
    workspace.set_audio_snapshot(refused);
    if (rx->isEnabled() || rx->toolTip() != QStringLiteral("level busy") || tx->isEnabled() ||
        !tx->toolTip().contains(QStringLiteral("No opened modem output stream")))
    {
        return fail("Unavailable levels were not disabled with the host reasons.");
    }
    return 0;
}

// Every Settings action stays visible at minimum dialog height while its
// content scrolls. Includes feedback and the existing global station footer.
int check_fixed_settings_actions()
{
    const auto saved_palette = QApplication::palette();
    const auto saved_font = QApplication::font();
    auto dark = saved_palette;
    dark.setColor(QPalette::Window, QColor{32, 32, 32});
    dark.setColor(QPalette::Base, QColor{32, 32, 32});
    dark.setColor(QPalette::WindowText, Qt::white);
    dark.setColor(QPalette::Text, Qt::white);
    QApplication::setPalette(dark);
    // Same fixture-only font fallback as write_preview_grabs: offscreen Qt
    // can have no system font. Production font selection stays untouched.
    const auto font_id = QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    if (font_id >= 0)
    {
        const auto families = QFontDatabase::applicationFontFamilies(font_id);
        if (!families.isEmpty())
        {
            QApplication::setFont(QFont(families.front(), 9));
        }
    }
    RecordingCommands audio{};
    RecordingStationCommands station{};
    const auto accept = [](const auto&) { return SettingsResult{true, {}}; };
    RadioPanelCommands radio{};
    radio.apply_setup = accept;
    StationSettingsDialog dialog(accept, nullptr, &audio, &station, radio, accept, accept, accept, accept);
    dialog.set_radio_models(supported_radio_models());
    dialog.open_radio_draft(RadioSetupDraft{}, {true, {}});
    dialog.open_station_plan(StationPlanDraft{}, {true, {}});
    dialog.open_operator_tools({}, {}, {}, {});
    LoggingPanelSnapshot logging{};
    logging.can_apply = true;
    dialog.open_logging_draft(logging);
    dialog.open_reporting_draft({});
    AudioPanelSnapshot audio_snapshot{};
    audio_snapshot.apply_settings = {true, {}};
    dialog.open_draft(StationDraft{}, {true, {}}, &audio_snapshot);
    dialog.resize(580, 420);

    auto* navigation = dialog.findChild<QTreeWidget*>(QStringLiteral("stationSettingsNavigation"));
    auto* pages = dialog.findChild<QStackedWidget*>(QStringLiteral("stationSettingsPages"));
    auto* global_buttons = dialog.findChild<QDialogButtonBox*>();
    struct Page
    {
        const char* title;
        const char* apply;
        const char* cancel;
        const char* feedback;
    };
    constexpr Page cases[]{
        {"Application", nullptr, nullptr, nullptr},
        {"ALE station", "stationSettingsApply", nullptr, "stationSettingsFeedback"},
        {"ALE channel plan", "alePlanApply", "alePlanCancel", "alePlanFeedback"},
        {"Radio", "radioSettingsApply", "radioSettingsCancel", "radioSettingsFeedback"},
        {"Audio", "audioSettingsApply", "audioSettingsCancel", "audioSettingsFeedback"},
        {"ALE contacts", "contactApply", "contactCancel", "contactError"},
        {"AMD presets", "amdPresetsApply", "amdPresetsCancel", "amdPresetsFeedback"},
        {"Logging", "loggingSettingsApply", "loggingSettingsCancel", "loggingSettingsError"},
        {"Reporting", "reportingSettingsApply", "reportingSettingsCancel", "reportingSettingsError"},
    };
    const auto fully_visible = [&dialog](QWidget* widget)
    {
        if (widget == nullptr || !widget->isVisibleTo(&dialog) ||
            !dialog.rect().contains(QRect(widget->mapTo(&dialog, QPoint{}), widget->size())))
        {
            return false;
        }
        for (auto* parent = widget->parentWidget(); parent != nullptr && parent != &dialog; parent = parent->parentWidget())
        {
            if (qobject_cast<QScrollArea*>(parent) != nullptr)
            {
                return false;
            }
        }
        return true;
    };
    const auto preview_dir = qEnvironmentVariable("TERMINAL_FIXED_ACTIONS_PREVIEW_DIR");
    if (!preview_dir.isEmpty())
    {
        QDir().mkpath(preview_dir);
    }
    for (const auto& page : cases)
    {
        QTreeWidgetItem* selected = nullptr;
        for (int index = 0; index < navigation->topLevelItemCount(); ++index)
        {
            if (navigation->topLevelItem(index)->text(0) == QLatin1String(page.title))
            {
                selected = navigation->topLevelItem(index);
                break;
            }
        }
        if (selected == nullptr)
        {
            return fail("A Settings page was missing from the fixed-footer check.");
        }
        navigation->setCurrentItem(selected);
        auto* apply = page.apply ? dialog.findChild<QPushButton*>(QLatin1String(page.apply)) : nullptr;
        auto* cancel = page.cancel ? dialog.findChild<QPushButton*>(QLatin1String(page.cancel)) : global_buttons->button(QDialogButtonBox::Cancel);
        auto* feedback = page.feedback ? dialog.findChild<QLabel*>(QLatin1String(page.feedback)) : nullptr;
        if (feedback != nullptr)
        {
            feedback->setText(QStringLiteral("TEST feedback: the current draft is retained."));
            feedback->setVisible(true);
        }
        const bool was_enabled = apply != nullptr && apply->isEnabled();
        auto* current_page = pages->currentWidget();
        auto scrolls = current_page->findChildren<QScrollArea*>();
        if (auto* scroll = qobject_cast<QScrollArea*>(current_page))
        {
            scrolls.push_back(scroll);
        }
        // Force overflow even for short forms so both scrollbar endpoints
        // exercise the same fixed-footer contract without adding controls.
        for (auto* scroll : scrolls)
        {
            scroll->widget()->setMinimumHeight(600);
        }
        for (const bool bottom : {false, true})
        {
            static_cast<void>(dialog.grab()); // realize the actual native layout
            if (dialog.height() > 420)
            {
                return fail("A Settings page forced the compact dialog taller than its requested height.");
            }
            for (auto* scroll : scrolls)
            {
                scroll->verticalScrollBar()->setValue(bottom ? scroll->verticalScrollBar()->maximum() : 0);
            }
            static_cast<void>(dialog.grab());
            if (!fully_visible(cancel) || (apply != nullptr && (!fully_visible(apply) || apply->isEnabled() != was_enabled)) ||
                (feedback != nullptr && !fully_visible(feedback)))
            {
                std::fprintf(stderr, "Fixed footer failed on %s at scroll %s\n", page.title, bottom ? "bottom" : "top");
                return fail("Settings actions or Apply feedback moved into scrolling or outside the small dialog.");
            }
            if (!preview_dir.isEmpty())
            {
                auto name = QString::fromLatin1(page.title).toLower().replace(QLatin1Char(' '), QLatin1Char('-'));
                const auto path = preview_dir + QStringLiteral("/settings-") + name + (bottom ? QStringLiteral("-bottom.png") : QStringLiteral("-top.png"));
                if (!dialog.grab().save(path))
                {
                    return fail("Could not save the isolated fixed-footer preview.");
                }
            }
        }
    }
    dialog.reject();
    QApplication::setPalette(saved_palette);
    QApplication::setFont(saved_font);
    return 0;
}

// ONE projection assertion for the V1-02 Exchanges tab: a restored record
// renders with its honest notes and the disk truth reaches the counts line.
int check_exchange_projection()
{
    ExchangeHistoryView view;
    ExchangeHistorySnapshot projection;
    ExchangeRecord restored;
    restored.exchange_id = 7U;
    restored.peer = "N5PWU";
    restored.own_address = "KG7HF";
    restored.confirmed_frequency_hz = 21'096'000U;
    restored.started_utc_ms = 1'795'541'067'000;
    restored.local_origin = true;
    restored.outcome = StationExchangeOutcome::no_response;
    restored.detail = "response timeout";
    restored.restored = true;
    projection.exchanges.push_back(restored);
    projection.persistence.phase = ExchangePersistPhase::load_failed;
    projection.persistence.detail = "rejected and preserved";
    view.apply_snapshot(projection);
    auto* table = view.findChild<QTableWidget*>(QStringLiteral("exchangeHistoryTable"));
    auto* counts = view.findChild<QLabel*>(QStringLiteral("exchangeHistoryCounts"));
    if (table == nullptr || counts == nullptr || table->rowCount() != 1)
    {
        return fail("The exchange projection did not render the restored record.");
    }
    if (table->item(0, 4)->text() != QStringLiteral("No response") || !table->item(0, 6)->text().contains(QStringLiteral("restored")) ||
        !table->item(0, 6)->text().contains(QStringLiteral("response timeout")))
    {
        return fail("The restored exchange row lost its outcome or notes.");
    }
    if (!counts->text().contains(QStringLiteral("rejected and preserved")))
    {
        return fail("The persistence truth did not reach the exchange view.");
    }
    return 0;
}

int check_save_heard_contact()
{
    std::array<QAction*, operator_action_count> actions{};
    {
        // Without the host route the action is ABSENT, never a dead control.
        OperatorWorkspace bare(actions);
        if (bare.findChild<QToolButton*>(QStringLiteral("operatorSaveHeardContact")) != nullptr)
        {
            return fail("The save-to-contacts action appeared without a host route.");
        }
    }
    std::vector<std::string> saved;
    OperatorWorkspace workspace(actions, [&saved](const std::string& address) { saved.push_back(address); });

    OperatorSnapshot snapshot{};
    snapshot.input_name = "test input";
    AleRxObservation individual{};
    individual.sequence = 1U;
    std::snprintf(individual.origin_address.data(), individual.origin_address.size(), "AAA111");
    AleRxObservation allcall{};
    allcall.sequence = 2U;
    std::snprintf(allcall.origin_address.data(), allcall.origin_address.size(), "@?@");
    AleRxObservation incomplete{};
    incomplete.sequence = 3U;
    std::snprintf(incomplete.origin_address.data(), incomplete.origin_address.size(), "CCC333");
    incomplete.frame.emplace();
    incomplete.frame->origin_complete = false;
    snapshot.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(std::vector{individual, allcall, incomplete});
    workspace.set_snapshot(snapshot);

    auto* activity = workspace.findChild<QTableWidget*>(QStringLiteral("operatorActivity"));
    auto* button = workspace.findChild<QToolButton*>(QStringLiteral("operatorSaveHeardContact"));
    if (!activity || activity->rowCount() != 3 || !button)
    {
        return fail("The activity table or save-to-contacts action was not composed.");
    }
    if (button->isEnabled())
    {
        return fail("Save to contacts was enabled with no selection.");
    }
    // The activity renders newest first: row 2 is the oldest observation.
    activity->selectRow(2);
    if (!button->isEnabled())
    {
        return fail("A selected valid individual station did not enable save to contacts.");
    }
    button->click();
    if (saved != std::vector<std::string>{"AAA111"})
    {
        return fail("The save-to-contacts route did not carry the selected reception's address.");
    }
    activity->selectRow(1);
    if (button->isEnabled())
    {
        return fail("An allcall/group origin was offered as a contact.");
    }
    activity->selectRow(0);
    if (button->isEnabled())
    {
        return fail("An incomplete origin was offered as a contact.");
    }
    if (saved.size() != 1U)
    {
        return fail("Selection changes alone must not invoke the save route.");
    }
    return 0;
}

int check_inline_setup_and_recovery()
{
    RecordingCommands commands;
    auto* editor = new AudioSetupView(commands);
    auto* operation = new AudioWorkspace(no_actions(), commands);
    ModuleSetupView page(QStringLiteral("Setup: audio devices"), editor, operation);
    page.resize(1100, 850);
    AudioPanelSnapshot audio{};
    audio.capture_devices = {make_device("input-a", "Input A", AudioDirection::capture), make_device("input-b", "Input B", AudioDirection::capture)};
    audio.actions[static_cast<std::size_t>(AudioPanelAction::refresh_devices)] = {true, {}};
    audio.apply_settings = {false, "Stop scanning before applying devices."};
    editor->update_snapshot(audio);
    operation->set_audio_snapshot(audio);
    page.show();
    page.show_setup();
    QCoreApplication::processEvents();
    if (commands.calls != std::vector<std::string>{"refresh"})
    {
        return fail("Expanding Audio Setup must discover devices once, even when Apply is blocked.");
    }
    auto working = audio;
    working.actions[static_cast<std::size_t>(AudioPanelAction::refresh_devices)] = {false, "Refreshing"};
    editor->update_snapshot(working);
    editor->update_snapshot(audio);
    auto* device = editor->findChild<QComboBox*>(QStringLiteral("audioSettingsCaptureDevice"));
    auto* apply = editor->findChild<QPushButton*>(QStringLiteral("audioSettingsApply"));
    if (!device || !apply || !device->isEnabled() || apply->isEnabled())
    {
        return fail("Completed discovery must restore editing while keeping Apply blocked during scanning.");
    }
    const auto preview = qEnvironmentVariable("TERMINAL_SETUP_PREVIEW_DIR");
    if (!preview.isEmpty())
    {
        QDir{}.mkpath(preview);
        page.grab().save(preview + QStringLiteral("/audio-setup.png"));
    }
    device->setCurrentIndex(2);
    auto* toggle = page.findChild<QToolButton*>(QStringLiteral("moduleSetupToggle"));
    toggle->setChecked(false);
    editor->update_snapshot(audio); // ordinary hidden update must not reset the draft
    toggle->setChecked(true);
    editor->update_snapshot(audio); // the new discovery finishes with Apply still blocked
    if (device->currentText() != QStringLiteral("Input B") || !commands.applied.empty())
    {
        return fail("Collapsing or refreshing Audio setup must retain its draft without applying it.");
    }

    std::array<QAction*, operator_action_count> actions{};
    OperatorWorkspace ale(actions);
    OperatorSnapshot view{};
    view.fault = "PC capture device unavailable";
    view.fault_is_local_input = true;
    ale.set_snapshot(view);
    auto* fault = ale.findChild<QLabel*>(QStringLiteral("operatorFault"));
    if (!fault || fault->isHidden())
    {
        return fail("Local ALE must retain its PC input warning.");
    }
    view.station_on_modem = true;
    ale.set_snapshot(view);
    if (!fault->isHidden())
    {
        return fail("Embedded ALE must not display an unrelated PC input failure.");
    }
    view.fault = "Reporting cleanup needs a retry";
    view.fault_is_local_input = false;
    ale.set_snapshot(view);
    if (fault->isHidden())
    {
        return fail("Embedded ALE must retain non-input cleanup failures.");
    }

    unsigned resumed = 0;
    bool accept = false;
    ale.set_resume_command(
        [&]
        {
            ++resumed;
            return StationCommandResult{accept ? ModuleStatus::ok : ModuleStatus::busy, "Please retry"};
        });
    ModemPanelSnapshot modem{};
    modem.revision = 1;
    modem.running = ModemBackend::embedded;
    modem.holding = true;
    modem.resume = {true, {}};
    ale.set_modem_snapshot(modem);
    auto* recovery = ale.findChild<QFrame*>(QStringLiteral("operatorRecovery"));
    auto* resume = ale.findChild<QToolButton*>(QStringLiteral("operatorResumeStation"));
    if (!recovery || !resume || recovery->isHidden() || !resume->isEnabled())
    {
        return fail("Held embedded ALE must offer Resume station in place.");
    }
    resume->click();
    if (resumed != 1 || !resume->isEnabled())
    {
        return fail("A rejected Resume must remain retryable.");
    }
    accept = true;
    resume->click();
    resume->click();
    if (resumed != 2 || resume->isEnabled())
    {
        return fail("An admitted Resume must wait for updated modem state.");
    }
    modem.revision++;
    modem.holding = false;
    ale.set_modem_snapshot(modem);
    if (!recovery->isHidden())
    {
        return fail("A cleared hold must remove the recovery prompt.");
    }
    modem.revision++;
    modem.holding = true;
    modem.resume = {false, "Connect to the modem first."};
    ale.set_modem_snapshot(modem);
    if (resume->isEnabled() || resume->toolTip().isEmpty())
    {
        return fail("Recovery must honor the modem's gate.");
    }
    return 0;
}

int check_all()
{
    if (const auto result = check_inline_setup_and_recovery(); result != 0)
    {
        return result;
    }
    if (const auto result = check_deferred_station_settings(); result != 0)
    {
        return result;
    }
    if (const auto result = check_save_heard_contact(); result != 0)
    {
        return result;
    }
    if (const auto result = check_exchange_projection(); result != 0)
    {
        return result;
    }
    if (const auto result = check_fixed_settings_actions(); result != 0)
    {
        return result;
    }
    if (const auto result = check_live_levels(); result != 0)
    {
        return result;
    }
    if (const auto result = check_settings_discovery(); result != 0)
    {
        return result;
    }
    if (const auto result = check_workspace_defaults(); result != 0)
    {
        return result;
    }
    if (const auto result = check_workspace_rendering(); result != 0)
    {
        return result;
    }
    if (const auto result = check_workspace_commands(); result != 0)
    {
        return result;
    }
    if (const auto result = check_settings_view(); result != 0)
    {
        return result;
    }
    if (const auto result = check_settings_hardware_level_rows(); result != 0)
    {
        return result;
    }
    if (const auto result = check_operator_route_loss(); result != 0)
    {
        return result;
    }
    if (const auto result = check_operator_demo_scaffold(); result != 0)
    {
        return result;
    }
    if (const auto result = check_station_wiring(); result != 0)
    {
        return result;
    }
    if (const auto result = check_plan_editor(); result != 0)
    {
        return result;
    }
    if (const auto result = check_receive_readiness(); result != 0)
    {
        return result;
    }
    if (const auto result = check_peer_edit_and_typed_captions(); result != 0)
    {
        return result;
    }
    if (const auto result = check_plan_editor_availability(); result != 0)
    {
        return result;
    }
    if (const auto result = check_keyboard_reachability(); result != 0)
    {
        return result;
    }
    if (const auto result = check_settings_dialog_composition(); result != 0)
    {
        return result;
    }
    return check_amd_composer_and_history();
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    int result = 1;
    QTimer::singleShot(0, &app,
                       [&app, &result, argc, argv]
                       {
                           // --grab <dir>: labelled preview/test-data layout
                           // grabs for inspection; otherwise the checks run.
                           result = (argc > 2 && std::strcmp(argv[1], "--grab") == 0)
                                        ? write_preview_grabs(QString::fromLocal8Bit(argv[2]))
                                        : check_all();
                           app.exit(result);
                       });
    static_cast<void>(app.exec());
    return result;
}
