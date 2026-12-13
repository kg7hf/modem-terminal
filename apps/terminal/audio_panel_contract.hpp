/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"
#include "terminal/supervision.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace modem_app::terminal
{

enum class AudioPanelAction : std::uint8_t
{
    refresh_devices,
    open_file,
    start,
    pause_resume,
    stop,
    abort_playback,
    monitor,
    start_recording,
    stop_recording,
    count
};
inline constexpr auto audio_panel_action_count = static_cast<std::size_t>(AudioPanelAction::count);

struct AudioActionState
{
    bool available{};
    std::string reason{};
};

// Device selections are independently optional. Applying a capture selection
// starts continuous input. Playback, monitoring and TX need their own commands.
struct AudioSettingsDraft
{
    AudioSourceKind source_kind{AudioSourceKind::file};
    std::optional<AudioEndpointSelection> capture{};
    std::optional<AudioEndpointSelection> playback{};
    std::optional<AudioEndpointSelection> monitor{};
    std::optional<AudioLevelSetting> capture_level{};
    std::optional<AudioLevelSetting> playback_level{};
};

struct AudioActionResult
{
    ModuleStatus status{ModuleStatus::ok};
    std::string detail{};
};

// Applied host software attenuation: 0 mutes, 10000 is unity. The widget
// keeps its own latest requested position while pending; meter refreshes
// must not overwrite that draft with an older applied level.
struct AudioSoftwareLevelSnapshot
{
    std::uint32_t applied_level{10000U};
    bool pending{};
    AudioActionState adjustment{};
};

enum class AudioFormatTarget : std::uint8_t
{
    capture,
    playback,
    monitor
};
enum class AudioFormatQueryPhase : std::uint8_t
{
    idle,
    pending,
    ready,
    failed
};
struct AudioSupervisionSnapshot
{
    std::vector<HealthSnapshot> activities{};
    std::uint64_t journal_dropped{};
    std::string journal_fault{};
};

struct AudioFormatChoices
{
    AudioDeviceId device{};
    AudioFormatQueryPhase phase{AudioFormatQueryPhase::idle};
    std::vector<AudioFormat> formats{};
    bool truncated{};
    std::string reason{};
};

enum class AudioSubscriberState : std::uint8_t
{
    stopped,
    accepted,
    unavailable,
    incompatible,
    faulted
};
struct AudioSubscriberSnapshot
{
    SubscriptionId id{};
    std::string name{};
    AudioSubscriberState state{AudioSubscriberState::stopped};
    std::string reason{};
    std::uint64_t delivered_frames{};
    std::uint64_t dropped_frames{};
    std::uint64_t gap_events{};
};

enum class AudioMonitorState : std::uint8_t
{
    stopped,
    running,
    busy,
    unavailable,
    faulted
};
struct AudioMonitorSnapshot
{
    AudioMonitorState state{AudioMonitorState::stopped};
    std::uint8_t volume_percent{100U}; // attenuation of monitor copy only
    bool muted{};
    std::string reason{};
    bool level_pending{};
    AudioActionState level_adjustment{};
};

enum class AudioRecordingState : std::uint8_t
{
    stopped,
    starting,
    recording,
    finalizing,
    complete,
    partial,
    faulted
};

struct AudioRecordingSnapshot
{
    AudioRecordingState state{AudioRecordingState::stopped};
    std::optional<std::filesystem::path> path{};
    std::uint64_t committed_frames{};
    std::string detail{};
    std::optional<AudioFormat> format{};
};

// Owned control/view records. Lists are capped by audio_max_devices/formats/
// subscribers; overflow is explicit, never silent. Format choices are keyed by
// the queried draft endpoint, not the applied settings. Widgets display only
// the matching device's result; supports() is still authoritative at Apply.
// Missing actual format/meter means unknown/unavailable, never a made-up value.
struct AudioPanelSnapshot
{
    std::uint64_t revision{};
    std::uint64_t settings_revision{};
    AudioSettingsDraft settings{};
    std::vector<AudioDeviceDescriptor> capture_devices{};
    std::vector<AudioDeviceDescriptor> playback_devices{};
    AudioFormatChoices capture_formats{};
    AudioFormatChoices playback_formats{};
    AudioFormatChoices monitor_formats{};
    bool devices_truncated{};
    AudioSourceKind source_kind{AudioSourceKind::file};
    std::string source_name{};
    std::optional<std::filesystem::path> file_path{};
    std::optional<AudioFormat> original_file_format{};
    std::optional<std::uint64_t> total_file_frames{};
    AudioInputSnapshot input{};
    AudioNativeSnapshot native{};
    std::vector<AudioSubscriberSnapshot> subscribers{};
    std::optional<AudioPlaybackProgress> playback{};
    std::string playback_owner{};
    std::optional<AudioHardwareLevel> capture_level{};
    std::optional<AudioHardwareLevel> playback_level{};
    AudioMonitorSnapshot monitor{};
    AudioRecordingSnapshot recording{};
    AudioSoftwareLevelSnapshot rx_software_level{};
    AudioSoftwareLevelSnapshot tx_software_level{};
    // Live ALE's adjusted private copy only. input.meter remains raw capture;
    // attenuation cannot undo clipping already present in the raw samples.
    // TX's existing playback->meter measures submitted PCM after scaling.
    std::optional<AudioMeter> adjusted_rx_meter{};
    std::string status{};
    std::string fault{};
    std::array<AudioActionState, audio_panel_action_count> actions{};
    AudioActionState apply_settings{};
    // Device recovery (V1-01): the host's own words for where it stands, the
    // explicit Reconnect, the recoveries so far and the last failure, kept
    // after a recovery. The saved selection never changes on its own.
    std::string recovery{};
    AudioActionState reconnect{};
    std::uint64_t recoveries{};
    std::string last_recovery_failure{};
    bool output_unavailable{}; // receiving without the configured outputs

    [[nodiscard]] const AudioActionState& action(AudioPanelAction value) const noexcept { return actions[static_cast<std::size_t>(value)]; }
};

// Borrowed host controller, never a DLL interface or device callback. It
// outlives its widgets; widgets do not retain provider pointers. Methods admit
// bounded commands; resulting state/faults arrive in copied snapshots. The host
// rechecks scope and availability before side effects. A stale settings draft
// is rejected, not applied to the new source. Cancel simply drops the draft.
class AudioPanelCommands
{
public:
    [[nodiscard]] virtual AudioActionResult refresh_devices() = 0;
    // Queries the draft endpoint asynchronously, without Apply/open. Results
    // replace only the requested target's keyed AudioFormatChoices snapshot.
    [[nodiscard]] virtual AudioActionResult request_formats(AudioFormatTarget target, const AudioDeviceId& device) = 0;
    [[nodiscard]] virtual AudioActionResult apply_settings(std::uint64_t expected_revision, const AudioSettingsDraft& draft) = 0;
    [[nodiscard]] virtual AudioActionResult open_file(const std::filesystem::path& absolute_path) = 0;
    [[nodiscard]] virtual AudioActionResult start() = 0;
    [[nodiscard]] virtual AudioActionResult pause_resume(AudioSourceStamp source) = 0;
    [[nodiscard]] virtual AudioActionResult stop() = 0;
    [[nodiscard]] virtual AudioActionResult route_subscriber(AudioSourceStamp source, SubscriptionId subscriber, bool enabled) = 0;
    [[nodiscard]] virtual AudioActionResult abort_playback(AudioPlaybackToken token) = 0;
    [[nodiscard]] virtual AudioActionResult set_monitor(AudioSourceStamp source, bool enabled) = 0;
    // Reopen the selected endpoints now (checked Stop first when receiving),
    // with a fresh retry budget. It never restores transmit authority.
    [[nodiscard]] virtual AudioActionResult reconnect() { return {ModuleStatus::unsupported, "Reconnect is not available here."}; }
    // An independent session preference. Changing it does not start or stop listening.
    [[nodiscard]] virtual AudioActionResult set_monitor_level(std::uint8_t volume_percent, bool muted) = 0;
    [[nodiscard]] virtual AudioActionResult start_recording(AudioSourceStamp source, const std::filesystem::path& destination) = 0;
    [[nodiscard]] virtual AudioActionResult stop_recording() = 0;
    // Live ALE only: scope is input.source plus the current ALE route row.
    // The level can be prepared before the route has joined the live source.
    // Capture, recording, other subscribers and hardware levels are unchanged.
    [[nodiscard]] virtual AudioActionResult set_rx_software_level(AudioSourceStamp, SubscriptionId, std::uint32_t)
    {
        return {ModuleStatus::unavailable, "Live ALE software level is unavailable."};
    }
    // Scope is native.playback_stream, the opened modem output configuration.
    // Applies during TX from subsequent submits; queued PCM may retain the
    // previous level. Monitor output, PTT and endpoint lifetime are unchanged.
    [[nodiscard]] virtual AudioActionResult set_tx_software_level(std::uint64_t, std::uint32_t)
    {
        return {ModuleStatus::unavailable, "Modem output software level is unavailable."};
    }

protected:
    ~AudioPanelCommands() = default;
};

} // namespace modem_app::terminal
