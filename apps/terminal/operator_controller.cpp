/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "operator_controller.hpp"

#include "answer_policy_store.hpp"
#include "audio_settings_store.hpp"
#include "framework/host_supervision.hpp"
#include "logging_settings_store.hpp"
#include "modem_backend_store.hpp"
#include "operator_log_records.hpp"
#include "radio_models.hpp"
#include "radio_session.hpp"
#include "radio_settings_store.hpp"
#include "reception_history.hpp"
#include "reporting_service.hpp"
#include "reporting_settings_store.hpp"
#include "station_session.hpp"
#include "modem_panel_projection.hpp"
#include "station_runtime.hpp"
#include "station_settings_store.hpp"
#include "supervision_journal.hpp"

#include "audio_monitor.hpp"
#include "audio_recovery.hpp"
#include "identity.hpp"
#include "live_audio_route.hpp"

#include "modem/m141/orderwire/ale_orderwire.hpp"
#include "modem/m141/words/ale_address.hpp"
#include "native_audio_session.hpp"
#include "replay_session.hpp"
#include "recording_collection.hpp"
#include "recording_settings_store.hpp"
#include "shared/station/station_profile_store.hpp"
#include "shared/ale/station_profile.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace modem_app::terminal
{


namespace
{

constexpr std::size_t station_address_limit = 15U;
constexpr std::size_t profile_name_limit = 63U;
constexpr auto recording_close_wait = std::chrono::seconds{2};
constexpr auto software_level_save_delay = std::chrono::milliseconds{500};
constexpr auto logging_poll_interval = std::chrono::milliseconds{100};
constexpr auto logging_close_wait = std::chrono::seconds{2};
// A request in flight ends within its own 15 s total timeout after Stop.
constexpr auto reporting_poll_interval = std::chrono::milliseconds{20};
constexpr auto reporting_close_wait = std::chrono::seconds{20};

// The reporting service's port, bound to one HTTP client module and session
// in the control worker's registry. Only that worker calls it.
class RegistryReportingPort final : public ReportingPort
{
public:
    void bind(ModuleRegistry& registry, ModuleId module, SessionStamp session) noexcept
    {
        mRegistry = &registry;
        mModule = module;
        mSession = session;
    }
    ModuleResult<HttpTicket> submit(const HttpPostRequest& request) noexcept override
    {
        return mRegistry == nullptr ? std::unexpected{ModuleStatus::unavailable} : mRegistry->submit_http(mModule, mSession, request);
    }
    ModuleResult<std::optional<HttpCompletion>> poll() noexcept override
    {
        return mRegistry == nullptr ? std::unexpected{ModuleStatus::unavailable} : mRegistry->poll_http(mModule, mSession);
    }
    ModuleResult<HttpClientFinal> close() noexcept override
    {
        return mRegistry == nullptr ? std::unexpected{ModuleStatus::unavailable} : mRegistry->close_http(mModule, mSession);
    }

private:
    ModuleRegistry* mRegistry{};
    ModuleId mModule{};
    SessionStamp mSession{};
};
constexpr std::size_t logging_display_capacity = 128U;

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticRecord;

LogRecord module_log_record(const DiagnosticRecord& record) noexcept
{
    return {
        .control_time_us = record.control_time_us,
        .sample_position = record.sample_position,
        .session = record.session,
        .request = record.request,
        .message_id = record.message_id,
        .level = static_cast<LogLevel>(record.level),
        .category = static_cast<LogCategory>(record.category),
        .sample_position_valid = record.sample_position_valid,
        .message = record.message,
    };
}

DiagnosticRecord display_log_record(const LogRecord& record) noexcept
{
    return {
        .sequence = record.sequence,
        .control_time_us = record.control_time_us,
        .sample_position = record.sample_position,
        .session = record.session,
        .request = record.request,
        .message_id = record.message_id,
        .level = static_cast<DiagnosticLevel>(record.level),
        .category = static_cast<DiagnosticCategory>(record.category),
        .sample_position_valid = record.sample_position_valid,
        .message = record.message,
    };
}

bool inactive(OperatorPhase phase) noexcept
{
    return phase == OperatorPhase::idle || phase == OperatorPhase::completed || phase == OperatorPhase::stopped || phase == OperatorPhase::faulted;
}

bool stoppable(OperatorPhase phase) noexcept
{
    return phase == OperatorPhase::opening || phase == OperatorPhase::replaying || phase == OperatorPhase::receiving || phase == OperatorPhase::paused || phase == OperatorPhase::stop_retry;
}

bool valid_address(std::string_view address) noexcept
{
    return !address.empty() && address.size() <= station_address_limit && std::ranges::all_of(address, ::modem::m141::ale_is_basic38_alnum);
}

std::string_view settings_error(const StationDraft& draft) noexcept
{
    const auto forbidden = [](unsigned char byte) { return byte < ' ' || byte == 127U; };
    const auto nonblank = [](char byte) { return byte != ' '; };
    if (draft.profile_name.size() > profile_name_limit || std::ranges::any_of(draft.profile_name, forbidden) || !std::ranges::any_of(draft.profile_name, nonblank))
    {
        return "Enter a profile name from 1 to 63 UTF-8 bytes.";
    }
    if (!valid_address(draft.own_address))
    {
        return "Enter an individual ALE address of 1 to 15 uppercase letters or digits.";
    }
    if (draft.sounding_duration_s < ::modem::m141::ale_min_sounding_duration_s || draft.sounding_duration_s > ::modem::m141::ale_max_sounding_duration_s)
    {
        return "Enter a sounding duration from 5 to 60 seconds.";
    }
    if (!::modem::m141::valid_ale_call_scan_duration_s(draft.call_scan_duration_s))
    {
        return "Enter a call scan time from 5 to 60 seconds.";
    }
    if (draft.link_timeout_s > station_max_link_timeout_s)
    {
        return "Enter a link timeout from 1 to 3600 seconds, or switch it off.";
    }
    return draft.declared_frequency_hz == 0U ? "Enter a positive recording frequency or leave it blank." : "";
}

std::string describe_error(const ReplaySession& replay, ModuleStatus status)
{
    const auto diagnostics = replay.diagnostics();
    std::string message{replay.stage()};
    message += ": ";
    if (diagnostics.native_load_error.front() != '\0')
    {
        message += diagnostics.native_load_error.data();
    }
    else if (diagnostics.last.text.front() != '\0')
    {
        message += diagnostics.last.text.data();
    }
    else
    {
        switch (status)
        {
        case ModuleStatus::invalid:
            message += "Invalid recording or replay configuration.";
            break;
        case ModuleStatus::unsupported:
        case ModuleStatus::incompatible:
            message += "The selected module is incompatible with replay.";
            break;
        case ModuleStatus::unavailable:
            message += "The requested replay resource is unavailable.";
            break;
        case ModuleStatus::busy:
            message += "The replay resource still has pending work.";
            break;
        default:
            message += "Replay operation failed.";
            break;
        }
    }
    return message;
}

AudioActionResult action_result(ModuleStatus status, std::string_view failure)
{
    return {status, status == ModuleStatus::ok ? std::string{} : std::string{failure}};
}

bool has_endpoints(const AudioSettingsDraft& draft) noexcept
{
    return draft.capture.has_value() || draft.playback.has_value() || draft.monitor.has_value();
}

bool same_level(const std::optional<AudioLevelSetting>& first, const std::optional<AudioLevelSetting>& second) noexcept
{
    return first.has_value() == second.has_value() &&
           (!first || (first->unit == second->unit && first->value == second->value));
}

bool same_output_settings(const AudioSettingsDraft& first, const AudioSettingsDraft& second) noexcept
{
    return first.playback == second.playback && first.monitor == second.monitor && same_level(first.playback_level, second.playback_level);
}

NativeAudioConfiguration selections(const AudioSettingsDraft& draft) noexcept
{
    return {.capture = draft.capture, .playback = draft.playback, .monitor = draft.monitor};
}

std::string_view audio_error(ModuleStatus status) noexcept
{
    switch (status)
    {
    case ModuleStatus::invalid: return "Invalid Audio device, format or control value.";
    case ModuleStatus::unsupported: return "The device does not support the selected Audio configuration.";
    case ModuleStatus::unavailable: return "The requested Audio device or provider is unavailable.";
    case ModuleStatus::busy: return "Audio has another operation in progress.";
    case ModuleStatus::stale: return "The selected Audio stream or configuration has changed.";
    case ModuleStatus::incompatible: return "The installed native Audio provider is incompatible.";
    default: return "The native Audio operation failed.";
    }
}

AudioStreamPhase audio_phase(OperatorPhase phase) noexcept
{
    switch (phase)
    {
    case OperatorPhase::opening: return AudioStreamPhase::starting;
    case OperatorPhase::replaying:
    case OperatorPhase::receiving: return AudioStreamPhase::running;
    case OperatorPhase::paused: return AudioStreamPhase::paused;
    case OperatorPhase::stopping: return AudioStreamPhase::stopping;
    case OperatorPhase::completed: return AudioStreamPhase::eof;
    case OperatorPhase::stop_retry: return AudioStreamPhase::cleanup_pending;
    case OperatorPhase::faulted: return AudioStreamPhase::faulted;
    default: return AudioStreamPhase::stopped;
    }
}

} // namespace

struct OperatorController::State
{
    struct StationWork
    {
        StationAction action{};
        std::uint64_t scope{};
        std::string peer{};
        bool request_lqa{};
        std::string message{};
        std::uint32_t call_scan_duration_s{};
        std::optional<StationPlanDraft> plan{};
    };

    struct RadioWork
    {
        RadioPanelAction action{};
        std::optional<std::uint64_t> frequency{};
        RadioSetupDraft setup{};
    };

    struct OpenRequest
    {
        std::filesystem::path path;
        StationDraft station;
        bool ale{};
    };

    struct RefreshDevices
    {
        AudioSettingsDraft settings{};
    };

    struct QueryFormats
    {
        AudioFormatTarget target{};
        AudioDeviceId device{};
    };

    struct ApplyAudio
    {
        std::uint64_t revision{};
        AudioSettingsDraft settings{};
        bool cancel_restart{};
        bool clears_capture{};
    };

    struct StartNative
    {
        AudioSettingsDraft settings{};
        StationDraft station{};
        bool source_restarted{};
        std::optional<AudioRecoveryAttempt> attempt{}; // a recovery's reopen, never an operator start
    };

    struct ChangeMonitor
    {
        AudioSourceStamp source{};
        bool enabled{};
    };

    struct MonitorLevel
    {
        std::uint8_t volume{};
        bool muted{};
    };

    struct AbortOutput
    {
        AudioPlaybackToken token{};
    };

    struct RouteSubscriber
    {
        AudioSourceStamp source{};
        SubscriptionId subscriber{};
        bool enabled{};
        bool rebind_identity{};
    };

    struct StartRecording
    {
        RecordingStartRequest request{};
        std::optional<AudioFormat> rx_format{};
        std::optional<AudioFormat> tx_format{};
    };

    struct StopRecording
    {
    };

    using AudioWork = std::variant<RefreshDevices, QueryFormats, ApplyAudio, StartNative, ChangeMonitor, AbortOutput, RouteSubscriber,
                                   StartRecording, StopRecording>;

    struct RxSoftwareLevel
    {
        AudioSourceStamp source{};
        SubscriptionId subscriber{};
        std::uint32_t level{};
    };
    struct TxSoftwareLevel
    {
        std::uint64_t stream{};
        std::uint32_t level{};
    };

    State(OperatorProviders selected, std::chrono::milliseconds interval) : providers{std::move(selected)}, block_interval{interval}
    {
        view.status = "Idle";
        view.revision = 1U;
        audio.settings_revision = 1U;
        restore_station_preferences();
        restore_ale_operator_tools();
        if (const auto direction = load_recording_direction(providers.recording_settings); direction)
        {
            recording.direction = *direction;
        }
        else
        {
            recording.settings_warning = "The saved Recording choice could not be loaded. Select RX, TX or Both to save it again.";
        }
        logging_view.revision = 1U;
        logging_view.status = providers.logging.empty() ? "Logging provider unavailable." : "Loading logging provider.";
        logging_view.apply_reason = logging_view.status;
        if (const auto settings = load_logging_settings(providers.logging_settings); settings)
        {
            logging_view.settings = settings.value();
        }
        else
        {
            logging_settings_fault = "Saved Logging preferences could not be loaded. Review the Logging settings.";
            logging_view.error = logging_settings_fault;
        }
        if (const auto settings = load_reporting_settings(providers.reporting_settings); settings)
        {
            reporting.apply_settings(settings.value());
        }
        else
        {
            reporting_settings_fault = "Saved Reporting preferences could not be loaded. Review the Reporting settings.";
        }
        // The automatic-answer preference: a load failure keeps the DEFAULT
        // (answer ON, the behavior every profile already had) and leaves the
        // saved file alone - restoring configuration never arms anything, and
        // a broken file is corrected only by the operator saving again. The
        // failure is SAID, never silent: the Settings open shows it beside
        // the preference it could not restore.
        if (const auto policy = load_answer_policy(providers.answer_policy); policy)
        {
            answer_policy_view = policy.value();
        }
        else
        {
            answer_policy_fault = "The saved automatic-answer preference could not be loaded; using the default (answer ON). Save it again to repair the file.";
        }
        if (!embedded_now)
        {
            pending_answer_policy = answer_policy_view;
        }
        const auto backend = providers.modem_backend_loaded ? *providers.modem_backend_loaded : load_modem_backend(providers.modem_backend);
        modem_saved = backend.settings;
        modem_settings_error = backend.error.empty() ? std::string{} : backend.error + " Using the default choice: this PC. Save the choice again to repair it.";
        if (const auto permission = load_tx_permission(providers.tx_permission); permission)
        {
            initial_tx_permission = permission.value().enabled;
        }
        else
        {
            initial_tx_permission = false;
            tx_permission_fault = "Saved TX permission could not be read. TX is disabled until a selection is saved.";
        }
        if (providers.network.empty())
        {
            static_cast<void>(reporting.transport_absent("The network provider is not part of this package."));
        }
        const auto saved = load_audio_settings(providers.audio_settings);
        if (saved)
        {
            apply_audio_settings(saved->settings);
            audio.rx_software_level.applied_level = saved->levels.rx;
            audio.tx_software_level.applied_level = saved->levels.tx;
            audio.monitor.volume_percent = saved->monitor.volume_percent;
            audio.monitor.muted = saved->monitor.muted;
            monitor.set_volume(saved->monitor.volume_percent, saved->monitor.muted);
            audio.status = "Saved Audio settings loaded";
            if (saved->settings.capture)
            {
                queue_native_start(saved->settings, false);
            }
        }
        else if (saved.error() != ModuleStatus::empty)
        {
            audio.fault = "Saved Audio settings could not be loaded. Review the Audio settings.";
        }
        view.source_diagnostics.reserve(operator_source_diagnostic_capacity);
    }

    void restore_station_preferences()
    {
        if (!providers.station_settings.empty())
        {
            std::error_code stat_error;
            if (std::filesystem::exists(providers.station_settings, stat_error))
            {
                if (auto saved = load_station_draft(providers.station_settings); saved)
                {
                    view.station = std::move(saved.value());
                }
                else
                {
                    view.station_settings_warning = "Saved ALE station identity could not be loaded. Review the ALE station settings.";
                }
            }
            else if (stat_error)
            {
                view.station_settings_warning = "Saved ALE station identity could not be read. Review the ALE station settings.";
            }
        }
        if (auto saved = load_radio_settings(providers.radio_settings); saved)
        {
            radio_view.setup = std::move(*saved);
            radio_view.simulated = radio_view.setup.device == "fake-civ-radio";
        }
        else if (saved.error() != ModuleStatus::empty)
        {
            radio_detail = "Saved Radio setup could not be loaded. Review the Radio settings.";
        }
    }

    void restore_ale_operator_tools()
    {
        if (auto contacts = load_contact_directory(providers.contact_directory); contacts)
        {
            tools.contacts = std::move(contacts.value());
        }
        else
        {
            tools.contact_warning = "Saved ALE contacts could not be loaded. Review the file before applying changes.";
        }
        if (auto presets = load_amd_presets(providers.amd_presets); presets)
        {
            tools.presets = std::move(presets.value());
        }
        else
        {
            tools.preset_warning = "Saved AMD presets could not be loaded. Review the file before applying changes.";
        }
    }

    void select_file(std::filesystem::path absolute_path)
    {
        const auto filename = replay_path_utf8(absolute_path.filename());
        audio.file_path = std::move(absolute_path);
        audio.source_name = filename.value_or(std::string{});
        audio.source_kind = AudioSourceKind::file;
        audio.input = {};
        audio.total_file_frames.reset();
        audio.original_file_format.reset();
        audio.subscribers.clear();
        ++view.revision;
    }

    ModuleStatus queue_file_start(std::filesystem::path absolute_path, bool require_ale)
    {
        if (!inactive(view.phase) || closing || audio_control_pending())
        {
            return ModuleStatus::busy;
        }
        if (audio.settings.capture || (require_ale && view.station.own_address.empty()))
        {
            return ModuleStatus::unavailable;
        }
        select_file(absolute_path);
        pending_open.emplace(OpenRequest{std::move(absolute_path), view.station, require_ale || ale_enabled});
        after_stop = OperatorPhase::stopped;
        source_fault.clear();
        audio.fault.clear();
        view.phase = OperatorPhase::opening;
        view.providers = ProviderState::loading;
        view.status = "Opening recording";
        view.fault.clear();
        ++view.revision;
        return ModuleStatus::ok;
    }

    bool audio_control_pending() const noexcept
    {
        return pending_audio.has_value() || audio_working || preferences_saving;
    }

    bool can_configure_audio() const noexcept
    {
        return inactive(view.phase) && !closing && !audio_control_pending();
    }

    bool can_edit_audio() const noexcept
    {
        return (inactive(view.phase) || view.phase == OperatorPhase::receiving) && !closing && !audio_control_pending();
    }

    bool can_clear_pending_capture() const noexcept
    {
        return view.phase == OperatorPhase::stop_retry && capture_change && !closing && !audio_control_pending();
    }

    void apply_audio_settings(const AudioSettingsDraft& draft)
    {
        auto settings = draft;
        settings.source_kind = settings.capture ? AudioSourceKind::device : AudioSourceKind::file;
        audio.settings = settings;
        if (audio.source_kind != settings.source_kind)
        {
            audio.input = {};
            audio.source_name.clear();
            audio.subscribers.clear();
        }
        audio.source_kind = settings.source_kind;
        audio.fault.clear();
        audio.status = "Audio settings applied";
        ++audio.settings_revision;
        ++view.revision;
    }

    static AudioFormatChoices discover_formats(NativeAudioSession& native, AudioDirection direction, const AudioDeviceId& device)
    {
        AudioFormatChoices choices{.device = device};
        choices.formats.resize(audio_max_formats);
        const auto listed = native.formats(direction, device, choices.formats);
        if (!listed)
        {
            choices.phase = AudioFormatQueryPhase::failed;
            choices.formats.clear();
            choices.reason = audio_error(listed.error());
            return choices;
        }
        choices.formats.resize(listed->count);
        choices.phase = AudioFormatQueryPhase::ready;
        choices.truncated = listed->truncated;
        return choices;
    }

    void refresh_audio_devices(NativeAudioSession& native, const AudioSettingsDraft& requested)
    {
        std::vector<AudioDeviceDescriptor> capture(audio_max_devices);
        std::vector<AudioDeviceDescriptor> playback(audio_max_devices);
        const auto input = native.enumerate(AudioDirection::capture, capture);
        const auto output = input ? native.enumerate(AudioDirection::playback, playback) : ModuleResult<AudioListResult>{std::unexpected(input.error())};
        if (!input || !output)
        {
            const std::lock_guard lock{mutex};
            audio.fault = audio_error(output.error());
            return;
        }

        const auto choices_for = [&native](AudioDirection direction, const std::optional<AudioEndpointSelection>& endpoint)
        {
            return endpoint ? discover_formats(native, direction, endpoint->device) : AudioFormatChoices{};
        };
        auto capture_formats = choices_for(AudioDirection::capture, requested.capture);
        auto playback_formats = choices_for(AudioDirection::playback, requested.playback);
        auto monitor_formats = requested.playback && requested.monitor && requested.playback->device == requested.monitor->device
            ? playback_formats : choices_for(AudioDirection::playback, requested.monitor);

        capture.resize(input->count);
        playback.resize(output->count);
        const std::lock_guard lock{mutex};
        audio.capture_devices = std::move(capture);
        audio.playback_devices = std::move(playback);
        audio.capture_formats = std::move(capture_formats);
        audio.playback_formats = std::move(playback_formats);
        audio.monitor_formats = std::move(monitor_formats);
        audio.devices_truncated = input->truncated || output->truncated;
        audio.status = "Audio devices refreshed";
        audio.fault.clear();
    }

    void query_audio_formats(NativeAudioSession& native, const QueryFormats& request)
    {
        const auto direction = request.target == AudioFormatTarget::capture ? AudioDirection::capture : AudioDirection::playback;
        auto choices = discover_formats(native, direction, request.device);
        const std::lock_guard lock{mutex};
        format_choices(request.target) = std::move(choices);
    }

    void validate_audio_settings(NativeAudioSession& native, const ApplyAudio& request)
    {
        AudioSoftwareLevels levels;
        AudioMonitorPreferences monitor_preferences;
        const auto allowed = request.clears_capture || !has_endpoints(request.settings) ? ModuleStatus::ok : native.validate(selections(request.settings));
        {
            const std::lock_guard lock{mutex};
            if (request.revision != audio.settings_revision || closing || stop_pending)
            {
                return;
            }
            if (allowed != ModuleStatus::ok)
            {
                audio.fault = audio_error(allowed);
                return;
            }
            levels = applied_software_levels();
            monitor_preferences = applied_monitor_preferences();
        }
        const auto saved = save_audio_settings(providers.audio_settings, request.settings, levels, monitor_preferences);
        const std::lock_guard lock{mutex};
        if (saved != ModuleStatus::ok)
        {
            audio.fault = "Audio settings could not be saved. The previous selection is unchanged.";
            return;
        }
        software_levels_dirty = false;
        software_level_save_due.reset();
        if (!request.settings.capture)
        {
            cancel_audio_recovery(); // the input was cleared: nothing left to recover
        }
        const bool receiving = view.phase == OperatorPhase::receiving;
        const bool changed = request.settings.capture != audio.settings.capture ||
                             !same_level(request.settings.capture_level, audio.settings.capture_level) ||
                             !same_output_settings(request.settings, audio.settings);
        apply_audio_settings(request.settings);

        if (request.cancel_restart)
        {
            capture_change = request.settings;
            return;
        }
        if (closing || stop_pending)
        {
            return;
        }
        if (receiving && changed)
        {
            capture_change = request.settings;
            after_stop = OperatorPhase::stopped;
            source_fault.clear();
            queue_stop(StationStopCause::operator_stop);
            view.status = request.settings.capture ? "Switching sound-card input" : "Clearing sound-card input";
        }
        else if (!receiving && request.settings.capture)
        {
            queue_native_start(request.settings, false);
        }
    }

    AudioFormatChoices& format_choices(AudioFormatTarget target) noexcept
    {
        switch (target)
        {
        case AudioFormatTarget::capture: return audio.capture_formats;
        case AudioFormatTarget::playback: return audio.playback_formats;
        case AudioFormatTarget::monitor: return audio.monitor_formats;
        }
        return audio.capture_formats;
    }

    void queue_stop(StationStopCause cause) noexcept
    {
        pending_open.reset();
        if (pending_audio && std::holds_alternative<StartRecording>(*pending_audio))
        {
            audio.recording = {};
            recording.tx = {};
        }
        if (pending_audio)
        {
            if (const auto* query = std::get_if<QueryFormats>(&*pending_audio))
            {
                auto& choice = format_choices(query->target);
                choice.phase = AudioFormatQueryPhase::failed;
                choice.reason = "The Audio query was cancelled by Stop.";
            }
            pending_audio.reset();
        }
        pause_pending = false;
        stop_cause = stop_cause.value_or(cause); // Retain the initiator through checked cleanup.
        stop_pending = true;
        view.phase = OperatorPhase::stopping;
        view.status = audio.source_kind == AudioSourceKind::device ? "Stopping Audio" : "Stopping replay";
        ++view.revision;
    }

    void start(ReplaySession& replay, const OpenRequest& request, std::optional<SessionStamp>& current)
    {
        const auto path = replay_path_utf8(request.path);
        if (!path || path->size() > file_audio_path_max_bytes)
        {
            fault("Use a recording path that fits within the file audio provider's 511 UTF-8 byte limit.");
            return;
        }
        const auto identity = replay_path_utf8(request.path.filename());
        if (!identity || identity->size() >= AleRxObservation{}.input_identity.size())
        {
            fault("The recording name cannot be represented in the replay profile.");
            return;
        }
        const auto& station = request.station;
        const auto profile = !request.ale || station.own_address.empty()
            ? std::optional<AleRxProfile>{} : AleRxProfile{station.own_address, *identity, "recording", station.declared_frequency_hz};
        const auto started = replay.start({providers.audio, providers.ale, request.path}, profile);
        if (!started)
        {
            fault(describe_error(replay, started.error()));
            return;
        }

        current = *started;
        {
            // The replay is the one producer now; its previews never send.
            const std::lock_guard lock{mutex};
            reporting.begin_producer(*started);
        }
        const auto input = replay.input_snapshot(*started);
        const auto total = replay.total_file_frames(*started);
        if (!input || !total)
        {
            fault("Audio input metadata is unavailable after Start.");
            return;
        }
        const std::lock_guard lock{mutex};
        audio.input = *input;
        audio.total_file_frames = *total;
        audio.original_file_format = input->actual_format;
        if (!station.own_address.empty())
        {
            const auto route = profile ? replay.ale_audio_subscription() : SubscriptionId{detail::issue_identity()};
            audio.subscribers.push_back({.id = route, .name = "2G ALE",
                                         .state = profile ? AudioSubscriberState::accepted : AudioSubscriberState::stopped});
        }
        view.replay_station = profile ? std::optional{station} : std::nullopt;
        view.session = current;
        view.live_input = false;
        view.input_name = *identity;
        view.processed_frames = 0U;
        view.dropped_observations = 0U;
        view.providers = profile ? ProviderState::replay_pair : ProviderState::file_input;
        if (!stop_pending)
        {
            view.phase = OperatorPhase::replaying;
            view.status = "Replaying recording";
        }
        ++view.revision;
    }

    void queue_native_start(const AudioSettingsDraft& settings, bool source_restarted, std::optional<AudioRecoveryAttempt> attempt = std::nullopt)
    {
        pending_audio.emplace(StartNative{settings, view.station, source_restarted, attempt});
        after_stop = OperatorPhase::stopped;
        source_fault.clear();
        audio.fault.clear();
        view.fault.clear();
        view.phase = OperatorPhase::opening;
        view.providers = ProviderState::loading;
        view.status = "Opening native Audio";
        ++view.revision;
    }

    void start_native(NativeAudioSession& native, LiveAleRoute& route, const StartNative& request)
    {
        if (request.attempt)
        {
            const std::lock_guard lock{mutex};
            if (!audio_recovery.accept(request.attempt->generation))
            {
                // A newer Stop, Apply or Reconnect superseded this reopen.
                view.phase = OperatorPhase::stopped;
                view.providers = ProviderState::none;
                view.status = "Audio stopped";
                ++view.revision;
                return;
            }
        }
        const auto& settings = request.settings;
        {
            // Every fatal branch of this start reports the attempt (the open,
            // the persisted hardware levels, the route); success clears it.
            const std::lock_guard lock{mutex};
            recovery_failed_attempt = request.attempt;
        }
        if (const auto status = native.start(selections(settings), request.source_restarted); status != ModuleStatus::ok)
        {
            fault(std::string{audio_error(status)});
            return;
        }

        const auto apply_level = [&native](AudioDirection direction, const std::optional<AudioLevelSetting>& requested)
        {
            return requested ? native.set_level(direction, *requested) : native.level(direction);
        };
        const auto capture_level = apply_level(AudioDirection::capture, settings.capture_level);
        const auto playback_level = apply_level(AudioDirection::playback, settings.playback_level);
        if ((settings.capture_level && !capture_level) || (settings.playback_level && !playback_level))
        {
            fault("The selected Audio device did not apply its requested hardware level.");
            return;
        }

        std::string identity = settings.capture->device.value.data();
        {
            const std::lock_guard lock{mutex};
            const auto selected = std::ranges::find(audio.capture_devices, settings.capture->device, &AudioDeviceDescriptor::id);
            if (selected != audio.capture_devices.end())
            {
                const auto end = std::ranges::find(selected->name, '\0');
                identity.assign(selected->name.begin(), end);
            }
        }
        // Display full endpoint metadata in Audio. The bounded ALE identity
        // falls back to a stable description if that metadata cannot fit.
        const auto route_identity = ale_input_identity(identity);
        const auto started = !ale_enabled || request.station.own_address.empty() ? ModuleStatus::ok :
            route.start(native, providers.ale, {request.station.own_address, route_identity, "sound card"});

        const std::lock_guard lock{mutex};
        audio.input = native.input();
        audio.native = native.endpoints();
        audio.capture_level = capture_level ? std::optional{*capture_level} : std::nullopt;
        audio.playback_level = playback_level ? std::optional{*playback_level} : std::nullopt;
        audio.source_name = identity;
        audio.subscribers.clear();
        audio.subscribers.push_back({.id = {detail::issue_identity()}, .name = "2G ALE"});
        publish_live_route(route, started, ale_enabled, request.station);
        view.session = native.input().source.session;
        view.live_input = true;
        view.input_name = identity;
        view.processed_frames = 0U;
        view.dropped_observations = 0U;
        live_sequence_base = 0U;
        last_live_sequence = 0U;
        auto displayed_station = request.station;
        displayed_station.declared_frequency_hz.reset();
        view.replay_station = std::move(displayed_station);
        view.providers = ProviderState::native_audio;
        if (!stop_pending)
        {
            view.phase = OperatorPhase::receiving;
            view.status = request.attempt ? "Reopened native Audio; waiting for audio" : "Receiving native Audio";
        }
        const auto now = AudioRecoveryPolicy::Clock::now();
        recovery_failed_attempt.reset();
        if (request.attempt)
        {
            audio_recovery.opened(*request.attempt, audio.input.delivered_frames, now);
        }
        else
        {
            audio_recovery.started(audio.input.delivered_frames, settings.playback.has_value() || settings.monitor.has_value(), now);
        }
        ++view.revision;
    }

    // The checked Stop that a lost capture needs, marked so that its cleanup
    // feeds the recovery policy. Called under the view lock.
    void capture_lost_locked(std::string message)
    {
        // The scan intent is taken from the station state published before
        // the loss: the receive route may stop the scan by itself at the
        // discontinuity before the checked Stop runs. A manual hold is the
        // operator's and is not resumed.
        // Once per recovery episode: a reopen that fails verification or flaps
        // before the scan resumed keeps the intent of the original loss.
        const bool new_episode = !recovery_capture_fault && audio_recovery.phase() == AudioRecoveryPhase::running && !scan_resume_deadline;
        if (new_episode)
        {
            const auto phase = station_view.scan;
            scan_resume_wanted = phase == StationScanPhase::tuning || phase == StationScanPhase::settling ||
                                 phase == StationScanPhase::scanning || phase == StationScanPhase::signal_hold;
            scan_resume_epoch = station_command_epoch;
            scan_resume_deadline.reset();
        }
        recovery_capture_fault = true;
        source_fault = std::move(message);
        view.fault = source_fault;
        view.fault_is_local_input = true;
        after_stop = OperatorPhase::faulted;
        queue_stop(StationStopCause::host_fault);
    }

    // FW00's verdict, read from the host-owned supervision storage (never the
    // provider): the capture activity expected to run made no progress.
    [[nodiscard]] bool capture_stalled() const
    {
        const std::lock_guard lock{supervision->mutex};
        const auto snapshots = supervision->policy.snapshots(supervision_now_us());
        // The verdict counts only once the capture's work is also older than two
        // of this host's own reads: a host that reads more slowly than the
        // supervisor's deadline sees its own pacing as a stall otherwise.
        const auto minimum_age_us = 2 * std::chrono::duration_cast<std::chrono::microseconds>(block_interval).count();
        return std::ranges::any_of(snapshots, [minimum_age_us](const HealthSnapshot& snapshot)
        {
            return snapshot.health == ActivityHealth::stalled && snapshot.age_us >= minimum_age_us &&
                   std::string_view{snapshot.name.data()} == "audio capture";
        });
    }

    // Called under the view lock once a reopened stream delivered fresh frames.
    // The scan intent is not decided here: the station state published so far
    // may still describe the outage. It waits, bounded, for an admissible scan.
    void audio_recovered_locked(AudioRecoveryPolicy::Clock::time_point now)
    {
        view.status = "Receiving native Audio (recovered)";
        if (scan_resume_wanted && scan_resume_epoch == station_command_epoch)
        {
            scan_resume_deadline = now + scan_resume_wait;
        }
        else
        {
            scan_resume_wanted = false;
        }
    }

    // Each receive block after a recovery, under the view lock: scan resumes
    // only as it was wanted at the loss, with no operator station command or
    // plan change since, through the normal admission and its prerequisites
    // (transmit stays disarmed: retire() cleared it). Bounded: an explicit
    // outcome either way.
    void service_scan_resume_locked(AudioRecoveryPolicy::Clock::time_point now)
    {
        if (!scan_resume_wanted || !scan_resume_deadline)
        {
            return;
        }
        if (scan_resume_epoch != station_command_epoch)
        {
            scan_resume_wanted = false; // the operator decided since
            scan_resume_deadline.reset();
            return;
        }
        if (pending_station || station_working)
        {
            return;
        }
        const auto index = static_cast<std::size_t>(StationAction::scan_start);
        const bool admissible = index < station_view.actions.size() && station_view.actions[index].available;
        if (admissible)
        {
            pending_station.emplace(StationWork{.action = StationAction::scan_start,
                                                .scope = station_view.command_scope,
                                                .call_scan_duration_s = view.station.call_scan_duration_s});
            view.status = "Receiving native Audio (recovered); resuming scan";
        }
        else if (now >= *scan_resume_deadline)
        {
            view.status = "Receiving native Audio (recovered); scan not resumed: " +
                          (index < station_view.actions.size() ? station_view.actions[index].reason : std::string{"unavailable"});
        }
        else
        {
            return; // still waiting for fresh, admissible station state
        }
        scan_resume_wanted = false;
        scan_resume_deadline.reset();
    }

    void cancel_audio_recovery() noexcept
    {
        audio_recovery.cancel();
        recovery_capture_fault = false;
        recovery_failed_attempt.reset();
        reconnect_attempt.reset();
        scan_resume_wanted = false;
        scan_resume_deadline.reset();
    }

    static std::string_view ale_input_identity(std::string_view identity) noexcept
    {
        return identity.size() < AleRxObservation{}.input_identity.size() ? identity : "Sound card input";
    }

    // Tells the station's receive service what the worker did about the operator's
    // request: the route is running, is not, or failed and why.
    void report_receive(const LiveAleRoute& route, ModuleStatus status, std::string_view reason) noexcept
    {
        if (receive_service == nullptr)
        {
            return;
        }
        if (status != ModuleStatus::ok)
        {
            receive_service->acknowledge(StationReceivePhase::faulted, reason);
            return;
        }
        receive_service->acknowledge(route.subscription().value != 0U ? StationReceivePhase::receiving : StationReceivePhase::stopped);
    }

    void publish_live_route(const LiveAleRoute& route, ModuleStatus status, bool wanted, const StationDraft& station)
    {
        auto& subscriber = audio.subscribers.front();
        // A replacement route is a new command scope even on the same source.
        subscriber.id = {detail::issue_identity()};
        audio.adjusted_rx_meter.reset();
        subscriber.state = route.subscription().value != 0U ? AudioSubscriberState::accepted : AudioSubscriberState::stopped;
        subscriber.reason.clear();
        if (status != ModuleStatus::ok)
        {
            subscriber.state = status == ModuleStatus::unsupported ? AudioSubscriberState::incompatible : AudioSubscriberState::faulted;
            subscriber.reason = status == ModuleStatus::unsupported ? "ALE requires mono 48 kHz PCM16." :
                route.cleanup_pending() ? "ALE cleanup needs a retry." : "The ALE receive route failed.";
        }
        else if (wanted && station.own_address.empty())
        {
            subscriber.state = AudioSubscriberState::unavailable;
            subscriber.reason = "Set an own ALE address before enabling the route.";
        }
        report_receive(route, status, subscriber.reason);
        local_lqa_accepting = status == ModuleStatus::ok && route.subscription().value != 0U;
        if (local_lqa_accepting)
        {
            // A route recreated on the same native capture keeps the producer
            // stamp. Capture replacement starts a different producer scope.
            local_lqa_history.begin_session(route.session());
            reporting.begin_producer(route.session());
            subscriber.delivered_frames = 0U;
            subscriber.dropped_frames = 0U;
            subscriber.gap_events = 0U;
        }
    }

    bool process_native(NativeAudioSession& native, LiveAleRoute& route)
    {
        const auto captured = native.capture_step();
        if (!captured)
        {
            const std::lock_guard lock{mutex};
            capture_lost_locked(std::string{audio_error(captured.error())});
            return false;
        }

        std::optional<AudioSubscriptionStats> stats;
        std::optional<AleRxProgress> progress;
        ModuleStatus route_status{ModuleStatus::ok};
        if (route.subscription().value != 0U)
        {
            const auto submitted = route.step(native);
            route_status = submitted == ModuleStatus::busy ? ModuleStatus::ok : submitted;
            // Receptions are read by the station module alone and reach the screen as its
            // events (take_heard). With no module there is no station: receive is
            // unavailable and nothing here reads the receiver.
            const auto delivered = route.stats(native);
            const auto observed = route.progress();
            if (delivered && observed)
            {
                stats = *delivered;
                progress = *observed;
                if (observed->phase == AleRxPhase::faulted)
                {
                    route_status = observed->fault;
                }
            }
            if (route_status != ModuleStatus::ok)
            {
                static_cast<void>(route.stop(native));
            }
        }

        const std::lock_guard lock{mutex};
        audio.input = native.input();
        audio.adjusted_rx_meter = route.station_suspended() ? std::nullopt : route.adjusted_input_meter();
        if (audio.adjusted_rx_meter && audio.adjusted_rx_meter->source != audio.input.source)
        {
            audio.adjusted_rx_meter.reset();
        }
        view.processed_frames = audio.input.delivered_frames;
        if (stats && !audio.subscribers.empty())
        {
            auto& subscriber = audio.subscribers.front();
            subscriber.delivered_frames = stats->delivered_frames;
            subscriber.dropped_frames = stats->dropped_frames;
            subscriber.gap_events = stats->gap_events;
        }
        if (progress)
        {
            view.dropped_observations = progress->dropped_observations;
        }
        if (route_status != ModuleStatus::ok)
        {
            publish_live_route(route, route_status, true, view.station);
        }
        const auto now = AudioRecoveryPolicy::Clock::now();
        service_scan_resume_locked(now);
        if (audio_recovery.progress(audio.input.delivered_frames, now))
        {
            audio_recovered_locked(now);
        }
        else if (audio_recovery.verification_overdue(now) && !stop_pending)
        {
            capture_lost_locked("No fresh audio arrived after the reconnect.");
        }
        else if (now >= next_stall_check && !stop_pending)
        {
            next_stall_check = now + stall_check_interval;
            if (capture_stalled())
            {
                capture_lost_locked("The sound card stopped delivering audio.");
            }
        }
        ++view.revision;
        return *captured != NativeCaptureStep::pending;
    }

    // An operator's choice to receive or not is the station's command, and only a request
    // the station admitted drives the route: a refused one changes nothing. An identity
    // change restarts the route and is not a receive command.
    void route_live_ale(NativeAudioSession& native, LiveAleRoute& route, const RouteSubscriber& request)
    {
        {
            const std::lock_guard lock{mutex};
            const auto current = native.input().source;
            // Identity Apply keeps the same source ownership through a capture
            // gap. A normal user route command is scoped to its exact epoch.
            const bool same_source = request.rebind_identity
                ? request.source.session == current.session && request.source.source == current.source
                : request.source == current;
            if (!same_source || stop_pending || audio.subscribers.empty() ||
                request.subscriber != audio.subscribers.front().id)
            {
                return;
            }
        }
        if (request.rebind_identity)
        {
            restart_live_route(native, route, request.enabled);
            return;
        }
        if (station_handle == nullptr || receive_service == nullptr)
        {
            return; // No station backend: receive is unavailable and nothing here changes it.
        }
        station_handle->set_receive_enabled(request.enabled);
        if (!receive_service->request_pending())
        {
            const std::lock_guard lock{mutex};
            ++view.revision; // The station refused it; the route is as it was.
            return;
        }
        service_receive_request(native, route);
    }

    // What the worker does about a receive request the station admitted: start or retire
    // the route outside any station call, then report to the station, which completes
    // or fails the command. Retiring never depends on the input: the route's checked
    // stop runs whether the input is present, lost or stopping, and the route is
    // reported stopped only when it is. Starting with no audio input is a fault the
    // host names.
    void service_receive_request(NativeAudioSession& native, LiveAleRoute& route)
    {
        const bool wanted = receive_service->requested();
        if (wanted)
        {
            bool input_running{};
            {
                const std::lock_guard lock{mutex};
                input_running = !audio.subscribers.empty() && native.input().phase == AudioStreamPhase::running && !stop_pending;
            }
            if (!input_running)
            {
                receive_service->acknowledge(StationReceivePhase::faulted, "No audio input is running.");
                return;
            }
        }
        restart_live_route(native, route, wanted);
    }

    void restart_live_route(NativeAudioSession& native, LiveAleRoute& route, bool enabled)
    {
        StationDraft station;
        std::string identity;
        {
            const std::lock_guard lock{mutex};
            station = view.station;
            identity = view.input_name;
        }
        auto status = route.stop(native);
        if (status == ModuleStatus::ok && enabled)
        {
            status = route.start(native, providers.ale, {station.own_address, ale_input_identity(identity), "sound card"});
        }

        const std::lock_guard lock{mutex};
        if (audio.subscribers.empty())
        {
            // No subscriber to show it on; the station is still told what the route is.
            report_receive(route, status, route.cleanup_pending() ? "ALE cleanup needs a retry." : "The ALE receive route failed.");
        }
        else
        {
            publish_live_route(route, status, enabled, station);
        }
        if (status == ModuleStatus::ok)
        {
            ale_enabled = enabled;
        }
        if (enabled && status == ModuleStatus::ok)
        {
            live_sequence_base = last_live_sequence;
            station.declared_frequency_hz.reset();
            view.replay_station = std::move(station);
        }
        ++view.revision;
    }

    void route_ale(ReplaySession& replay, std::optional<SessionStamp> file, const RouteSubscriber& request)
    {
        std::string identity;
        StationDraft station;
        {
            const std::lock_guard lock{mutex};
            if (!file || request.source != audio.input.source || audio.subscribers.empty() ||
                request.subscriber != audio.subscribers.front().id || file_eof)
            {
                audio.fault = audio_error(ModuleStatus::stale);
                ++view.revision;
                return;
            }
            identity = view.input_name;
            station = view.station;
        }

        const auto profile = request.enabled ? AleRxProfile{station.own_address, identity, "recording", station.declared_frequency_hz} : std::optional<AleRxProfile>{};
        const auto status = replay.route_ale(*file, providers.ale, profile);

        const std::lock_guard lock{mutex};
        auto& subscriber = audio.subscribers.front();
        if (status == ModuleStatus::ok)
        {
            ale_enabled = request.enabled;
            subscriber.state = request.enabled ? AudioSubscriberState::accepted : AudioSubscriberState::stopped;
            subscriber.reason.clear();
            if (request.enabled)
            {
                subscriber.id = replay.ale_audio_subscription();
                subscriber.delivered_frames = 0U;
                view.replay_station = station;
            }
        }
        else
        {
            subscriber.state = AudioSubscriberState::faulted;
            subscriber.reason = audio_error(status);
        }
        view.providers = replay.ale_cleanup_pending() ? ProviderState::cleanup_pending :
                         replay.ale_audio_subscription().value != 0U ? ProviderState::replay_pair : ProviderState::file_input;
        ++view.revision;
    }

    void report_monitor(ModuleStatus status, const NativeAudioSession& native)
    {
        const std::lock_guard lock{mutex};
        audio.native = native.endpoints();
        audio.playback = monitor.progress();
        audio.playback_owner = monitor.token() ? "Listening monitor" : "";
        if (status != ModuleStatus::ok)
        {
            monitor_faulted = true;
            audio.monitor.state = status == ModuleStatus::busy && !monitor.token() ? AudioMonitorState::busy : AudioMonitorState::faulted;
            audio.monitor.reason = audio_error(status);
        }
        else
        {
            monitor_faulted = false;
            audio.monitor.state = monitor.token() ? AudioMonitorState::running : AudioMonitorState::stopped;
            audio.monitor.reason.clear();
        }
        ++view.revision;
    }

    void detach_monitor(ReplaySession& replay, NativeAudioSession& native, std::optional<SessionStamp> file)
    {
        if (monitor_subscription.value != 0U)
        {
            if (file)
            {
                static_cast<void>(replay.detach_audio_observer(*file, monitor_subscription));
            }
            else
            {
                static_cast<void>(native.subscriptions().detach(monitor_subscription));
            }
            monitor_subscription = {};
        }
    }

    void stop_monitor(ReplaySession& replay, NativeAudioSession& native, std::optional<SessionStamp> file)
    {
        const auto status = monitor.stop(native);
        if (status == ModuleStatus::ok)
        {
            detach_monitor(replay, native, file);
        }
        report_monitor(status, native);
    }

    void change_monitor(ReplaySession& replay, NativeAudioSession& native, std::optional<SessionStamp> file, const ChangeMonitor& request)
    {
        std::optional<AudioEndpointSelection> endpoint;
        std::optional<AudioFormat> input;
        {
            const std::lock_guard lock{mutex};
            if (request.source != audio.input.source)
            {
                audio.monitor.reason = audio_error(ModuleStatus::stale);
                ++view.revision;
                return;
            }
            endpoint = audio.settings.monitor;
            input = audio.input.actual_format;
        }
        if (!request.enabled)
        {
            stop_monitor(replay, native, file);
            return;
        }
        if (monitor.token())
        {
            return;
        }
        if (!endpoint || !input || !AudioMonitor::compatible(*input, endpoint->format))
        {
            report_monitor(ModuleStatus::unsupported, native);
            return;
        }

        if (file && !native.endpoints().actual_monitor)
        {
            if (const auto status = native.start({.monitor = endpoint}); status != ModuleStatus::ok)
            {
                const auto retired = native.stop();
                report_monitor(retired == ModuleStatus::ok ? status : retired, native);
                return;
            }
        }
        const auto subscriber = file ? replay.attach_audio_observer(*file) : native.subscriptions().attach();
        if (!subscriber)
        {
            report_monitor(subscriber.error(), native);
            return;
        }
        monitor_subscription = *subscriber;
        const auto status = monitor.start(native, *input);
        if (status != ModuleStatus::ok)
        {
            detach_monitor(replay, native, file);
        }
        report_monitor(status, native);
    }

    void service_monitor(ReplaySession& replay, NativeAudioSession& native, std::optional<SessionStamp> file, bool recorder_pending)
    {
        if (monitor.token() && !monitor_faulted)
        {
            auto status = ModuleStatus::ok;
            if (monitor.needs_input())
            {
                const auto captured = file ? replay.take_audio_observer(*file, monitor_subscription, monitor.storage()) :
                                             native.subscriptions().take(monitor_subscription, monitor.storage());
                status = captured ? monitor.accept(*captured) : captured.error();
            }
            if (status == ModuleStatus::ok)
            {
                status = monitor.step(native);
            }
            if (!monitor.token())
            {
                detach_monitor(replay, native, file);
            }
            report_monitor(status, native);
        }
        if (file_eof && !recorder_pending && (!monitor.token() || monitor_faulted))
        {
            const std::lock_guard lock{mutex};
            if (!stop_pending)
            {
                after_stop = OperatorPhase::completed;
                queue_stop(StationStopCause::host_fault);
            }
        }
    }

    void publish_recording(const RecordingCollection& recordings)
    {
        recording_retry = recordings.retrying();
        const std::lock_guard lock{mutex};
        audio.recording = recordings.rx();
        recording.tx = recordings.tx();
        recording.timing_path = recordings.timing_path();
        recording.timing_detail = recordings.timing_detail();
        recording_owned = recordings.active();
        recording_can_stop = recordings.can_stop();
        ++view.revision;
    }

    void begin_recording(RecordingCollection& recordings, ReplaySession& replay, NativeAudioSession& native,
                         std::optional<SessionStamp> file, const StartRecording& queued)
    {
        const auto& request = queued.request;
        AudioInputSnapshot input;
        {
            const std::lock_guard lock{mutex};
            if (stop_pending || closing)
            {
                audio.recording = {};
                recording.tx = {};
                ++view.revision;
                return;
            }
            input = audio.input;
        }
        const bool same_rx = request.rx_source == input.source && queued.rx_format == input.actual_format;
        AudioFanout* fanout{};
        if (records_rx(request.direction) && same_rx)
        {
            if (file)
            {
                fanout = replay.audio_subscriptions(*file).value_or(nullptr);
            }
            else
            {
                fanout = &native.subscriptions();
            }
        }
        recordings.start(request, fanout, input, queued.tx_format);
        publish_recording(recordings);
    }

    void fault(std::string message)
    {
        const std::lock_guard lock{mutex};
        source_fault = std::move(message);
        view.fault = source_fault;
        view.fault_is_local_input = true;
        after_stop = OperatorPhase::faulted;
        queue_stop(StationStopCause::host_fault);
    }

    // A reception from the station comes with its envelope. Only a reception that is
    // live in delivery and in signal may be admitted to automatic reporting; a
    // recovered one is for display and history, and an injected one is not device
    // traffic. A reception without an envelope is the replay path, unchanged.
    void append(AleRxObservation observation, const HeardReception* heard = nullptr)
    {
        const bool live_delivery = heard == nullptr || heard->delivery == station::EventDelivery::live;
        const bool reportable = reportable_reception(heard);
        if (logging_available)
        {
            submit_log(make_ale_log_record(observation, log_time()));
        }
        if (observation.source_kind == AudioSourceKind::device &&
            (observation.kind == AleRxObservationKind::call || observation.kind == AleRxObservationKind::sounding))
        {
            reception_journal.append(observation);
        }
        const std::lock_guard lock{mutex};
        if (local_lqa_accepting && observation.source_kind == AudioSourceKind::device && live_delivery)
        {
            static_cast<void>(local_lqa_history.admit(observation));
            ++local_lqa_revision;
        }
        // Only the activated producer adds a preview; nothing is sent here.
        if (reportable)
        {
            static_cast<void>(reporting.ingest(observation));
        }
        if (observation.kind == AleRxObservationKind::discontinuity)
        {
            auto& diagnostics = view.source_diagnostics;
            if (diagnostics.size() == operator_source_diagnostic_capacity)
            {
                diagnostics.erase(diagnostics.begin());
            }
            diagnostics.push_back({observation.session, observation.sequence, observation.sample_index});
        }
        else
        {
            if (activity.size() == operator_activity_capacity)
            {
                activity.pop_front();
                ++view.omitted_activity;
            }
            activity.push_back(std::move(observation));
            view.retained_activity.reset();
        }
        ++view.revision;
    }

    void process_block(ReplaySession& replay, SessionStamp session)
    {
        const auto step = replay.step(session);
        if (!step && step.error() != ModuleStatus::busy)
        {
            fault(describe_error(replay, step.error()));
            return;
        }

        for (;;)
        {
            auto next = replay.poll(session);
            if (!next)
            {
                fault(describe_error(replay, next.error()));
                return;
            }
            if (!*next)
            {
                break;
            }
            append(std::move(**next));
        }

        std::optional<AleRxProgress> progress;
        if (replay.ale_audio_subscription().value != 0U)
        {
            const auto observed = replay.progress(session);
            if (!observed)
            {
                fault(describe_error(replay, observed.error()));
                return;
            }
            progress = *observed;
        }
        const auto input = replay.input_snapshot(session);
        if (!input)
        {
            fault(describe_error(replay, input.error()));
            return;
        }
        const std::lock_guard lock{mutex};
        audio.input = *input;
        if (progress)
        {
            audio.subscribers.front().delivered_frames = progress->processed_frames;
        }
        view.processed_frames = input->delivered_frames;
        if (progress)
        {
            view.dropped_observations = progress->dropped_observations;
        }
        ++view.revision;
        if (step && *step == ReplayStep::eof)
        {
            file_eof = true;
        }
    }

    bool retire(ReplaySession& replay, NativeAudioSession& native, LiveAleRoute& route, RecordingCollection& recordings, std::optional<SessionStamp>& session)
    {
        ModuleStatus recording_stopped{ModuleStatus::ok};
        if (recordings.active())
        {
            bool source_interrupted{};
            {
                const std::lock_guard lock{mutex};
                source_interrupted = after_stop == OperatorPhase::faulted || capture_change.has_value();
            }
            recording_stopped = recordings.stop(source_interrupted);
            publish_recording(recordings);
        }
        const auto replay_stopped = replay.stop();
        auto failure = replay_stopped == ModuleStatus::ok ? std::string{} : describe_error(replay, replay_stopped);
        local_lqa_accepting = false;
        const auto ale_stopped = route.stop(native);
        if (ale_stopped != ModuleStatus::ok)
        {
            failure += " ALE cleanup needs a retry.";
        }
        const auto native_stopped = native.stop();
        if (native_stopped != ModuleStatus::ok)
        {
            if (!failure.empty())
            {
                failure += ' ';
            }
            failure += audio_error(native_stopped);
        }
        if (recording_stopped == ModuleStatus::busy)
        {
            const auto now = std::chrono::steady_clock::now();
            if (!recording_stop_deadline)
            {
                recording_stop_deadline = now + recording_close_wait;
            }
            if (now >= *recording_stop_deadline)
            {
                failure += " Recording is still finalizing. Retry Stop when it finishes.";
            }
        }
        else if (recording_stopped != ModuleStatus::ok)
        {
            failure += " Recording cleanup needs a retry.";
        }
        if (!failure.empty())
        {
            recording_stop_deadline.reset();
            settle_global_stop = false;
            const std::lock_guard lock{mutex};
            if (native_stopped == ModuleStatus::ok)
            {
                monitor.reset();
                monitor_subscription = {};
                audio.playback.reset();
                audio.playback_owner.clear();
                audio.monitor.state = AudioMonitorState::stopped;
                audio.monitor.reason.clear();
            }
            audio.native = native.endpoints();
            if (audio.source_kind == AudioSourceKind::device)
            {
                audio.input = native.input();
            }
            // Cleanup did not complete: no automatic reopen over a retained
            // device (the in-process limit); the operator retries Stop.
            cancel_audio_recovery();
            view.phase = OperatorPhase::stop_retry;
            view.providers = ProviderState::cleanup_pending;
            view.status = "Stop needs a retry";
            view.fault = source_fault.empty() ? failure : source_fault + " " + failure;
            view.fault_is_local_input = false;
            ++view.revision;
            return disposing;
        }

        if (recording_stopped == ModuleStatus::busy)
        {
            settle_global_stop = true;
            return false;
        }
        recording_stop_deadline.reset();
        settle_global_stop = false;
        session.reset();
        monitor.reset();
        monitor_subscription = {};
        monitor_faulted = false;
        const std::lock_guard lock{mutex};
        file_eof = false;
        stop_cause.reset();
        audio.native = native.endpoints();
        audio.playback.reset();
        audio.playback_owner.clear();
        audio.monitor.state = AudioMonitorState::stopped;
        audio.monitor.reason.clear();
        if (audio.source_kind == AudioSourceKind::device)
        {
            audio.input = native.input();
        }
        audio.capture_level.reset();
        audio.playback_level.reset();
        view.phase = after_stop;
        view.providers = ProviderState::none;
        for (auto& subscriber : audio.subscribers)
        {
            subscriber.state = AudioSubscriberState::stopped;
        }
        view.fault = source_fault;
        view.fault_is_local_input = true;
        switch (after_stop)
        {
        case OperatorPhase::completed:
            view.status = "Replay complete";
            break;
        case OperatorPhase::faulted:
            view.status = audio.source_kind == AudioSourceKind::device ? "Native Audio failed" : "Replay failed";
            break;
        default:
            view.status = audio.source_kind == AudioSourceKind::device ? "Audio stopped" : "Replay stopped";
            break;
        }
        if (after_stop == OperatorPhase::faulted && audio.source_kind == AudioSourceKind::device && !closing && audio.settings.capture &&
            (recovery_capture_fault || recovery_failed_attempt))
        {
            const auto now = AudioRecoveryPolicy::Clock::now();
            if (recovery_failed_attempt)
            {
                audio_recovery.open_failed(*recovery_failed_attempt, source_fault, now);
            }
            else
            {
                audio_recovery.failed(source_fault, now);
            }
            if (audio_recovery.phase() == AudioRecoveryPhase::retry_wait)
            {
                view.status = "Audio lost; reconnecting";
            }
            else if (audio_recovery.phase() == AudioRecoveryPhase::exhausted)
            {
                view.status = "Audio lost; press Reconnect";
                scan_resume_wanted = false;
            }
        }
        recovery_capture_fault = false;
        recovery_failed_attempt.reset();
        auto replacement = std::exchange(capture_change, std::nullopt);
        const auto reconnecting = std::exchange(reconnect_attempt, std::nullopt);
        if (!closing && replacement && replacement->capture)
        {
            queue_native_start(*replacement, true, reconnecting);
        }
        ++view.revision;
        return closing;
    }

    void service_radio(RadioSession& radio)
    {
        radio.step();
        if (manual_radio_ticket)
        {
            const auto completed = radio.poll();
            if (!completed || *completed)
            {
                const std::lock_guard lock{mutex};
                radio_detail = completed && (**completed).status == ModuleStatus::ok
                    ? "Frequency and USB confirmed. Start ALE scan to admit a fresh receive channel."
                    : "Manual radio tune failed.";
                manual_radio_ticket.reset();
            }
        }
        if (radio.state().phase == RadioSessionPhase::stopping)
        {
            static_cast<void>(radio.disconnect());
        }
    }

    void dispatch_radio(RadioSession& radio, StationRuntime& station, NativeAudioSession& native,
                        LiveAleRoute& route, const RadioWork& request)
    {
        ModuleStatus command{ModuleStatus::busy};
        if (station.idle() && !manual_radio_ticket)
        {
            switch (request.action)
            {
            case RadioPanelAction::connect:
                // A new Radio session (and any setup applied while disconnected):
                // no noise baseline learned before it stays comparable.
                route.invalidate_measurement_context();
                command =
                    radio.set_endpoint(request.setup.device, request.setup.baud, request.setup.tuner_control, radio_model_for(request.setup.model_id), radio_audio_path_for(request.setup.data_input));
                if (command == ModuleStatus::ok)
                {
                    command = radio.connect();
                }
                break;
            case RadioPanelAction::disconnect:
            case RadioPanelAction::retry_stop:
                route.invalidate_measurement_context();
                command = radio.disconnect();
                break;
            case RadioPanelAction::tune:
                if (route.subscription().value != 0U)
                {
                    command = route.suspend_station(native);
                    if (command != ModuleStatus::ok)
                    {
                        break;
                    }
                }
                if (const auto tune = radio.submit({RadioOperation::tune_usb, request.frequency.value_or(0U)}); tune)
                {
                    manual_radio_ticket = *tune;
                    command = ModuleStatus::ok;
                }
                else
                {
                    command = tune.error();
                }
                break;
            default:
                command = ModuleStatus::invalid;
                break;
            }
        }
        const std::lock_guard lock{mutex};
        radio_detail = command == ModuleStatus::ok ? "" : command == ModuleStatus::busy ? "Waiting for radio work or checked cleanup." : "Radio action failed.";
    }

    void publish_station(const StationRuntime& station, const RadioSession& radio, const LiveAleRoute& route)
    {
        auto next_station = station.snapshot();
        // Durable history is fed on the runtime's own transition path; this
        // publication only copies it for display when something new exists.
        std::optional<ExchangeHistorySnapshot> next_exchanges;
        station_generation = station.generation();
        const auto next_exchange_revision = station.exchange_revision();
        if (next_exchange_revision != exchange_revision)
        {
            next_exchanges = station.exchange_history();
        }
        const auto& next_radio = radio.state();
        const std::lock_guard lock{mutex};
        if (next_exchanges)
        {
            exchange_view = std::move(*next_exchanges);
            exchange_revision = next_exchange_revision;
        }
        station_idle = station.idle();
        radio_plan_busy = manual_radio_ticket.has_value() || next_radio.in_flight.has_value();
        station_view = std::move(next_station);
        station_saving = station.settings_saving();
        settings_handoff = false;
        station_view.transmit_permission_fault = tx_permission_fault.empty() ? station.transmit_fault() : tx_permission_fault;
        if (record_authoritative)
        {
            // What the last saves of the record said, shown as they were said.
            answer_policy_fault = station.answer_fault();
            const auto identity_fault = station.identity_fault();
            if (view.station_settings_warning != identity_fault)
            {
                view.station_settings_warning = identity_fault;
                ++view.revision;
            }
        }
        if (radio_plan_busy)
        {
            station_view.actions[static_cast<std::size_t>(StationAction::configure_channels)] = {false, "Wait for the current Radio operation."};
        }
        if (pending_station && pending_station->plan)
        {
            station_view.plan_persistence = {StationPlanPhase::pending, "Saving channel plan..."};
            station_view.actions[static_cast<std::size_t>(StationAction::configure_channels)] = {false, "Saving channel plan..."};
        }
        if (route.station_suspended())
        {
            audio.adjusted_rx_meter.reset();
        }
        if (const auto output = station.output(); output)
        {
            audio.playback = output;
            audio.playback_owner = "ALE transmit";
        }
        else if (audio.playback_owner == "ALE transmit")
        {
            audio.playback = monitor.progress();
            audio.playback_owner = monitor.token() ? "Listening monitor" : "";
        }
        if (next_radio.phase != RadioSessionPhase::no_provider)
        {
            radio_view.radio_type = radio_display_name(radio_view.setup.model_id);
        }
        radio_view.confirmed_hz = next_radio.confirmed_hz;
        radio_view.requested_hz = next_radio.requested_hz;
        radio_view.fault = next_radio.diagnostic.text.data();
        if (next_radio.fault != ModuleStatus::ok && radio_view.fault.empty())
        {
            radio_view.fault = "The radio did not confirm the requested state.";
        }
        radio_view.status = radio_detail;
        switch (next_radio.phase)
        {
        case RadioSessionPhase::no_provider: radio_view.state = RadioPanelState::no_module; break;
        case RadioSessionPhase::disconnected: radio_view.state = RadioPanelState::disconnected; break;
        case RadioSessionPhase::connecting: radio_view.state = RadioPanelState::connecting; break;
        case RadioSessionPhase::receive_confirmed: radio_view.state = RadioPanelState::receive_confirmed; break;
        case RadioSessionPhase::preparing_transmit:
            radio_view.state = RadioPanelState::preparing_transmit;
            radio_view.status = "Preparing transmit; waiting for Radio readiness.";
            break;
        case RadioSessionPhase::transmit_confirmed: radio_view.state = RadioPanelState::transmit_confirmed; break;
        case RadioSessionPhase::unknown: radio_view.state = RadioPanelState::unknown; break;
        case RadioSessionPhase::stopping: radio_view.state = RadioPanelState::stopping; break;
        case RadioSessionPhase::cleanup_pending: radio_view.state = RadioPanelState::stop_retry; break;
        }
        const bool allowed = station_idle && !pending_radio && !pending_station && !closing && !preferences_saving;
        auto radio_action = [&](RadioPanelAction action, bool enabled, const char* reason)
        {
            radio_view.actions[static_cast<std::size_t>(action)] = {allowed && enabled, allowed && enabled ? "" : reason};
        };
        radio_action(RadioPanelAction::connect, next_radio.phase == RadioSessionPhase::disconnected && !radio_view.setup.device.empty(),
                     "Apply a Radio setup and stop ALE scan before connecting.");
        radio_action(RadioPanelAction::disconnect, radio.holds_link() && next_radio.phase != RadioSessionPhase::stopping,
                     "Stop ALE scan or finish the current Radio operation.");
        radio_action(RadioPanelAction::tune, next_radio.phase == RadioSessionPhase::receive_confirmed && !next_radio.in_flight && !manual_radio_ticket,
                     "Manual tuning needs confirmed RX with ALE scan and exchange stopped.");
        radio_action(RadioPanelAction::retry_stop, next_radio.phase == RadioSessionPhase::cleanup_pending,
                     "No Radio cleanup retry is pending.");
        radio_view.revision = station_view.revision = ++view.revision;
    }

    bool can_adjust_rx_level() const noexcept
    {
        return !closing && !stop_pending && !station_cleanup_retry && view.phase == OperatorPhase::receiving &&
               audio.input.phase == AudioStreamPhase::running && !audio.subscribers.empty();
    }

    bool can_adjust_tx_level() const noexcept
    {
        if (closing || stop_pending || station_cleanup_retry || view.phase != OperatorPhase::receiving ||
            audio.native.cleanup_pending || audio.native.playback_stream == 0U || !audio.native.actual_playback)
        {
            return false;
        }
        const auto& format = audio.native.actual_playback->format;
        return format.encoding == AudioEncoding::signed_pcm && format.container_bits == 16U && format.valid_bits == 16U;
    }

    AudioSoftwareLevels applied_software_levels() const noexcept
    {
        return {audio.rx_software_level.applied_level, audio.tx_software_level.applied_level};
    }

    AudioMonitorPreferences applied_monitor_preferences() const noexcept
    {
        return {audio.monitor.volume_percent, audio.monitor.muted};
    }

    void mark_audio_levels_dirty()
    {
        software_levels_dirty = true;
        software_level_save_due = std::chrono::steady_clock::now() + software_level_save_delay;
    }

    // Called with the view lock. These setters touch only worker-owned scalar
    // gains, never provider/device callbacks. Each direction has one slot.
    void apply_software_levels(NativeAudioSession& native, LiveAleRoute& route)
    {
        bool changed = false;
        if (const auto request = std::exchange(pending_rx_level, std::nullopt))
        {
            if (can_adjust_rx_level() && request->source == audio.input.source && request->subscriber == audio.subscribers.front().id &&
                route.set_input_level(request->level) == ModuleStatus::ok)
            {
                changed = audio.rx_software_level.applied_level != route.input_level();
                audio.rx_software_level.applied_level = route.input_level();
            }
        }
        if (const auto request = std::exchange(pending_tx_level, std::nullopt))
        {
            if (can_adjust_tx_level() && request->stream == native.endpoints().playback_stream &&
                native.set_output_level(request->level) == ModuleStatus::ok)
            {
                changed = changed || audio.tx_software_level.applied_level != native.output_level();
                audio.tx_software_level.applied_level = native.output_level();
            }
        }
        if (changed)
        {
            mark_audio_levels_dirty();
        }
        ++view.revision;
    }

    void persist_software_levels()
    {
        AudioSettingsDraft settings;
        AudioSoftwareLevels levels;
        AudioMonitorPreferences monitor_preferences;
        {
            const std::lock_guard lock{mutex};
            software_level_save_due.reset();
            if (!software_levels_dirty)
            {
                return;
            }
            settings = audio.settings;
            levels = applied_software_levels();
            monitor_preferences = applied_monitor_preferences();
        }
        const auto saved = save_audio_settings(providers.audio_settings, settings, levels, monitor_preferences);
        const std::lock_guard lock{mutex};
        if (saved == ModuleStatus::ok)
        {
            software_levels_dirty = false;
        }
        else
        {
            // Keep dirty for the next adjustment/Settings save or final close,
            // without retrying disk I/O on every audio tick.
            audio.fault = "Audio levels and monitor preferences could not be saved.";
            ++view.revision;
        }
    }

    std::uint64_t log_time() const noexcept
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - logging_started_at).count());
    }

    void submit_log(const DiagnosticRecord& record)
    {
        static_cast<void>(logging_registry->submit_log(logging_module, logging_session, module_log_record(record)));
    }

    void start_logging(ModuleRegistry& registry)
    {
        if (providers.logging.empty())
        {
            return;
        }
        logging_registry = &registry;
        logging_started_at = std::chrono::steady_clock::now();
        const auto module = registry.load(providers.logging);
        if (module)
        {
            logging_module = *module;
            logging_session = {detail::issue_identity(), 1U};
            auto status = registry.create(logging_module, logging_session, ModuleRole::logging);
            if (status == ModuleStatus::ok)
            {
                logging_scoped = true;
                status = registry.start(logging_module);
            }
            if (status == ModuleStatus::ok)
            {
                status = registry.set_logging_filter(logging_module, logging_session,
                    static_cast<LogLevel>(logging_view.settings.level), static_cast<LogCategory>(logging_view.settings.category));
            }
            if (status == ModuleStatus::ok)
            {
                logging_available = true;
                DiagnosticRecord record{.control_time_us = log_time(), .message_id = 0x544D0001U};
                constexpr std::string_view message = "Modem Terminal started";
                std::ranges::copy(message, record.message.begin());
                submit_log(record);
                step_logging();
                return;
            }
        }
        const auto diagnostics = registry.diagnostics();
        const auto diagnostic = diagnostics.native_load_error.front() != '\0' ? diagnostics.native_load_error.data() : diagnostics.last.text.data();
        const std::lock_guard lock{mutex};
        logging_view.status = "Logging provider unavailable.";
        logging_view.error = *diagnostic != '\0' ? std::string{diagnostic} : "The logging provider could not start.";
        logging_view.apply_reason = logging_view.status;
        ++logging_view.revision;
    }

    void apply_log_request(const LoggingSettingsDraft& request)
    {
        const auto current = logging_registry->logging_snapshot(logging_module, logging_session);
        auto status = logging_registry->set_logging_filter(logging_module, logging_session,
            static_cast<LogLevel>(request.level), static_cast<LogCategory>(request.category));
        if (status == ModuleStatus::ok)
        {
            // The path was validated before admission. Changing only filters
            // must never reopen the currently writing file.
            const auto path = request.file_enabled ? replay_path_utf8(request.path) : ModuleResult<std::string>{std::string{}};
            if (!path)
            {
                status = path.error();
            }
            else if (!current || (request.file_enabled ?
                current->file != LoggingFileState::writing ||
                    *path != std::string_view{current->path.begin(), std::ranges::find(current->path, '\0')} :
                current->file != LoggingFileState::disabled))
            {
                status = logging_registry->set_logging_file(logging_module, logging_session, *path);
            }
        }
        const std::lock_guard lock{mutex};
        logging_applying = false;
        logging_request_fault = status == ModuleStatus::ok ? "" : "Logging could not accept the file or filter change.";
        ++logging_view.revision;
    }

    void publish_logging(const LoggingSnapshot& snapshot, std::span<const LogRecord> rows, bool retiring = false)
    {
        const auto starting = snapshot.file == LoggingFileState::opening;
        const auto stopping = snapshot.file == LoggingFileState::closing;
        const auto writing = snapshot.file == LoggingFileState::writing;
        const std::lock_guard lock{mutex};
        const bool can_apply = snapshot.admitting && !closing && !retiring && !starting && !stopping &&
            !logging_saving && !logging_applying && !pending_logging;
        std::string error = logging_settings_fault;
        if (!logging_request_fault.empty())
        {
            error = logging_request_fault;
        }
        else if (snapshot.file_fault != ModuleStatus::ok)
        {
            error = "The log file could not be opened, written, rotated or closed.";
        }
        std::string status = retiring ? "Logging stopped." : "Logging display ready.";
        if (writing && snapshot.path.front() != '\0')
        {
            status.assign(snapshot.path.begin(), std::ranges::find(snapshot.path, '\0'));
        }
        const std::string reason = can_apply ? "" : (closing || retiring ? "Logging is shutting down." :
            "Wait for the current Logging change to finish.");
        if (rows.empty() && logging_view.contention_dropped == snapshot.contention_dropped &&
            logging_view.display_dropped == snapshot.display_dropped && logging_view.file_dropped == snapshot.file_dropped &&
            logging_view.written == snapshot.written && logging_view.file_active == writing &&
            logging_view.starting == starting && logging_view.stopping == stopping && logging_view.can_apply == can_apply &&
            logging_view.status == status && logging_view.error == error && logging_view.apply_reason == reason)
        {
            return;
        }
        if (logging_view.records.size() + rows.size() > logging_display_capacity)
        {
            const auto expired = logging_view.records.size() + rows.size() - logging_display_capacity;
            logging_view.records.erase(logging_view.records.begin(), logging_view.records.begin() + static_cast<std::ptrdiff_t>(expired));
        }
        for (const auto& row : rows)
        {
            logging_view.records.push_back(display_log_record(row));
        }
        logging_view.contention_dropped = snapshot.contention_dropped;
        logging_view.display_dropped = snapshot.display_dropped;
        logging_view.file_dropped = snapshot.file_dropped;
        logging_view.written = snapshot.written;
        logging_view.file_active = writing;
        logging_view.starting = starting;
        logging_view.stopping = stopping;
        logging_view.can_apply = can_apply;
        logging_view.status = std::move(status);
        logging_view.error = std::move(error);
        logging_view.apply_reason = reason;
        ++logging_view.revision;
    }

    void step_logging()
    {
        const auto snapshot = logging_registry->logging_snapshot(logging_module, logging_session);
        if (snapshot)
        {
            std::array<LogRecord, 32U> rows{};
            const auto count = logging_registry->drain_log_display(logging_module, logging_session, rows);
            publish_logging(*snapshot, std::span{rows}.first(count.value_or(0U)));
        }
    }

    void publish_reception_log()
    {
        auto snapshot = reception_journal.snapshot();
        const std::lock_guard lock{mutex};
        if (snapshot != view.reception_log)
        {
            view.reception_log = std::move(snapshot);
            ++view.revision;
        }
    }

    void step_reception_log()
    {
        reception_journal.poll();
        publish_reception_log();
    }

    template<typename Stop, typename Poll>
    void stop_log(Stop stop, Poll poll, std::string_view name)
    {
        // Producers have already quiesced. A slow file holds only its own
        // checked cleanup and can use the same retained-exit policy as Logging.
        auto deadline = std::chrono::steady_clock::now() + logging_close_wait;
        for (;;)
        {
            const auto status = stop();
            if (status == ModuleStatus::ok)
            {
                return;
            }
            std::unique_lock lock{mutex};
            if (disposing || leave_retained)
            {
                return;
            }
            if (status == ModuleStatus::busy && std::chrono::steady_clock::now() < deadline)
            {
                lock.unlock();
                poll();
                lock.lock();
                wake.wait_for(lock, logging_poll_interval, [this] { return disposing || leave_retained; });
                continue;
            }
            view.phase = OperatorPhase::stop_retry;
            view.status = std::string{name} + " cleanup pending";
            view.fault = std::string{name} + " file cleanup needs a checked retry.";
            view.fault_is_local_input = false;
            ++view.revision;
            wake.wait(lock, [this] { return disposing || leave_retained || stop_pending; });
            if (disposing || leave_retained)
            {
                return;
            }
            stop_pending = false;
            deadline = std::chrono::steady_clock::now() + logging_close_wait;
        }
    }

    void stop_logging()
    {
        if (logging_module.value == 0U)
        {
            return;
        }
        stop_log([this]
        {
            if (!logging_scoped)
            {
                return logging_registry->close(logging_module);
            }
            const auto stopped = logging_registry->close_logging(logging_module, logging_session);
            if (!stopped)
            {
                return stopped.error();
            }
            if (logging_available)
            {
                publish_logging(*stopped, {}, true);
            }
            return ModuleStatus::ok;
        }, [this]
        {
            if (logging_available)
            {
                step_logging();
            }
        }, "Logging");
    }

    void stop_reception_log()
    {
        stop_log([this]
        {
            const auto stopped = reception_journal.stop();
            publish_reception_log();
            return stopped;
        }, [this] { step_reception_log(); }, "Reception log");
    }

    [[nodiscard]] bool automatic_report_pending() const noexcept
    {
        return !closing && !reporting_saving && reporting.automatic_pending();
    }

    void run_loop(ReplaySession& replay, NativeAudioSession& native, LiveAleRoute& route, RecordingCollection& recordings,
                  RadioSession& radio, StationRuntime& station)
    {
        std::optional<SessionStamp> session;
        auto next_block = std::chrono::steady_clock::now();
        auto next_log_poll = next_block + logging_poll_interval;
        const bool poll_reception_log = !providers.reception_logs_directory.empty();
        const bool poll_logs = logging_available || poll_reception_log;
        const auto pending = [this]
        {
            return stop_pending || pause_pending || pending_open || pending_audio || pending_radio || pending_station || pending_modem || modem_radio_refresh_due || pending_rx_level ||
                   pending_tx_level || pending_monitor_level || pending_logging || pending_answer_policy || pending_tx_permission || tx_disable_pending || pending_identity ||
                   reporting_requests.fresh() || automatic_report_pending() || leave_retained;
        };
        publish_station(station, radio, route);
        for (;;)
        {
            std::unique_lock lock{mutex};
            const bool active_tick = recording_retry || settle_global_stop || (session && view.phase == OperatorPhase::replaying) || view.phase == OperatorPhase::receiving ||
                                     (view.phase == OperatorPhase::paused && monitor.token() && !monitor_faulted) || radio.holds_link() || !station.idle() || link_live;
            const bool report_tick = reporting.sending() || reporting_requests.owed() || automatic_report_pending();
            const auto recovery_at = audio_recovery.next_attempt_at();
            if (active_tick || software_level_save_due || poll_logs || report_tick || recovery_at)
            {
                auto deadline = active_tick ? next_block : std::chrono::steady_clock::time_point::max();
                if (recovery_at)
                {
                    deadline = std::min(deadline, *recovery_at);
                }
                if (report_tick)
                {
                    deadline = std::min(deadline, std::chrono::steady_clock::now() + reporting_poll_interval);
                }
                if (poll_logs)
                {
                    deadline = std::min(deadline, next_log_poll);
                }
                if (software_level_save_due)
                {
                    deadline = std::min(deadline, *software_level_save_due);
                }
                static_cast<void>(wake.wait_until(lock, deadline, pending));
            }
            else
            {
                wake.wait(lock, pending);
            }
            // A scalar preference takes no device action. Settle it before a
            // waiting Monitor Start or the final checked close and save.
            const auto monitor_level = std::exchange(pending_monitor_level, std::nullopt);
            if (monitor_level)
            {
                if (audio.monitor.volume_percent != monitor_level->volume || audio.monitor.muted != monitor_level->muted)
                {
                    monitor.set_volume(monitor_level->volume, monitor_level->muted);
                    audio.monitor.volume_percent = monitor_level->volume;
                    audio.monitor.muted = monitor_level->muted;
                    mark_audio_levels_dirty();
                }
                ++view.revision;
            }
            if (leave_retained)
            {
                return;
            }
            if (pending_modem)
            {
                const auto work = std::move(*pending_modem);
                pending_modem.reset();
                lock.unlock();
                run_modem_work(station, work);
                update_modem(station);
                publish_station(station, radio, route);
                lock.lock();
                continue;
            }
            if (modem_radio_refresh_due)
            {
                // One read of the modem's radio records, however often it was asked.
                modem_radio_refresh_due = false;
                lock.unlock();
                station.refresh_modem_radio();
                lock.lock();
                continue;
            }
            if (pending_station && pending_station->plan)
            {
                // Apply owns copied configuration only. Once admitted, finish
                // its checked save even if window Close was queued immediately.
                auto draft = std::move(*pending_station->plan);
                pending_station.reset();
                const auto own_address = view.station.own_address;
                const auto profile_name = view.station.profile_name;
                const auto view_sounding_s = view.station.sounding_duration_s;
                const auto view_call_scan_s = view.station.call_scan_duration_s;
                station_working = true;
                lock.unlock();
                if (!embedded_now)
                {
                    station.set_identity(own_address, profile_name, view_sounding_s, view_call_scan_s);
                }
                static_cast<void>(station.configure(draft));
                publish_station(station, radio, route);
                lock.lock();
                station_working = false;
                continue;
            }
            if (stop_pending || (settle_global_stop && std::chrono::steady_clock::now() >= next_block))
            {
                stop_pending = false;
                pending_station.reset();
                pending_radio.reset();
                pending_rx_level.reset();
                pending_tx_level.reset();
                const bool close_radio = closing;
                const auto cause = stop_cause.value_or(StationStopCause::host_fault);
                // A preference the operator admitted before the stop is handed over first.
                apply_station_preferences(station, radio, route, lock);
                lock.unlock();
                auto stopped = station.stop(cause);
                if (stopped == ModuleStatus::ok && close_radio)
                {
                    stopped = radio.disconnect();
                }
                if (stopped != ModuleStatus::ok)
                {
                    if (native.input().phase == AudioStreamPhase::running)
                    {
                        static_cast<void>(native.step());
                    }
                    if (recordings.active())
                    {
                        recordings.step_rx();
                        recordings.step_tx();
                        publish_recording(recordings);
                    }
                    publish_station(station, radio, route);
                    lock.lock();
                    settle_global_stop = stopped == ModuleStatus::busy;
                    station_cleanup_retry = !settle_global_stop;
                    if (station_cleanup_retry)
                    {
                        view.phase = OperatorPhase::stop_retry;
                        view.fault = "Radio or ALE output cleanup needs a checked retry.";
                        view.fault_is_local_input = false;
                        view.status = "Station cleanup pending";
                        if (disposing)
                        {
                            return;
                        }
                    }
                    next_block = std::chrono::steady_clock::now() + std::max(block_interval, std::chrono::milliseconds{1});
                    continue;
                }
                lock.lock();
                station_cleanup_retry = false;
                lock.unlock();
                // A save the station admitted finishes before the worker lets go of it.
                station.settle(std::chrono::seconds{2});
                publish_station(station, radio, route);
                if (retire(replay, native, route, recordings, session))
                {
                    return;
                }
                next_block = std::chrono::steady_clock::now() + std::max(block_interval, std::chrono::milliseconds{1});
                continue;
            }
            if (pending_logging)
            {
                auto request = std::exchange(pending_logging, std::nullopt);
                logging_applying = true;
                lock.unlock();
                apply_log_request(*request);
                step_logging();
                continue;
            }
            const bool answer = apply_station_preferences(station, radio, route, lock);
            bool reporting_woke = false;
            if (reporting_requests.fresh() || reporting_requests.owed() || reporting.sending() || automatic_report_pending())
            {
                reporting_woke = true;
                // The worker gives checked close and manual submissions
                // precedence. Each client call returns without waiting on the
                // network. A pending preference write holds only automatic work.
                const auto next = reporting_requests.take();
                if (next.close)
                {
                    reporting_requests.closed(reporting.close() == ModuleStatus::ok);
                }
                else
                {
                    if (next.send)
                    {
                        static_cast<void>(reporting.send(*next.send));
                    }
                    if (reporting.sending() || automatic_report_pending())
                    {
                        reporting.tick();
                    }
                }
                if (!active_tick && !pending() && !(poll_logs && std::chrono::steady_clock::now() >= next_log_poll))
                {
                    continue;
                }
            }
            if (poll_logs && std::chrono::steady_clock::now() >= next_log_poll)
            {
                next_log_poll = std::chrono::steady_clock::now() + logging_poll_interval;
                lock.unlock();
                if (logging_available)
                {
                    step_logging();
                }
                if (poll_reception_log)
                {
                    step_reception_log();
                }
                lock.lock();
                if (pending() || !active_tick || std::chrono::steady_clock::now() < next_block)
                {
                    continue;
                }
            }
            if (pending_station || pending_radio)
            {
                auto station_request = std::exchange(pending_station, std::nullopt);
                auto radio_request = std::exchange(pending_radio, std::nullopt);
                const auto own_address = view.station.own_address;
                const auto profile_name = view.station.profile_name;
                const auto view_sounding_s = view.station.sounding_duration_s;
                const auto view_call_scan_s = view.station.call_scan_duration_s;
                const auto sounding_duration_s = view.station.sounding_duration_s;
                station_working = true;
                lock.unlock();
                if (!embedded_now)
                {
                    station.set_identity(own_address, profile_name, view_sounding_s, view_call_scan_s);
                }
                if (station_request)
                {
                    const auto& request = *station_request;
                    const auto done = station.perform(request.action, request.scope, request.peer, request.request_lqa, request.message,
                                                      sounding_duration_s, request.call_scan_duration_s);
                    publish_station(station, radio, route);
                    lock.lock();
                    if (!done.detail.empty())
                    {
                        station_view.detail = done.detail;
                    }
                    lock.unlock();
                }
                else if (radio_request)
                {
                    dispatch_radio(radio, station, native, route, *radio_request);
                    publish_station(station, radio, route);
                }
                lock.lock();
                station_working = false;
                continue;
            }
            if (!pending_audio && !stop_pending && !closing && audio.settings.capture &&
                (view.phase == OperatorPhase::faulted || view.phase == OperatorPhase::stopped))
            {
                if (const auto attempt = audio_recovery.due(AudioRecoveryPolicy::Clock::now()))
                {
                    // The operator's own selection, unchanged; capture alone
                    // when the outputs would not open.
                    auto settings = audio.settings;
                    if (attempt->capture_only)
                    {
                        settings.playback.reset();
                        settings.monitor.reset();
                        settings.playback_level.reset();
                    }
                    queue_native_start(settings, true, attempt);
                    view.status = "Reconnecting native Audio";
                }
            }
            if (pending_audio)
            {
                auto request = std::move(*pending_audio);
                pending_audio.reset();
                audio_working = true;
                lock.unlock();
                if (const auto* refresh = std::get_if<RefreshDevices>(&request))
                {
                    refresh_audio_devices(native, refresh->settings);
                }
                else if (const auto* formats = std::get_if<QueryFormats>(&request))
                {
                    query_audio_formats(native, *formats);
                }
                else if (const auto* apply = std::get_if<ApplyAudio>(&request))
                {
                    validate_audio_settings(native, *apply);
                }
                else if (const auto* startup = std::get_if<StartNative>(&request))
                {
                    start_native(native, route, *startup);
                    next_block = std::chrono::steady_clock::now();
                }
                else if (const auto* monitor_request = std::get_if<ChangeMonitor>(&request))
                {
                    change_monitor(replay, native, session, *monitor_request);
                }
                else if (const auto* abort = std::get_if<AbortOutput>(&request))
                {
                    if (monitor.token() == abort->token)
                    {
                        stop_monitor(replay, native, session);
                    }
                    else
                    {
                        static_cast<void>(station.abort_output(abort->token));
                        publish_station(station, radio, route);
                    }
                }
                else if (const auto* start = std::get_if<StartRecording>(&request))
                {
                    begin_recording(recordings, replay, native, session, *start);
                }
                else if (std::holds_alternative<StopRecording>(request))
                {
                    static_cast<void>(recordings.stop(false));
                    publish_recording(recordings);
                }
                else
                {
                    if (session)
                    {
                        route_ale(replay, session, std::get<RouteSubscriber>(request));
                    }
                    else
                    {
                        route_live_ale(native, route, std::get<RouteSubscriber>(request));
                    }
                }
                lock.lock();
                audio_working = false;
                if (native.cleanup_pending() && !stop_pending)
                {
                    view.phase = OperatorPhase::stop_retry;
                    view.providers = ProviderState::cleanup_pending;
                    view.status = "Audio cleanup needs a retry";
                    after_stop = OperatorPhase::faulted;
                    audio.native = native.endpoints();
                    source_fault = "The native Audio provider could not finish checked cleanup.";
                    view.fault = source_fault;
                    view.fault_is_local_input = true;
                }
                ++view.revision;
                continue;
            }
            if (pending_open)
            {
                auto request = std::move(*pending_open);
                pending_open.reset();
                lock.unlock();
                start(replay, request, session);
                next_block = std::chrono::steady_clock::now();
                continue;
            }
            if (pause_pending && session)
            {
                const bool pause = view.phase == OperatorPhase::replaying;
                lock.unlock();
                const auto status = replay.pause(*session, pause);
                if (status != ModuleStatus::ok)
                {
                    fault(describe_error(replay, status));
                    continue;
                }
                lock.lock();
                pause_pending = false;
                if (!stop_pending)
                {
                    view.phase = pause ? OperatorPhase::paused : OperatorPhase::replaying;
                    view.status = pause ? "Replay paused" : "Replaying recording";
                    ++view.revision;
                }
                next_block = std::chrono::steady_clock::now();
                continue;
            }

            const bool adjusting_gain = pending_rx_level || pending_tx_level;
            if (adjusting_gain)
            {
                apply_software_levels(native, route);
            }
            // Preference changes and the Reporting poll may wake the worker early;
            // only a due tick owns the capture deadline. Stop/radio/settings
            // keep precedence.
            if ((monitor_level || adjusting_gain || reporting_woke || answer) && std::chrono::steady_clock::now() < next_block)
            {
                continue;
            }
            if (software_level_save_due && std::chrono::steady_clock::now() >= *software_level_save_due)
            {
                lock.unlock();
                persist_software_levels();
                continue;
            }

            const bool retained_station = station_cleanup_retry;
            const bool native_receiving = view.phase == OperatorPhase::receiving && !retained_station;
            const bool file_receiving = view.phase == OperatorPhase::replaying && !file_eof;
            const auto own_address = view.station.own_address;
            const auto profile_name = view.station.profile_name;
            const auto view_sounding_s = view.station.sounding_duration_s;
            const auto view_call_scan_s = view.station.call_scan_duration_s;
            lock.unlock();
            service_radio(radio);
            if (!embedded_now)
            {
                station.set_identity(own_address, profile_name, view_sounding_s, view_call_scan_s);
            }
            // A delayed worker must drain faster than the source produces.
            // Service every subscriber between reads: their queues are smaller
            // than the source ring. The event budget also bounds gap-only and
            // always-ready providers without delaying queued control work.
            constexpr unsigned capture_budget = 16U;
            for (unsigned captured = 0U; captured < capture_budget; ++captured)
            {
                bool more_capture = false;
                if (native_receiving)
                {
                    more_capture = process_native(native, route);
                }
                else if (file_receiving)
                {
                    process_block(replay, *session);
                }
                else if (retained_station && native.input().phase == AudioStreamPhase::running)
                {
                    static_cast<void>(native.step());
                    const std::lock_guard update_lock{mutex};
                    audio.input = native.input();
                }
                if (recordings.active())
                {
                    recordings.step_rx();
                }
                service_monitor(replay, native, session, recordings.rx_pending());
                if (!more_capture)
                {
                    break;
                }
                const std::lock_guard control_lock{mutex};
                if (pending())
                {
                    break;
                }
            }
            if (!retained_station)
            {
                note_input_identity(station);
                station.step();
                take_heard(station);
                if (embedded_now)
                {
                    update_modem(station);
                }
                if (receive_service != nullptr && receive_service->request_pending())
                {
                    service_receive_request(native, route);
                }
                apply_initial_preferences(station);
                if (station.record_generation() != adopted_record)
                {
                    adopt_record(station);
                }
            }
            // Playback submits one block per station step. Transfer its
            // copied TX sample block before the next submit can fill the queue.
            if (recordings.active() || recording_owned)
            {
                recordings.step_tx();
                publish_recording(recordings);
            }
            if (native_receiving || retained_station || radio.holds_link() || !station.idle() || station.generation() != station_generation)
            {
                publish_station(station, radio, route);
            }
            next_block += block_interval;
            const auto now = std::chrono::steady_clock::now();
            if (next_block + block_interval < now)
            {
                next_block = now;
            }
        }
    }

    void start_reporting(ModuleRegistry& registry)
    {
        if (providers.network.empty())
        {
            return;
        }
        // Loading and starting the provider connect nowhere; only an explicit
        // send ever submits.
        const auto module = registry.load(providers.network);
        const SessionStamp session{detail::issue_identity(), 1U};
        auto status = module ? registry.create(*module, session, ModuleRole::http_client) : module.error();
        const bool created = status == ModuleStatus::ok;
        if (created)
        {
            status = registry.start(*module);
        }
        const std::lock_guard lock{mutex};
        if (status != ModuleStatus::ok)
        {
            if (module)
            {
                if (created)
                {
                    static_cast<void>(registry.close_http(*module, session));
                }
                else
                {
                    static_cast<void>(registry.close(*module));
                }
            }
            static_cast<void>(reporting.transport_absent(module ? "The network provider failed to start." : "The network provider could not be loaded."));
            return;
        }
        reporting_port.bind(registry, *module, session);
        static_cast<void>(reporting.transport_bound(reporting_port));
    }

    void stop_reporting()
    {
        // Stop cancels a request in flight; the checked close keeps the
        // binding until the client has drained, then settles the row. Like
        // Logging, a close still unresolved at the deadline waits for the
        // operator's checked retry or an explicit retained exit.
        auto deadline = std::chrono::steady_clock::now() + reporting_close_wait;
        std::unique_lock lock{mutex};
        for (;;)
        {
            if (reporting.close() == ModuleStatus::ok || disposing || leave_retained)
            {
                return;
            }
            if (std::chrono::steady_clock::now() < deadline)
            {
                wake.wait_for(lock, reporting_poll_interval, [this] { return disposing || leave_retained; });
                continue;
            }
            view.phase = OperatorPhase::stop_retry;
            view.status = "Reporting cleanup pending";
            view.fault = "Reporting cleanup needs a checked retry.";
            view.fault_is_local_input = false;
            ++view.revision;
            wake.wait(lock, [this] { return disposing || leave_retained || stop_pending; });
            if (disposing || leave_retained)
            {
                return;
            }
            stop_pending = false;
            deadline = std::chrono::steady_clock::now() + reporting_close_wait;
        }
    }

    SettingsResult save_reporting_change(ReportingSettingsDraft draft, std::optional<bool> automatic_send)
    {
        {
            const std::lock_guard lock{mutex};
            if (closing || reporting_saving)
            {
                return {false, "Reporting cannot apply a change right now."};
            }
            if (automatic_send)
            {
                draft = reporting.settings();
            }
            draft.automatic_send = automatic_send.value_or(reporting.settings().automatic_send);
            reporting_saving = true;
        }

        // Keep persistence outside the receive lock. Only the source that
        // owns each field changes it once the save succeeds.
        const auto saved = save_reporting_settings(providers.reporting_settings, draft);
        {
            const std::lock_guard lock{mutex};
            reporting_saving = false;
            if (saved.is_ok() && !closing)
            {
                reporting_settings_fault.clear();
                reporting.apply_settings(draft);
            }
            else if (saved.is_ok())
            {
                return {false, "Reporting preferences were saved as the terminal closed."};
            }
        }
        wake.notify_all();
        return saved.is_ok() ? SettingsResult{true, {}} : SettingsResult{false, std::string{saved.message}};
    }

    void restore_reception_history()
    {
        static_assert(operator_activity_capacity == reception_history_capacity);
        if (providers.reception_logs_directory.empty())
        {
            return;
        }
        auto saved = load_reception_history(providers.reception_logs_directory);
        const std::lock_guard lock{mutex};
        view.reception_restore_warning = std::move(saved.warning);
        if (!saved.observations.empty())
        {
            const SessionStamp session{detail::issue_identity(), 1U};
            view.restored_activity_session = session;
            view.restored_activity_count = saved.observations.size();
            std::uint64_t sequence{};
            // Populate display history directly. Only a new decoder observation
            // can enter append(), the journal, local LQA, or the reporting service.
            for (auto& observation : saved.observations)
            {
                observation.session = session;
                observation.sequence = ++sequence;
                activity.push_back(std::move(observation));
            }
        }
        ++view.revision;
    }

    // Everything the worker owns, in the order it is built and the reverse of the
    // order it is torn down. It lives on the heap so that a station that cannot be
    // retired can be kept whole: the loaded station module holds pointers to the
    // services and sessions here, and a deliberate retained exit leaves the whole
    // runtime in place rather than destroying what the module still points at.
    struct WorkerRuntime
    {
        WorkerRuntime(const std::shared_ptr<HostSupervision>& supervision, const OperatorProviders& providers)
            : registry{supervision}, replay{registry}, native{registry, providers.native_audio}, route{registry}, recordings{registry, native, providers.recording, providers.recordings_directory},
              radio{registry, providers.radio}, station_session{registry, radio, native, route,
                  StationSessionConfig{providers.station_module, providers.station_module_remote, providers.station_installation,
                      providers.station_plan, providers.exchange_history,
                      PcStationSettingsPaths{providers.station_record, providers.station_settings, providers.station_plan, providers.answer_policy, providers.tx_permission},
                      providers.embedded_modem}},
              station{station_session.runtime()}
        {
        }

        ModuleRegistry registry;
        ReplaySession replay;
        NativeAudioSession native;
        LiveAleRoute route;
        RecordingCollection recordings;
        RadioSession radio;
        StationSession station_session;
        StationRuntime& station; // Stable across backend replacement; no ownership here.
    };

    // Hands the operator's pending station preferences to the station: the TX
    // permission, the identity and the answer preference. Called with the lock held.
    // True when an answer preference was handed over.
    bool apply_station_preferences(StationRuntime& station, RadioSession& radio, LiveAleRoute& route, std::unique_lock<std::mutex>& lock)
    {
        const auto permission = std::exchange(pending_tx_permission, std::nullopt);
        const bool disable_tx = std::exchange(tx_disable_pending, false);
        if (permission || disable_tx)
        {
            lock.unlock();
            if (disable_tx)
            {
                station.set_transmit_permission(false);
            }
            if (permission)
            {
                station.set_transmit_permission(*permission);
            }
            publish_station(station, radio, route);
            lock.lock();
        }
        const auto identity = std::exchange(pending_identity, std::nullopt);
        if (identity)
        {
            settings_handoff = true; // Still saving until the station's own state says otherwise.
            lock.unlock();
            station.apply_identity(identity->profile_name, identity->own_address, identity->sounding_duration_s, identity->call_scan_duration_s, identity->link_timeout_s);
            publish_station(station, radio, route);
            lock.lock();
        }
        const auto answer = std::exchange(pending_answer_policy, std::nullopt);
        if (answer)
        {
            settings_handoff = true;
            // A scalar preference: the runtime gates it behind the
            // existing arm/channel conditions; nothing else moves.
            lock.unlock();
            station.set_answer_preference(answer->auto_answer);
            lock.lock();
        }
        return answer.has_value();
    }

    // The receptions the station published since the last turn go to the heard
    // traffic, the histories and reporting exactly as the receiver's own did.
    void note_input_identity(StationRuntime& station)
    {
        std::string input;
        {
            const std::lock_guard lock{mutex};
            // What heard a reception: the PC's input for a station here, the modem for a modem's.
            input = embedded_now ? (modem_view.port.empty() ? std::string{"Embedded modem"} : "Embedded modem on " + modem_view.port) : view.input_name;
        }
        station.set_input_identity(input);
    }

    struct ModemWork
    {
        enum class Kind : std::uint8_t
        {
            connect,
            disconnect,
            receive,
            resume,
            switch_backend,
            use_pc_settings,
            keep_modem_settings,
            apply_radio
        };
        Kind kind{Kind::connect};
        std::string port{};
        bool enabled{};                    // For switch_backend: true moves the station to the modem.
        std::uint8_t loss_policy{};        // For use_pc_settings: the policy the operator picked, 0 for none.
        station::RadioSetup radio_setup{}; // For apply_radio: the setup for the modem's radio.
        std::uint64_t radio_scope{};       // For apply_radio: the edit scope the setup was drawn up on.
    };

    // What the PC's own station settings were when the station moved to the modem, so a
    // station moved back to this PC finds them as the operator left them and not as the
    // modem's record overwrote them on the screen.
    struct PcPreferences
    {
        std::string profile_name{};
        std::string own_address{};
        std::uint32_t sounding_duration_s{};
        std::uint32_t call_scan_duration_s{};
        AnswerPolicyDraft answer{};
        std::uint32_t link_timeout_s{};
    };

    // Moves the ALE station between this PC and the modem on the worker. The old station
    // is retired through its checked close first, then the other is created in the same
    // runtime, so every part of the PC (Audio, Radio, logging, reporting) stays as it is.
    // Refused, with the reason, unless the station is idle; nothing is moved when refused.
    StationCommandResult switch_station(bool to_embedded)
    {
        if (worker_handle == nullptr || station_handle == nullptr)
        {
            return {ModuleStatus::unavailable, "The station is not running."};
        }
        if (to_embedded == embedded_now)
        {
            return {ModuleStatus::ok, {}};
        }
        auto& station = *station_handle;
        if (to_embedded && providers.station_module_remote.empty())
        {
            return {ModuleStatus::unsupported, "This package does not include the embedded modem provider."};
        }
        if (!to_embedded && link_live)
        {
            return {ModuleStatus::busy, "Disconnect the modem first."};
        }
        if (to_embedded && (!station.idle() || worker_handle->route.subscription().value != 0U))
        {
            return {ModuleStatus::busy, "Disable ALE receive on this PC first."};
        }
        {
            const std::lock_guard lock{mutex};
            if (to_embedded)
            {
                pc_preferences = PcPreferences{view.station.profile_name,         view.station.own_address, view.station.sounding_duration_s,
                                               view.station.call_scan_duration_s, answer_policy_view,       view.station.link_timeout_s};
            }
        }
        if (!worker_handle->station_session.switch_backend(to_embedded))
        {
            return {ModuleStatus::failed, "The station would not stop cleanly. Restart Modem Terminal."};
        }
        // Only the worker reads or writes the stations' bookkeeping below.
        embedded_now = to_embedded;
        initial_preferences_applied = false;
        adopted_record = 0U;
        // The PC's TX permission is what its own file says; never the modem's.
        bool saved_permission = false;
        bool permission_unreadable = false;
        if (!to_embedded)
        {
            if (const auto permission = load_tx_permission(providers.tx_permission); permission)
            {
                saved_permission = permission.value().enabled;
            }
            else
            {
                permission_unreadable = true;
            }
        }
        const std::lock_guard lock{mutex};
        modem_view_key.clear();
        modem_detail.clear();
        // The station object is new: whatever was shown of a modem's radio is not its.
        modem_radio_seen.reset();
        modem_radio_refresh_due = false;
        if (!to_embedded)
        {
            auto radio_panel = make_modem_radio_panel(false, {}, {});
            radio_panel.revision = ++modem_radio_view_revision;
            modem_radio_view = std::move(radio_panel);
        }
        link_live = false;
        record_authoritative = false;
        link_timeout_supported = false;
        refresh_link_timeout_state();
        if (!to_embedded)
        {
            // This PC's own settings come back: the modem's were never the PC's.
            if (pc_preferences)
            {
                view.station.profile_name = pc_preferences->profile_name;
                view.station.own_address = pc_preferences->own_address;
                view.station.sounding_duration_s = pc_preferences->sounding_duration_s;
                view.station.call_scan_duration_s = pc_preferences->call_scan_duration_s;
                view.station.link_timeout_s = pc_preferences->link_timeout_s;
                answer_policy_view = pc_preferences->answer;
            }
            pc_preferences.reset();
            pending_answer_policy = answer_policy_view;
            initial_tx_permission = saved_permission;
            tx_permission_fault = permission_unreadable ? "Saved TX permission could not be read. TX is disabled until a selection is saved." : std::string{};
            // Not the modem's text, and not left for the PC's station to inherit.
            auto panel = make_modem_panel(std::nullopt, modem_saved, false, !providers.station_module_remote.empty(), {}, {});
            panel.revision = ++modem_view_revision;
            modem_view = std::move(panel);
        }
        ++view.revision;
        return {ModuleStatus::ok, {}};
    }

    // One Modem tab action, on the worker. Connecting opens the port and reads the modem;
    // only the receive switch is a station command, and it is the operator's own.
    void run_modem_work(StationRuntime& station, const ModemWork& work)
    {
        ModuleStatus status = ModuleStatus::ok;
        switch (work.kind)
        {
        case ModemWork::Kind::connect:
            status = station.connect_remote(work.port);
            break;
        case ModemWork::Kind::disconnect:
            station.disconnect_remote();
            break;
        case ModemWork::Kind::receive:
            station.set_receive_enabled(work.enabled);
            break;
        case ModemWork::Kind::resume:
            station.resume_after_controller_loss();
            break;
        case ModemWork::Kind::use_pc_settings:
            run_sync_step(station, sync.choose_pc(static_cast<station::LossPolicy>(work.loss_policy)));
            break;
        case ModemWork::Kind::keep_modem_settings:
            run_sync_step(station, sync.choose_modem());
            break;
        case ModemWork::Kind::switch_backend:
        {
            const auto moved = switch_station(work.enabled);
            const std::lock_guard lock{mutex};
            modem_detail = moved.status == ModuleStatus::ok ? std::string{} : moved.detail;
            ++view.revision;
            return;
        }
        case ModemWork::Kind::apply_radio:
            // To the modem through the station provider, and nowhere else. What the
            // radio session decided, and later what the modem answered, is in the
            // radio panel; the Modem tab's connection line is not this action's.
            static_cast<void>(station.apply_modem_radio(work.radio_setup, work.radio_scope));
            return;
        }
        const std::lock_guard lock{mutex};
        modem_detail = status == ModuleStatus::ok ? std::string{} : (status == ModuleStatus::busy ? "A connection is already in progress." : "The connection could not be started.");
        ++view.revision;
    }

    // --- The first-connect comparison of the PC's settings with the modem's --------------
    //
    // The worker reads the PC profile from the PC store once per connection, hands the
    // state machine both sides, and does what it returns. Nothing is sent to the modem or
    // saved on the PC except by the operator's choice.

    void take_store_job(const StationSettingsJob& job)
    {
        if (job.kind == StationSettingsJob::Kind::load)
        {
            pc_load_done = true;
            if (job.status == ModuleStatus::ok)
            {
                pc_profile = job.record; // Empty: the PC has no saved settings yet.
            }
            else
            {
                pc_load_error = job.status == ModuleStatus::invalid ? "The saved settings file is damaged." : "The saved settings file could not be read.";
            }
        }
        else if (adopt_commit_pending)
        {
            adopt_commit_pending = false;
            if (job.status == ModuleStatus::ok)
            {
                pc_profile = job.record;
                sync.adopt_finished(true, adopt_message);
            }
            else
            {
                sync.adopt_finished(false, "The settings file could not be written.");
            }
        }
    }

    void step_settings_sync(StationRuntime& station, bool connected)
    {
        auto* store = worker_handle != nullptr ? worker_handle->station_session.store() : nullptr;
        if (!connected)
        {
            pc_load_started = false;
            pc_load_done = false;
            pc_profile.reset();
            pc_load_error.clear();
            adopt_commit_pending = false;
        }
        else if (!pc_load_started)
        {
            if (store == nullptr)
            {
                pc_load_started = true;
                pc_load_done = true; // Nowhere to keep PC settings: there is no profile to compare.
            }
            else if (store->request_load() == ModuleStatus::ok)
            {
                pc_load_started = true; // Busy means a job is still unclaimed: ask again next tick.
            }
        }
        if (store != nullptr)
        {
            if (const auto polled = store->poll(); polled && *polled)
            {
                take_store_job(**polled);
            }
        }
        if (const auto done = station.take_settings_apply_result())
        {
            run_sync_step(station, sync.apply_finished(*done));
        }
        const SyncSide pc{pc_load_done, pc_profile, 0U, pc_load_error};
        run_sync_step(station, sync.observe(connected, pc, station.modem_settings()));
    }

    void run_sync_step(StationRuntime& station, const SyncStep& step)
    {
        switch (step.kind)
        {
        case SyncStep::Kind::none:
            break;
        case SyncStep::Kind::apply_to_modem:
        {
            const auto sent = station.apply_settings_durable(step.record.settings);
            if (sent.status != ModuleStatus::ok)
            {
                static_cast<void>(sync.apply_finished({false, sent.status == ModuleStatus::busy ? station::Status::busy : station::Status::unavailable, sent.detail, {}}));
            }
            break;
        }
        case SyncStep::Kind::adopt_on_pc:
            adopt_modem_settings(step);
            break;
        }
    }

    // Saves the modem's record as the PC profile. The profile it replaces is first copied
    // beside it under a name with the time in it, and nothing is replaced if that copy fails.
    void adopt_modem_settings(const SyncStep& step)
    {
        auto* store = worker_handle != nullptr ? worker_handle->station_session.store() : nullptr;
        if (store == nullptr)
        {
            sync.adopt_finished(false, "There is nowhere to save settings on this PC.");
            return;
        }
        std::string note = step.done_message.empty() ? std::string{"modem-terminal now uses the modem's settings."} : step.done_message;
        if (step.backup_old_profile)
        {
            std::error_code error;
            if (!providers.station_record.empty() && std::filesystem::exists(providers.station_record, error))
            {
                const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                const auto backup = backup_path(providers.station_record, static_cast<std::int64_t>(now));
                std::filesystem::copy_file(providers.station_record, backup, std::filesystem::copy_options::none, error);
                if (error)
                {
                    sync.adopt_finished(false, "The earlier settings could not be backed up first.");
                    return;
                }
                note += " The earlier ones are kept in " + backup.filename().string() + ".";
            }
            else
            {
                note += " The earlier ones came from older settings files, which are left as they are.";
            }
        }
        if (store->request_commit(step.record) != ModuleStatus::ok)
        {
            sync.adopt_finished(false, "The settings file is busy; try again.");
            return;
        }
        adopt_commit_pending = true;
        adopt_message = std::move(note);
    }

    // Publishes the modem's connection and state for the Modem tab when something it
    // shows has changed, and tells the loop whether a connection is live.
    void update_modem(StationRuntime& station)
    {
        const auto remote = station.remote_view();
        const auto receive_fault = station.receive_fault();
        if (embedded_now)
        {
            step_settings_sync(station, remote && remote->link.phase == RemoteLinkPhase::connected);
        }
        const std::lock_guard lock{mutex};
        auto next = make_modem_panel(remote, modem_saved, embedded_now, !providers.station_module_remote.empty(), modem_detail, receive_fault);
        next.sync = sync.view();
        link_live = next.phase == RemoteLinkPhase::connecting || next.phase == RemoteLinkPhase::connected || next.phase == RemoteLinkPhase::ending;
        auto key = modem_panel_key(next);
        if (key != modem_view_key)
        {
            modem_view_key = std::move(key);
            next.revision = ++modem_view_revision;
            modem_view = std::move(next);
            ++view.revision;
        }
        // The modem's radio, for the Radio tab: copied only when the radio session
        // or the board it speaks of changed.
        auto target = embedded_now ? modem_radio_target(modem_view) : std::string{}; // A station on this PC has no board to name.
        const auto radio_revision = station.modem_radio_revision();
        if (modem_radio_seen != radio_revision || modem_radio_view.embedded != embedded_now || modem_radio_view.target != target)
        {
            modem_radio_seen = radio_revision;
            auto radio_panel = make_modem_radio_panel(embedded_now, std::move(target), embedded_now ? station.modem_radio() : ModemRadioView{});
            radio_panel.revision = ++modem_radio_view_revision;
            modem_radio_view = std::move(radio_panel);
            ++view.revision;
        }
    }

    // Which board the Radio tab speaks to, in one line: the port, and the firmware
    // and device the modem named once it answered.
    [[nodiscard]] static std::string modem_radio_target(const ModemPanelSnapshot& modem)
    {
        std::string target = modem.port.empty() ? std::string{"Embedded modem"} : "Embedded modem on " + modem.port;
        if (modem.phase != RemoteLinkPhase::connected)
        {
            return target + " (not connected)";
        }
        if (modem.have_modem)
        {
            target += modem.firmware.empty() ? std::string{} : ", firmware " + modem.firmware;
            target += modem.device_id.empty() ? std::string{} : ", device " + modem.device_id;
        }
        return target;
    }

    // An embedded modem's live reception activates its source as the producer
    // for reporting and the local LQA history, once per source: re-beginning the
    // same one would only repeat what is in force.
    void adopt_embedded_producer(const HeardReception& heard)
    {
        const auto producer = embedded_live_producer(heard);
        if (!producer)
        {
            return;
        }
        const std::lock_guard lock{mutex};
        if (!embedded_producer || !(*embedded_producer == *producer))
        {
            embedded_producer = producer;
            local_lqa_history.begin_session(*producer);
            reporting.begin_producer(*producer);
        }
        local_lqa_accepting = true;
    }

    void take_heard(StationRuntime& station)
    {
        for (auto& heard : station.take_observations())
        {
            last_live_sequence = heard.observation.sequence;
            if (embedded_now)
            {
                adopt_embedded_producer(heard);
            }
            auto observation = heard.observation;
            append(std::move(observation), &heard);
        }
    }

    // Whether the link timeout can be changed, for the settings page. Call with the
    // mutex held. The timeout is a field of the station's settings record and of no
    // file of an earlier version, so the station must hold a record, and it must be a
    // station that has the setting. Until both are true the page shows the control
    // disabled with the reason, and apply_settings() takes no change of the value.
    void refresh_link_timeout_state()
    {
        ActionState next{true, {}};
        if (!record_authoritative)
        {
            next = {false, "Apply a channel plan first. The link timeout is saved with the station's settings."};
        }
        else if (!link_timeout_supported)
        {
            next = {false, embedded_now ? "This modem's firmware has no link timeout setting." : "This station has no link timeout setting."};
        }
        if (view.link_timeout.available != next.available || view.link_timeout.reason != next.reason)
        {
            view.link_timeout = std::move(next);
            ++view.revision;
        }
    }

    // Takes the station's identity, answer and TX preferences and durations from
    // the module's record, replacing whatever the files of an earlier version said.
    // A fault found in those files is no longer the station's to show.
    void adopt_record(const StationRuntime& station)
    {
        const auto record = station.record();
        const std::lock_guard lock{mutex};
        adopted_record = station.record_generation();
        if (!record)
        {
            return;
        }
        record_authoritative = true;
        if (embedded_now && !pc_preferences)
        {
            // The modem's record is about to replace what the screen shows: keep the PC's.
            pc_preferences = PcPreferences{view.station.profile_name,         view.station.own_address, view.station.sounding_duration_s,
                                           view.station.call_scan_duration_s, answer_policy_view,       view.station.link_timeout_s};
        }
        view.station.profile_name = record->profile_name;
        view.station.own_address = record->own_address;
        view.station.sounding_duration_s = record->sounding_duration_s;
        view.station.call_scan_duration_s = record->call_scan_duration_s;
        view.station.link_timeout_s = record->link_timeout_s;
        link_timeout_supported = record->link_timeout_supported;
        refresh_link_timeout_state();
        answer_policy_view.auto_answer = record->answer;
        // What was queued from the earlier file at start is not the station's answer.
        pending_answer_policy.reset();
        initial_tx_permission = record->transmit;
        tx_permission_fault.clear();
        answer_policy_fault.clear();
        view.station_settings_warning.clear();
        ++view.revision;
    }

    // Takes the record, or, when the load found none, the earlier files' values,
    // and hands the remembered TX permission to the station. Once only, and only
    // after the load has a conclusive outcome.
    void apply_initial_preferences(StationRuntime& station)
    {
        if (initial_preferences_applied || !station.load_resolved() || embedded_now)
        {
            return; // A modem's settings are its own: nothing of the PC's is handed to it.
        }
        initial_preferences_applied = true;
        adopt_record(station);
        if (!station.record() && station.snapshot().plan_persistence.phase == StationPlanPhase::failed)
        {
            // A damaged authoritative record is not a new station. Do not restore
            // permissive defaults or older preferences into its replacement.
            // Nothing writes the file until the operator explicitly applies settings.
            const std::lock_guard lock{mutex};
            initial_tx_permission = false;
            answer_policy_view.auto_answer = false;
            pending_answer_policy = answer_policy_view;
            tx_permission_fault = "Saved station settings could not be loaded. TX is disabled until you choose Enable TX.";
            answer_policy_fault = "Saved station settings could not be loaded. Automatic answer is off until you choose it again.";
            ++view.revision;
        }
        station.set_transmit_permission(initial_tx_permission);
    }

    void run()
    {
        restore_reception_history();
        auto runtime = std::make_unique<WorkerRuntime>(supervision, providers);
        {
            auto& rt = *runtime;
            station_handle = &rt.station;
            worker_handle = &rt;
            receive_service = &rt.station_session.receive();
            rt.station.set_remote(embedded_now);
            // The module has finished loading what was saved before anything reads it.
            rt.station.settle(std::chrono::seconds{2});
            if (embedded_now)
            {
                update_modem(rt.station); // The Modem tab has something to show before the first tick.
            }
            // The earlier files stand in for the settings only after the load has
            // found there is no record. A slow load is waited for in the loop.
            apply_initial_preferences(rt.station);
            start_logging(rt.registry);
            if (!providers.reception_logs_directory.empty())
            {
                static_cast<void>(reception_journal.start(rt.registry, providers.logging, providers.reception_logs_directory));
                publish_reception_log();
            }
            start_reporting(rt.registry);
            static_cast<void>(rt.route.set_input_level(audio.rx_software_level.applied_level));
            static_cast<void>(rt.native.set_output_level(audio.tx_software_level.applied_level));
            run_loop(rt.replay, rt.native, rt.route, rt.recordings, rt.radio, rt.station);
            stop_reporting();
            stop_reception_log();
            stop_logging();
        }
        if (!runtime->station_session.retire())
        {
            // The station could not be stopped with checked cleanup. Nothing it points
            // at is destroyed: the runtime stays for the life of the process.
            static_cast<void>(runtime.release());
        }
        else
        {
            runtime.reset();
        }
        persist_software_levels();
        const std::lock_guard lock{mutex};
        ready = true;
        ++view.revision;
    }

    void populate_actions(OperatorSnapshot& copy) const
    {
        const bool can_reconfigure = can_configure_audio();
        const bool can_apply_station = can_edit_audio() && station_idle && !pending_station && !pending_radio && !station_working;
        const bool can_pause = !closing && !pause_pending && (view.phase == OperatorPhase::replaying || view.phase == OperatorPhase::paused);
        auto set = [&copy](OperatorAction action, bool available, std::string_view reason)
        { copy.actions[static_cast<std::size_t>(action)] = {available, available ? std::string{} : std::string{reason}}; };
        set(OperatorAction::open_replay, can_reconfigure && !audio.settings.capture,
            audio.settings.capture ? "Clear the sound card input selection to use a recording." : "Stop the current source before opening a file.");
        set(OperatorAction::pause_resume, can_pause, "Pause and resume are available while a recording is active.");
        set(OperatorAction::stop, can_stop_replay(), "Stop live capture by clearing the selected input in Audio Settings.");
        set(OperatorAction::settings, true, "");
        set(OperatorAction::scan, false, "Scanning needs a live radio and channel plan.");
        set(OperatorAction::sound, false, "Radio transmission is unavailable in this operator build.");
        set(OperatorAction::monitor_audio, false, "Use the listening monitor in Audio.");
        set(OperatorAction::call, false, "A live exchange requires an integrated radio and transmit control.");
        set(OperatorAction::send_message, false, "Sending messages requires transmit control.");
        const bool receiving = view.phase == OperatorPhase::receiving || view.phase == OperatorPhase::replaying || view.phase == OperatorPhase::paused;
        if (embedded_now)
        {
            // The station is on the modem: receive is its own command and its own state, and
            // the modem's answer decides whether it may be changed now.
            copy.ale_route_active = modem_view.receiving;
            copy.ale_route_status = modem_view.receive_fault;
            copy.station_on_modem = true;
            copy.station_source = modem_view.port.empty() ? std::string{"Embedded modem"} : "Embedded modem on " + modem_view.port;
            copy.station_detail = modem_view.summary.empty() ? std::string{"Modem: not connected"} : modem_view.summary;
            const bool changeable = modem_view.set_receive.available && !closing && !pending_modem;
            set(OperatorAction::route_ale, changeable, modem_view.set_receive.reason.empty() ? "Connect to the modem on the Modem tab." : modem_view.set_receive.reason);
        }
        else if (!audio.subscribers.empty())
        {
            const auto& route = audio.subscribers.front();
            copy.ale_route_active = route.state == AudioSubscriberState::accepted;
            copy.ale_route_status = route.reason;
            copy.ale_dropped_source_frames = route.dropped_frames;
            copy.ale_source_gap_events = route.gap_events;
            const bool compatible = route.state != AudioSubscriberState::incompatible && route.state != AudioSubscriberState::unavailable;
            set(OperatorAction::route_ale, receiving && compatible && station_idle && !pending_station &&
                !audio_control_pending() && !closing && !file_eof,
                !station_idle ? "Stop ALE scan or exchange before changing its receive route." :
                (route.reason.empty() ? "Start a compatible Audio input to enable ALE receive." : route.reason));
        }
        else
        {
            set(OperatorAction::route_ale, false, "Start an Audio input and apply an own ALE address.");
        }
        copy.apply_settings = {can_apply_station, can_apply_station ? "" : !station_idle ?
            "Stop ALE scan or exchange before changing station identity." : "Stop file replay or wait for the current Audio change."};
    }

    [[nodiscard]] AudioActionState reconnect_state() const
    {
        if (closing)
        {
            return {false, "The terminal is closing."};
        }
        if (!audio.settings.capture)
        {
            return {false, "Select a sound-card input first."};
        }
        if (audio_control_pending() || stop_pending)
        {
            return {false, "Wait for the current Audio action."};
        }
        if (view.phase == OperatorPhase::receiving && audio.source_kind == AudioSourceKind::device)
        {
            return {true, {}};
        }
        if (view.phase == OperatorPhase::stopped || view.phase == OperatorPhase::faulted || view.phase == OperatorPhase::completed)
        {
            return {true, {}};
        }
        return {false, view.phase == OperatorPhase::stop_retry ? "Retry Stop first: Audio cleanup did not finish." : "Stop the current source first."};
    }

    void populate_recovery(AudioPanelSnapshot& copy) const
    {
        const auto recovery = audio_recovery.snapshot(AudioRecoveryPolicy::Clock::now());
        copy.recoveries = recovery.recoveries;
        copy.last_recovery_failure = recovery.last_failure;
        copy.output_unavailable = recovery.output_unavailable;
        copy.reconnect = reconnect_state();
        switch (recovery.phase)
        {
        case AudioRecoveryPhase::retry_wait:
            copy.recovery = "Audio lost. Reconnecting in " +
                            std::to_string((recovery.next_attempt_in.value_or(std::chrono::milliseconds{0}).count() + 999) / 1000) +
                            " s (attempt " + std::to_string(recovery.attempts + 1U) + " of " +
                            std::to_string(AudioRecoveryPolicy::maximum_attempts) + ").";
            break;
        case AudioRecoveryPhase::opening: copy.recovery = "Reconnecting the selected Audio device."; break;
        case AudioRecoveryPhase::verifying: copy.recovery = "Reopened; waiting for fresh audio."; break;
        case AudioRecoveryPhase::exhausted: copy.recovery = "Audio could not be reopened. Check the device, then press Reconnect."; break;
        case AudioRecoveryPhase::running:
            copy.recovery = recovery.output_unavailable ? "Receiving without the selected output. Press Reconnect to retry it." : std::string{};
            break;
        case AudioRecoveryPhase::idle: copy.recovery.clear(); break;
        }
    }

    void populate_audio(AudioPanelSnapshot& copy) const
    {
        const bool idle = can_configure_audio();
        copy.revision = view.revision;
        populate_recovery(copy);
        copy.rx_software_level.pending = pending_rx_level.has_value();
        copy.tx_software_level.pending = pending_tx_level.has_value();
        copy.monitor.level_pending = pending_monitor_level.has_value();
        copy.monitor.level_adjustment = {!closing, closing ? "Audio is closing." : ""};
        const bool rx_level = can_adjust_rx_level();
        const bool tx_level = can_adjust_tx_level();
        copy.rx_software_level.adjustment = {rx_level, rx_level ? "" : "Start live Audio input to adjust the ALE input level."};
        copy.tx_software_level.adjustment = {tx_level, tx_level ? "" : "Configure an active PCM16 modem output to adjust its software level."};
        if (!rx_level || copy.subscribers.front().state != AudioSubscriberState::accepted)
        {
            copy.adjusted_rx_meter.reset();
        }
        if (!station_cleanup_retry && (copy.input.phase != AudioStreamPhase::eof || view.phase != OperatorPhase::replaying))
        {
            copy.input.phase = audio_phase(view.phase);
        }
        if (copy.input.phase != AudioStreamPhase::running)
        {
            copy.input.meter.reset();
        }
        if (!view.fault.empty())
        {
            copy.fault = view.fault;
        }
        if (!inactive(view.phase) || view.phase == OperatorPhase::completed)
        {
            copy.status = view.status;
        }
        else if (copy.status.empty())
        {
            copy.status = view.status;
        }
        auto set = [&copy](AudioPanelAction id, bool available, std::string_view reason)
        {
            copy.actions[static_cast<std::size_t>(id)] = {available, available ? std::string{} : std::string{reason}};
        };
        const bool edit = can_edit_audio();
        set(AudioPanelAction::refresh_devices, edit && !providers.native_audio.empty(),
            providers.native_audio.empty() ? "Native audio is unavailable." : "Wait until the current Audio operation finishes.");
        const bool native_source = copy.settings.capture.has_value();
        set(AudioPanelAction::open_file, idle && !native_source,
            native_source ? "Clear the sound card input selection to use a recording." : "Stop the current source before opening a recording.");
        set(AudioPanelAction::start, idle && !native_source && copy.file_path.has_value(),
            native_source ? "The selected sound card streams continuously." : "Open a WAV in Developer tools to start replay.");
        set(AudioPanelAction::pause_resume, !closing && !pause_pending && (view.phase == OperatorPhase::replaying || view.phase == OperatorPhase::paused),
            "Pause and resume require an active file source.");
        set(AudioPanelAction::stop, can_stop_replay(), "There is no active file replay to stop.");
        const bool capture_active = view.phase == OperatorPhase::replaying || view.phase == OperatorPhase::paused || view.phase == OperatorPhase::receiving;
        const bool compatible = copy.settings.monitor && copy.input.actual_format &&
                                AudioMonitor::compatible(*copy.input.actual_format, copy.settings.monitor->format);
        const bool allow_monitor = capture_active && compatible && !providers.native_audio.empty() && !audio_control_pending() && !closing;
        set(AudioPanelAction::abort_playback, capture_active && copy.playback && !copy.playback_owner.empty() && !audio_control_pending(), "There is no active audio output.");
        copy.actions[static_cast<std::size_t>(AudioPanelAction::start_recording)] = recording_availability(RecordingDirection::rx);
        copy.actions[static_cast<std::size_t>(AudioPanelAction::stop_recording)] = recording_stop_availability();
        set(AudioPanelAction::monitor, allow_monitor, "Monitoring requires an active source and an exact PCM16 native output.");
        if (copy.monitor.state == AudioMonitorState::stopped && !compatible)
        {
            copy.monitor.state = AudioMonitorState::unavailable;
            copy.monitor.reason = "Choose a native monitor output matching the source's PCM16 format.";
        }
        const bool can_apply = (edit || can_clear_pending_capture()) && station_idle && !pending_station && !station_working;
        copy.apply_settings = {can_apply, can_apply ? "" : !station_idle ?
            "Stop ALE scan or exchange before changing its Audio source." : "Wait for the current Audio operation to stop or finish."};
    }

    [[nodiscard]] bool can_set_recording_direction() const noexcept
    {
        const auto queued = pending_audio && std::holds_alternative<StartRecording>(*pending_audio);
        return !closing && !recording_saving && !recording_owned && !queued &&
               audio.recording.state != AudioRecordingState::starting && recording.tx.state != AudioRecordingState::starting;
    }

    [[nodiscard]] AudioActionState recording_availability(RecordingDirection direction) const
    {
        if (providers.recording.empty())
        {
            return {false, "The Recording provider is unavailable."};
        }
        if (recording_owned || closing || stop_pending || recording_saving || audio_control_pending() ||
            view.phase == OperatorPhase::stopping || view.phase == OperatorPhase::stop_retry)
        {
            return {false, "Wait for the current Recording or Audio operation."};
        }
        if (records_rx(direction))
        {
            const bool receiving = view.phase == OperatorPhase::receiving || view.phase == OperatorPhase::replaying || view.phase == OperatorPhase::paused;
            if (!receiving || file_eof || !audio.input.actual_format || audio.input.source.source == 0U)
            {
                return {false, "RX needs an active Audio input."};
            }
        }
        if (records_tx(direction) &&
            (!audio.native.actual_playback || audio.native.playback_stream == 0U || audio.native.cleanup_pending))
        {
            return {false, "TX needs a configured modem playback output."};
        }
        return {true, {}};
    }

    [[nodiscard]] AudioActionState recording_stop_availability() const
    {
        const bool available = recording_can_stop && !closing && !audio_control_pending() && view.phase != OperatorPhase::stopping &&
                               view.phase != OperatorPhase::stop_retry;
        return {available, available ? "" : "There is no active Recording that can be stopped."};
    }

    [[nodiscard]] RecordingPanelSnapshot copy_recording() const
    {
        auto copy = recording;
        copy.revision = view.revision;
        copy.rx_source = audio.input.source;
        copy.rx_source_name = audio.source_name;
        copy.rx_format = audio.input.actual_format;
        copy.tx_stream = audio.native.playback_stream;
        if (audio.native.actual_playback)
        {
            copy.tx_format = audio.native.actual_playback->format;
            const auto& device = audio.native.actual_playback->device;
            const auto found = std::ranges::find(audio.playback_devices, device, &AudioDeviceDescriptor::id);
            if (found != audio.playback_devices.end())
            {
                const auto end = std::ranges::find(found->name, '\0');
                copy.tx_source_name.assign(found->name.begin(), end);
            }
            if (copy.tx_source_name.empty())
            {
                copy.tx_source_name = "Modem output selected in Audio";
            }
        }
        copy.rx = audio.recording;
        for (const auto direction : {RecordingDirection::rx, RecordingDirection::tx, RecordingDirection::both})
        {
            copy.start_actions[static_cast<std::size_t>(direction)] = recording_availability(direction);
        }
        copy.stop = recording_stop_availability();
        copy.collection_open = recording_owned || audio.recording.state == AudioRecordingState::starting ||
                               recording.tx.state == AudioRecordingState::starting;
        const auto can_apply = can_set_recording_direction();
        copy.apply_settings = {can_apply, can_apply ? "" : "Finish the current Recording before changing direction."};
        return copy;
    }

    bool can_stop_replay() const noexcept
    {
        return view.phase == OperatorPhase::stop_retry || (audio.source_kind == AudioSourceKind::file && stoppable(view.phase));
    }

    bool retained_exit_allowed() const noexcept
    {
        return station_idle && radio_view.state != RadioPanelState::transmit_confirmed &&
               radio_view.state != RadioPanelState::unknown && radio_view.state != RadioPanelState::stop_retry;
    }

    const OperatorProviders providers;
    // Where the ALE station runs now: on the embedded modem, or on this PC. It starts as
    // the saved choice and the worker changes it when the operator switches, which is
    // only ever done with the station idle and the old one retired.
    std::atomic<bool> embedded_now{providers.embedded_modem};
    const std::chrono::milliseconds block_interval;
    mutable std::mutex mutex{};
    std::condition_variable wake{};
    OperatorSnapshot view{};
    std::deque<AleRxObservation> activity{};
    AudioPanelSnapshot audio{};
    std::uint64_t station_generation{};
    // The worker's handles on the station and its receive service, set when the
    // worker starts. Only the worker uses them.
    StationRuntime* station_handle{};
    WorkerRuntime* worker_handle{};
    std::optional<PcPreferences> pc_preferences{};
    PcStationReceive* receive_service{};
    // True once the station module holds a settings record. From then on that
    // record, not any file of an earlier version, is where the station's identity,
    // TX and answer preferences and durations are read from and saved to; the
    // earlier files are migration input and are never written again.
    std::atomic<bool> record_authoritative{false};
    // Whether the station that holds the record has the link timeout setting
    // (its feature_link_timeout). Read with the record, under the mutex.
    bool link_timeout_supported{};
    bool initial_preferences_applied{};
    bool station_saving{};
    // Set when a change leaves the queue for the station and cleared when the
    // station's own state is published, so the saving flag has no gap between them.
    bool settings_handoff{};
    std::uint64_t adopted_record{};
    std::optional<StationDraft> pending_identity{};
    // The Modem tab: one queued connection action, the modem's view as last published,
    // and whether the loop must keep ticking for a live connection.
    std::optional<ModemWork> pending_modem{};
    // The first-connect settings comparison. Worker only; the Modem tab reads sync.view()
    // through the published panel.
    SettingsSync sync{};
    bool pc_load_started{};
    bool pc_load_done{};
    std::optional<station::SettingsRecord> pc_profile{};
    std::string pc_load_error{};
    bool adopt_commit_pending{};
    std::string adopt_message{};
    ModemPanelSnapshot modem_view{};
    std::uint64_t modem_view_revision{};
    std::string modem_view_key{};
    // The Radio tab's view of the modem's radio, as last published; the radio
    // session's revision it was built from (worker only); and the one queued read.
    ModemRadioPanelSnapshot modem_radio_view{};
    std::uint64_t modem_radio_view_revision{};
    std::optional<std::uint64_t> modem_radio_seen{};
    bool modem_radio_refresh_due{};
    ModemBackendSettings modem_saved{};
    std::string modem_settings_error{};
    std::string modem_detail{};
    bool link_live{};
    std::optional<StationWork> pending_station{};
    std::optional<RadioWork> pending_radio{};
    std::optional<RadioTicket> manual_radio_ticket{};
    StationPanelSnapshot station_view{};
    RadioPanelSnapshot radio_view{};
    // Tool edits do local disk I/O. This lock never blocks the receive worker.
    mutable std::mutex tools_mutex{};
    AleOperatorTools tools{};
    LoggingPanelSnapshot logging_view{};
    ReceptionJournal reception_journal{};
    std::optional<LoggingSettingsDraft> pending_logging{};
    // Global permission has no channel scope. The sticky disable cannot be
    // overwritten by a later enable before the worker accepts its cleanup.
    std::mutex tx_permission_save_mutex{};
    bool initial_tx_permission{true};
    std::optional<bool> pending_tx_permission{};
    bool tx_disable_pending{};
    std::string tx_permission_fault{};
    AnswerPolicyDraft answer_policy_view{};
    std::optional<AnswerPolicyDraft> pending_answer_policy{};
    std::string answer_policy_fault{};
    std::string logging_settings_fault{};
    std::string logging_request_fault{};
    bool logging_saving{};
    bool logging_applying{};
    // Only the existing control worker may use the registry and scope.
    ModuleRegistry* logging_registry{};
    ModuleId logging_module{};
    SessionStamp logging_session{};
    bool logging_scoped{};
    bool logging_available{};
    std::chrono::steady_clock::time_point logging_started_at{};
    // Reporting: the service is guarded by the view lock; only this worker
    // reaches its port, and only an explicit send submits.
    ReportingService reporting{std::string{reporting_endpoint_url}};
    RegistryReportingPort reporting_port{};
    std::string reporting_settings_fault{};
    ReportingRequests reporting_requests{};
    bool reporting_saving{};
    std::string radio_detail{};
    bool station_idle{true};
    bool radio_plan_busy{};
    bool station_working{};
    bool station_cleanup_retry{};
    std::optional<OpenRequest> pending_open{};
    std::optional<AudioWork> pending_audio{};
    // Device recovery (V1-01): the policy, the failure its next checked
    // cleanup reports, and the scan intent captured at the loss.
    AudioRecoveryPolicy audio_recovery{};
    bool recovery_capture_fault{};
    std::optional<AudioRecoveryAttempt> recovery_failed_attempt{};
    std::optional<AudioRecoveryAttempt> reconnect_attempt{}; // Reconnect while receiving: the reopen after the checked Stop
    bool scan_resume_wanted{};
    std::optional<AudioRecoveryPolicy::Clock::time_point> scan_resume_deadline{};
    static constexpr auto scan_resume_wait = std::chrono::seconds{10};
    std::uint64_t scan_resume_epoch{};
    std::uint64_t station_command_epoch{};
    static constexpr auto stall_check_interval = std::chrono::milliseconds{500};
    AudioRecoveryPolicy::Clock::time_point next_stall_check{};
    std::optional<RxSoftwareLevel> pending_rx_level{};
    std::optional<TxSoftwareLevel> pending_tx_level{};
    std::optional<MonitorLevel> pending_monitor_level{};
    bool software_levels_dirty{};
    std::optional<std::chrono::steady_clock::time_point> software_level_save_due{};
    std::optional<AudioSettingsDraft> capture_change{};
    AudioMonitor monitor{};
    SubscriptionId monitor_subscription{};
    bool monitor_faulted{};
    RecordingPanelSnapshot recording{};
    bool recording_owned{};
    bool recording_can_stop{};
    bool recording_saving{};
    bool recording_retry{};
    bool settle_global_stop{};
    std::optional<std::chrono::steady_clock::time_point> recording_stop_deadline{};
    bool file_eof{};
    bool ale_enabled{true};
    std::uint64_t live_sequence_base{};
    std::uint64_t last_live_sequence{};
    // Model writes happen only on the control worker, and the view lock
    // protects its separately revisioned value copies.
    LocalLqaHistory local_lqa_history{};
    ExchangeHistorySnapshot exchange_view{};
    std::uint64_t exchange_revision{0U};
    std::uint64_t local_lqa_revision{1U};
    bool local_lqa_accepting{};
    std::optional<SessionStamp> embedded_producer{}; // the embedded modem's live source, once heard
    bool audio_working{};
    bool preferences_saving{};
    OperatorPhase after_stop{OperatorPhase::stopped};
    std::string source_fault{};
    bool pause_pending{};
    bool stop_pending{};
    std::optional<StationStopCause> stop_cause{};
    bool closing{};
    bool ready{};
    bool disposing{};
    bool leave_retained{};
    std::thread worker{};
    std::shared_ptr<HostSupervision> supervision{std::make_shared<HostSupervision>()};
    SupervisionJournal supervision_journal{};
    std::jthread supervision_watchdog{};
};

OperatorController::OperatorController(OperatorProviders providers, std::chrono::milliseconds block_interval) : mState{std::make_unique<State>(std::move(providers), block_interval)}
{
    if (!mState->providers.native_audio.empty())
    {
        mState->supervision_journal.start(mState->supervision, mState->providers.reception_logs_directory);
        mState->supervision_watchdog = std::jthread{[supervision = mState->supervision](std::stop_token stop)
        {
            std::mutex wait_mutex;
            std::unique_lock wait{wait_mutex};
            std::condition_variable_any wake;
            while (!stop.stop_requested())
            {
                {
                    const std::lock_guard lock{supervision->mutex};
                    supervision->policy.evaluate(supervision_now_us());
                }
                static_cast<void>(wake.wait_for(wait, stop, std::chrono::milliseconds{100}, [] { return false; }));
            }
        }};
    }
    mState->worker = std::thread([state = mState.get()] { state->run(); });
}

OperatorController::~OperatorController() noexcept
{
    {
        const std::lock_guard lock{mState->mutex};
        if (!mState->ready)
        {
            mState->disposing = true;
            mState->closing = true;
            if (mState->view.phase == OperatorPhase::stop_retry)
            {
                mState->leave_retained = true;
            }
            else if (mState->view.phase != OperatorPhase::stopping)
            {
                mState->queue_stop(StationStopCause::operator_stop);
            }
        }
    }
    mState->wake.notify_one();
    mState->worker.join();
}

std::optional<OperatorSnapshot> OperatorController::snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->view.revision == revision)
    {
        return std::nullopt;
    }
    if (!mState->view.retained_activity && !mState->activity.empty())
    {
        mState->view.retained_activity = std::make_shared<const std::vector<AleRxObservation>>(mState->activity.begin(), mState->activity.end());
    }
    auto copy = mState->view;
    mState->populate_actions(copy);
    return copy;
}

AudioSupervisionSnapshot OperatorController::audio_supervision_snapshot() const
{
    const auto& supervision = *mState->supervision;
    const std::lock_guard lock{mState->supervision->mutex};
    return {supervision.policy.snapshots(supervision_now_us()), supervision.journal_dropped, supervision.journal_fault};
}

std::optional<AudioPanelSnapshot> OperatorController::audio_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->view.revision == revision)
    {
        return std::nullopt;
    }
    auto copy = mState->audio;
    mState->populate_audio(copy);
    return copy;
}

std::optional<RecordingPanelSnapshot> OperatorController::recording_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    return mState->view.revision == revision ? std::nullopt : std::optional{mState->copy_recording()};
}

std::optional<StationPanelSnapshot> OperatorController::station_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->station_view.revision == revision)
    {
        return std::nullopt;
    }
    return mState->station_view;
}

std::optional<RadioPanelSnapshot> OperatorController::radio_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->radio_view.revision == revision)
    {
        return std::nullopt;
    }
    return mState->radio_view;
}

std::optional<OperatorExchangeSnapshot> OperatorController::exchange_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->exchange_revision == revision || mState->exchange_revision == 0U)
    {
        return std::nullopt;
    }
    return OperatorExchangeSnapshot{mState->exchange_revision, mState->exchange_view};
}

std::optional<OperatorLocalLqaSnapshot> OperatorController::local_lqa_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->local_lqa_revision == revision)
    {
        return std::nullopt;
    }
    return OperatorLocalLqaSnapshot{mState->local_lqa_revision, mState->local_lqa_history.snapshot()};
}

std::optional<LoggingPanelSnapshot> OperatorController::logging_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    return mState->logging_view.revision == revision ? std::nullopt : std::optional{mState->logging_view};
}

std::optional<ReportingPanelSnapshot> OperatorController::reporting_snapshot_after(std::uint64_t revision) const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->reporting.revision() == revision)
    {
        return std::nullopt;
    }
    auto panel = mState->reporting.panel();
    if (panel.error.empty())
    {
        panel.error = mState->reporting_settings_fault;
    }
    return panel;
}

SettingsResult OperatorController::send_one(std::uint64_t id)
{
    {
        const std::lock_guard lock{mState->mutex};
        if (mState->closing)
        {
            return {false, "The terminal is closing."};
        }
        if (const auto queued = mState->reporting_requests.request_send(id); !queued.applied)
        {
            return queued;
        }
    }
    mState->wake.notify_all();
    return {true, {}};
}

SettingsResult OperatorController::disable()
{
    {
        const std::lock_guard lock{mState->mutex};
        const auto transport = mState->reporting.transport();
        if (mState->closing || (transport != ReportingTransport::running && transport != ReportingTransport::closing))
        {
            return {false, "Reporting is not running."};
        }
        mState->reporting_requests.request_close();
    }
    mState->wake.notify_all();
    return {true, {}};
}

SettingsResult OperatorController::apply_settings(const ReportingSettingsDraft& draft)
{
    return mState->save_reporting_change(draft, std::nullopt);
}

SettingsResult OperatorController::set_automatic_send(bool enabled)
{
    return mState->save_reporting_change({}, enabled);
}

SettingsResult OperatorController::apply_answer_policy(const AnswerPolicyDraft& draft)
{
    {
        const std::lock_guard lock{mState->mutex};

        if (mState->closing)
        {
            return {false, "The terminal is closing."};
        }
    }
    // Once the station holds a record it is saved there, by the worker, and a failure
    // is shown when the save says so. Before that the earlier file is the only place
    // it can be kept: save FIRST, so a failed save is returned verbatim and nothing is
    // applied, and the dialog can never show a preference the disk does not hold.
    if (!mState->record_authoritative)
    {
        const auto saved = save_answer_policy(mState->providers.answer_policy, draft);
        if (!saved.is_ok())
        {
            return {false, std::string{saved.message}};
        }
    }

    {
        const std::lock_guard lock{mState->mutex};
        mState->answer_policy_view = draft;
        mState->pending_answer_policy = draft;
        mState->answer_policy_fault.clear(); // a successful save repaired the file
    }
    mState->wake.notify_one();
    return {true, {}};
}

bool OperatorController::station_settings_saving() const
{
    const std::lock_guard lock{mState->mutex};
    return mState->station_saving || mState->settings_handoff || mState->pending_identity.has_value() || mState->pending_answer_policy.has_value();
}

AnswerPolicyDraft OperatorController::saved_answer_policy() const
{
    const std::lock_guard lock{mState->mutex};
    return mState->answer_policy_view;
}

std::string OperatorController::answer_policy_fault() const
{
    const std::lock_guard lock{mState->mutex};
    return mState->answer_policy_fault;
}

SettingsResult OperatorController::apply_logging_settings(const LoggingSettingsDraft& draft)
{
    if (draft.file_enabled)
    {
        const auto path = replay_path_utf8(draft.path);
        if (!draft.path.is_absolute() || !path || path->size() >= LoggingSnapshot{}.path.size())
        {
            return {false, "Enter an absolute log file path under 256 UTF-8 bytes."};
        }
    }
    {
        const std::lock_guard lock{mState->mutex};
        if (mState->closing || !mState->logging_view.can_apply || mState->logging_saving)
        {
            return {false, "Logging cannot apply a change right now."};
        }
        mState->logging_saving = true;
    }
    const auto saved = save_logging_settings(mState->providers.logging_settings, draft);
    {
        const std::lock_guard lock{mState->mutex};
        mState->logging_saving = false;
        if (!saved.is_ok())
        {
            return {false, std::string{saved.message}};
        }
        if (mState->closing)
        {
            return {false, "Logging preferences were saved as the terminal closed."};
        }
        auto& view = mState->logging_view;
        view.settings = draft;
        view.can_apply = false;
        view.apply_reason = "Wait for the current Logging change to finish.";
        mState->logging_settings_fault.clear();
        mState->pending_logging = draft;
        ++view.revision;
    }
    mState->wake.notify_one();
    return {true, {}};
}

AleOperatorTools OperatorController::ale_operator_tools() const
{
    const std::lock_guard lock{mState->tools_mutex};
    return mState->tools;
}

SettingsResult OperatorController::apply_contacts(const std::vector<AleContact>& contacts)
{
    const std::lock_guard lock{mState->tools_mutex};
    const auto saved = save_contact_directory(mState->providers.contact_directory, contacts);
    if (!saved.is_ok())
    {
        return {false, std::string{saved.message}};
    }
    mState->tools.contacts = contacts;
    mState->tools.contact_warning.clear();
    return {true, {}};
}

SettingsResult OperatorController::apply_amd_presets(const std::vector<AmdPreset>& presets)
{
    const std::lock_guard lock{mState->tools_mutex};
    const auto saved = save_amd_presets(mState->providers.amd_presets, presets);
    if (!saved.is_ok())
    {
        return {false, std::string{saved.message}};
    }
    mState->tools.presets = presets;
    mState->tools.preset_warning.clear();
    return {true, {}};
}

RadioPanelCommands OperatorController::radio_commands()
{
    return {
        [this](RadioPanelAction action, std::optional<std::uint64_t> frequency)
        {
            const std::lock_guard lock{mState->mutex};
            const auto index = static_cast<std::size_t>(action);
            if (index >= mState->radio_view.actions.size() || (action == RadioPanelAction::tune &&
                (!frequency || *frequency < 1800000U || *frequency > 54000000U)))
            {
                return ModuleStatus::invalid;
            }
            if (mState->closing || mState->preferences_saving || mState->pending_radio || mState->pending_station || mState->station_working ||
                !mState->radio_view.actions[index].available)
            {
                return ModuleStatus::busy;
            }
            mState->pending_radio.emplace(State::RadioWork{action, frequency, mState->radio_view.setup});
            mState->wake.notify_one();
            return ModuleStatus::ok;
        },
        [this](const RadioSetupDraft& draft) -> SettingsResult
        {
            std::unique_lock lock{mState->mutex};
            if (mState->closing || mState->preferences_saving || mState->pending_radio || mState->pending_station ||
                mState->station_working || mState->radio_view.state != RadioPanelState::disconnected)
            {
                return {false, "Disconnect Radio before editing its setup."};
            }
            if (!valid_radio_setup(draft))
            {
                return {false, "Choose the IC-9100, a serial port, 9600 or 19200 baud, 8N1 and CAT PTT."};
            }
            mState->preferences_saving = true;
            lock.unlock();
            const auto saved = save_radio_settings(mState->providers.radio_settings, draft);
            lock.lock();
            mState->preferences_saving = false;
            if (saved != ModuleStatus::ok)
            {
                return {false, "Radio setup could not be saved. The previous setup is unchanged."};
            }
            mState->radio_view.setup = draft;
            mState->radio_view.simulated = draft.device == "fake-civ-radio";
            mState->radio_detail.clear();
            mState->radio_view.status.clear();
            auto& connect = mState->radio_view.actions[static_cast<std::size_t>(RadioPanelAction::connect)];
            if (!mState->closing && mState->station_idle)
            {
                connect = {true, ""};
            }
            mState->radio_view.revision = ++mState->view.revision;
            return {true, {}};
        }
    };
}

StationCommandResult OperatorController::configure_channels(const StationPlanDraft& plan)
{
    const auto oversized_id = [](const auto& id) { return id.size() > ale_profile_max_id_bytes; };
    const auto oversized_label = [&](const auto& item)
    {
        return oversized_id(item.id) || item.name.size() > ale_profile_max_name_bytes;
    };
    const auto oversized_group = [&](const StationScanGroup& group)
    {
        return oversized_label(group) || group.channel_ids.size() > station_channel_capacity ||
               std::ranges::any_of(group.channel_ids, oversized_id);
    };
    if (plan.channels.size() > station_channel_capacity || plan.groups.size() > station_group_capacity ||
        oversized_id(plan.selected_group_id) || std::ranges::any_of(plan.channels, oversized_label) ||
        std::ranges::any_of(plan.groups, oversized_group))
    {
        return {ModuleStatus::invalid, "The channel plan exceeds the channel, network, membership or text limits."};
    }
    const std::lock_guard lock{mState->mutex};
    if (mState->closing || mState->stop_pending || mState->view.phase == OperatorPhase::stopping || mState->view.phase == OperatorPhase::stop_retry ||
        mState->preferences_saving || mState->pending_radio || mState->pending_station || mState->station_working ||
        mState->radio_plan_busy || !mState->station_idle)
    {
        return {ModuleStatus::busy, "Wait for current station work or stop the scan."};
    }
    if (!mState->providers.station_plan.empty() && !valid_address(mState->view.station.own_address))
    {
        return {ModuleStatus::invalid, "Save your own address in ALE station before saving the channel plan."};
    }
    // An accepted plan change owns the scan from here: no resume of the old intent.
    ++mState->station_command_epoch;
    mState->scan_resume_wanted = false;
    mState->scan_resume_deadline.reset();
    mState->pending_station.emplace(State::StationWork{.action = StationAction::configure_channels, .plan = plan});
    auto& station = mState->station_view;
    station.plan_persistence = {StationPlanPhase::pending, "Saving channel plan..."};
    station.actions[static_cast<std::size_t>(StationAction::configure_channels)] = {false, "Saving channel plan..."};
    station.revision = ++mState->view.revision;
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::admit_station(StationAction action, std::uint64_t scope, std::string_view peer, bool request_lqa, std::string_view message)
{
    const std::lock_guard lock{mState->mutex};
    // Any operator station command supersedes a scan intent kept across an Audio loss.
    ++mState->station_command_epoch;
    mState->scan_resume_wanted = false;
    if (mState->closing || mState->pending_radio || mState->pending_station || mState->station_working || mState->audio_control_pending())
    {
        return {ModuleStatus::busy, "Wait for the current station or Audio action."};
    }
    if (scope != 0U && scope != mState->station_view.command_scope)
    {
        return {ModuleStatus::stale, "The station context changed. Review the current channel and retry."};
    }
    const auto index = static_cast<std::size_t>(action);
    if (index >= mState->station_view.actions.size() || !mState->station_view.actions[index].available)
    {
        return {ModuleStatus::unavailable, index < mState->station_view.actions.size() ? mState->station_view.actions[index].reason : "Invalid action."};
    }
    if (action == StationAction::send_message && peer != mState->station_view.peer)
    {
        return {ModuleStatus::stale, "Select the currently linked ALE peer."};
    }
    mState->pending_station.emplace(State::StationWork{.action = action,
                                                      .scope = scope,
                                                      .peer = std::string{peer},
                                                      .request_lqa = request_lqa,
                                                      .message = std::string{message},
                                                      .call_scan_duration_s = mState->view.station.call_scan_duration_s});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

bool OperatorController::embedded_modem() const noexcept
{
    return mState->embedded_now;
}

ModemPanelSnapshot OperatorController::modem_snapshot() const
{
    const std::lock_guard lock{mState->mutex};
    if (mState->embedded_now && mState->modem_view_revision != 0U)
    {
        auto copy = mState->modem_view;
        copy.saved = mState->modem_saved;
        copy.settings_error = mState->modem_settings_error;
        return copy;
    }
    auto panel = make_modem_panel(std::nullopt, mState->modem_saved, mState->embedded_now, !mState->providers.station_module_remote.empty(), mState->modem_detail, {});
    panel.revision = mState->modem_view_revision;
    panel.settings_error = mState->modem_settings_error;
    return panel;
}

std::string OperatorController::remember_modem_backend(const ModemBackendSettings& settings)
{
    if (settings.backend == ModemBackend::embedded && mState->providers.station_module_remote.empty())
    {
        return "This package does not include the embedded modem provider.";
    }
    if (!settings.port.empty() && !valid_port_name(settings.port))
    {
        return "That is not a valid port name.";
    }
    auto error = modem_app::terminal::save_modem_backend(mState->providers.modem_backend, settings);
    const std::lock_guard lock{mState->mutex};
    mState->modem_settings_error = error;
    ++mState->view.revision;
    if (!error.empty())
    {
        return error;
    }
    mState->modem_saved = settings;
    return {};
}

StationCommandResult OperatorController::switch_modem_backend()
{
    const std::lock_guard lock{mState->mutex};
    if (mState->closing)
    {
        return {ModuleStatus::busy, "The terminal is closing."};
    }
    if (mState->pending_modem)
    {
        return {ModuleStatus::busy, "Wait for the current modem action."};
    }
    const bool to_embedded = mState->modem_saved.backend == ModemBackend::embedded;
    if (to_embedded == mState->embedded_now)
    {
        return {ModuleStatus::ok, {}};
    }
    if (to_embedded && mState->providers.station_module_remote.empty())
    {
        return {ModuleStatus::unsupported, "This package does not include the embedded modem provider."};
    }
    if (!to_embedded && mState->link_live)
    {
        return {ModuleStatus::busy, "Disconnect the modem first."};
    }
    const bool receiving_here = !mState->audio.subscribers.empty() && mState->audio.subscribers.front().state == AudioSubscriberState::accepted;
    if (to_embedded && (receiving_here || !mState->station_idle))
    {
        return {ModuleStatus::busy, "Disable ALE receive on this PC first."};
    }
    mState->pending_modem.emplace(State::ModemWork{.kind = State::ModemWork::Kind::switch_backend, .enabled = to_embedded});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::queue_settings_choice(bool use_pc, std::uint8_t loss_policy)
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->embedded_now)
    {
        return {ModuleStatus::unsupported, "This run uses the station on this PC."};
    }
    if (mState->closing || mState->pending_modem)
    {
        return {ModuleStatus::busy, "Wait for the current modem action."};
    }
    const auto& choice = mState->modem_view.sync;
    if (use_pc ? !choice.can_use_pc : !choice.can_use_modem)
    {
        return {ModuleStatus::unavailable, "There is no settings choice to make now."};
    }
    mState->pending_modem.emplace(State::ModemWork{.kind = use_pc ? State::ModemWork::Kind::use_pc_settings : State::ModemWork::Kind::keep_modem_settings, .loss_policy = loss_policy});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::use_pc_settings(std::uint8_t loss_policy)
{
    return queue_settings_choice(true, loss_policy > 3U ? std::uint8_t{0U} : loss_policy);
}

StationCommandResult OperatorController::keep_modem_settings()
{
    return queue_settings_choice(false, 0U);
}

ModemRadioPanelSnapshot OperatorController::modem_radio_snapshot() const
{
    const std::lock_guard lock{mState->mutex};
    return mState->modem_radio_view;
}

std::uint64_t OperatorController::modem_radio_revision() const noexcept
{
    const std::lock_guard lock{mState->mutex};
    return mState->modem_radio_view.revision;
}

void OperatorController::refresh_modem_radio() noexcept
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->embedded_now || mState->closing)
    {
        return; // A station on this PC has no modem radio to read.
    }
    mState->modem_radio_refresh_due = true;
    mState->wake.notify_one();
}

StationCommandResult OperatorController::apply_modem_radio(const station::RadioSetup& setup, std::uint64_t edit_scope)
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->embedded_now)
    {
        return {ModuleStatus::unsupported, "This run uses the station on this PC. Its radio is set up on this page, not on a modem."};
    }
    if (mState->closing || mState->pending_modem)
    {
        return {ModuleStatus::busy, "Wait for the current modem action."};
    }
    const auto& radio = mState->modem_radio_view.radio;
    if (!radio.can_apply)
    {
        return {ModuleStatus::unavailable, radio.apply_blocked.empty() ? std::string{"The modem cannot take a radio setup now."} : radio.apply_blocked};
    }
    if (edit_scope != radio.edit_scope)
    {
        return {ModuleStatus::stale, "The modem's session has changed since this setup was drawn up. Look at what the modem offers now and apply again."};
    }
    mState->pending_modem.emplace(State::ModemWork{.kind = State::ModemWork::Kind::apply_radio, .radio_setup = setup, .radio_scope = edit_scope});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::connect_modem(std::string_view port)
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->embedded_now)
    {
        return {ModuleStatus::unsupported, "This run uses the station on this PC. Choose Embedded modem on the Modem tab."};
    }
    if (mState->closing)
    {
        return {ModuleStatus::busy, "The terminal is closing."};
    }
    if (!valid_port_name(port))
    {
        return {ModuleStatus::invalid, "Choose the modem's COM port."};
    }
    if (mState->link_live || mState->pending_modem)
    {
        return {ModuleStatus::busy, "The modem is already connected or connecting."};
    }
    mState->pending_modem.emplace(State::ModemWork{.kind = State::ModemWork::Kind::connect, .port = std::string{port}});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::disconnect_modem()
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->embedded_now)
    {
        return {ModuleStatus::unsupported, "There is no modem connection."};
    }
    if (mState->pending_modem)
    {
        return {ModuleStatus::busy, "Wait for the current modem action."};
    }
    mState->pending_modem.emplace(State::ModemWork{.kind = State::ModemWork::Kind::disconnect});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::resume_modem()
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->embedded_now)
    {
        return {ModuleStatus::unsupported, "This run uses the station on this PC."};
    }
    if (mState->closing || mState->pending_modem)
    {
        return {ModuleStatus::busy, "Wait for the current modem action."};
    }
    if (!mState->modem_view.resume.available)
    {
        return {ModuleStatus::unavailable, mState->modem_view.resume.reason.empty() ? std::string{"The modem cannot resume now."} : mState->modem_view.resume.reason};
    }
    mState->pending_modem.emplace(State::ModemWork{.kind = State::ModemWork::Kind::resume});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::set_modem_receive(bool enabled)
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->embedded_now)
    {
        return {ModuleStatus::unsupported, "This run uses the station on this PC."};
    }
    if (mState->closing || mState->pending_modem)
    {
        return {ModuleStatus::busy, "Wait for the current modem action."};
    }
    if (!mState->modem_view.set_receive.available)
    {
        return {ModuleStatus::unavailable, mState->modem_view.set_receive.reason.empty() ? std::string{"The modem cannot change receive now."} : mState->modem_view.set_receive.reason};
    }
    mState->pending_modem.emplace(State::ModemWork{.kind = State::ModemWork::Kind::receive, .enabled = enabled});
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::scan(StationScanAction action)
{
    switch (action)
    {
    case StationScanAction::start: return admit_station(StationAction::scan_start);
    case StationScanAction::hold: return admit_station(StationAction::scan_hold);
    case StationScanAction::resume: return admit_station(StationAction::scan_resume);
    case StationScanAction::stop: return admit_station(StationAction::scan_stop);
    }
    return {ModuleStatus::invalid, "Unknown scan action."};
}

StationCommandResult OperatorController::set_transmit_enabled(bool enabled)
{
    // Serialize persistence without holding the worker's state lock across disk I/O.
    const std::lock_guard saving{mState->tx_permission_save_mutex};
    {
        const std::lock_guard lock{mState->mutex};
        if (mState->closing) { return {ModuleStatus::busy, "The terminal is closing."}; }
        if (!enabled)
        {
            // A failed disk write cannot prevent an operator's TX stop.
            mState->pending_tx_permission = false;
            mState->tx_disable_pending = true;
            mState->wake.notify_one();
        }
    }
    // With a record the worker saves the permission there and shows a failure when
    // the save says so; admitted is not saved. Without one the earlier file is the
    // only place it can be kept, and its failure is returned at once.
    const auto saved = mState->record_authoritative ? ::modem::common::Status::success() : save_tx_permission(mState->providers.tx_permission, {enabled});
    const std::lock_guard lock{mState->mutex};
    if (!saved.is_ok())
    {
        mState->tx_permission_fault = enabled ? "TX permission could not be saved; Enable TX was not applied." :
            "Disable TX was requested, but the selection could not be saved.";
        mState->station_view.transmit_permission_fault = mState->tx_permission_fault;
        mState->station_view.revision = ++mState->view.revision;
        return {ModuleStatus::failed, mState->tx_permission_fault};
    }
    mState->tx_permission_fault.clear();
    mState->pending_tx_permission = enabled;
    if (!enabled) { mState->tx_disable_pending = true; }
    mState->wake.notify_one();
    return {ModuleStatus::ok, {}};
}

StationCommandResult OperatorController::sound(std::uint64_t scope, StationSounding kind)
{
    if (scope == 0U || (kind != StationSounding::tis && kind != StationSounding::twas))
    {
        return {ModuleStatus::invalid, "Choose the current station context and a sounding kind."};
    }
    return admit_station(kind == StationSounding::twas ? StationAction::sound_twas : StationAction::sound_tis, scope);
}

StationCommandResult OperatorController::call(std::uint64_t scope, std::string_view peer, bool request_lqa)
{
    if (scope == 0U || !valid_address(peer))
    {
        return {ModuleStatus::invalid, "Enter an individual peer address of 1 to 15 uppercase letters or digits."};
    }
    return admit_station(StationAction::call, scope, peer, request_lqa);
}

StationCommandResult OperatorController::unlink(std::uint64_t scope)
{
    return scope == 0U ? StationCommandResult{ModuleStatus::stale, "Choose the current station context."}
        : admit_station(StationAction::unlink, scope);
}

StationCommandResult OperatorController::call_with_message(std::uint64_t scope, std::string_view peer, std::string_view text)
{
    if (scope == 0U || !valid_address(peer))
    {
        return {ModuleStatus::invalid, "Enter an individual peer address of 1 to 15 uppercase letters or digits."};
    }
    if (text.empty() || !::modem::m141::ale_amd_text_valid(text))
    {
        return {ModuleStatus::invalid, "Enter 1 to 90 AMD characters in the supported ASCII range (space through underscore)."};
    }
    return admit_station(StationAction::call_with_message, scope, peer, false, text);
}

StationCommandResult OperatorController::send_message(std::uint64_t scope, std::string_view peer, std::string_view text)
{
    if (scope == 0U || !valid_address(peer))
    {
        return {ModuleStatus::invalid, "Select the currently linked ALE peer."};
    }
    if (!::modem::m141::ale_amd_text_valid(text))
    {
        return {ModuleStatus::invalid, "Enter 1 to 90 AMD characters in the supported ASCII range (space through underscore)."};
    }
    return admit_station(StationAction::send_message, scope, peer, false, text);
}

AudioActionResult OperatorController::refresh_devices()
{
    const std::lock_guard lock{mState->mutex};
    if (mState->providers.native_audio.empty())
    {
        return {ModuleStatus::unavailable, "Native audio is unavailable."};
    }
    if (!mState->can_edit_audio())
    {
        return {ModuleStatus::busy, "Wait for the current Audio operation before refreshing devices."};
    }
    mState->pending_audio.emplace(State::RefreshDevices{mState->audio.settings});
    mState->audio.status = "Refreshing Audio devices";
    ++mState->view.revision;
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::request_formats(AudioFormatTarget target, const AudioDeviceId& device)
{
    if ((target != AudioFormatTarget::capture && target != AudioFormatTarget::playback && target != AudioFormatTarget::monitor) || device.value.front() == '\0')
    {
        return {ModuleStatus::invalid, "Choose an Audio device before querying formats."};
    }
    const std::lock_guard lock{mState->mutex};
    if (mState->providers.native_audio.empty())
    {
        return {ModuleStatus::unavailable, "Native audio is unavailable."};
    }
    if (!mState->can_edit_audio())
    {
        return {ModuleStatus::busy, "Stop file replay or wait for the previous Audio operation."};
    }
    mState->pending_audio.emplace(State::QueryFormats{target, device});
    mState->format_choices(target) = {.device = device, .phase = AudioFormatQueryPhase::pending};
    ++mState->view.revision;
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::apply_settings(std::uint64_t expected_revision, const AudioSettingsDraft& draft)
{
    auto configuration = draft;
    configuration.source_kind = configuration.capture ? AudioSourceKind::device : AudioSourceKind::file;
    if (!valid_audio_settings(configuration))
    {
        return {ModuleStatus::invalid, "Choose a capture device for native input and compatible formats and levels for the selected devices."};
    }
    const std::lock_guard lock{mState->mutex};
    if (expected_revision != mState->audio.settings_revision)
    {
        return {ModuleStatus::stale, "Audio settings changed while this draft was open."};
    }
    const bool clears_capture = !configuration.capture && mState->audio.settings.capture &&
                                same_output_settings(configuration, mState->audio.settings);
    const bool cancel_restart = mState->can_clear_pending_capture() && clears_capture;
    if ((!mState->can_edit_audio() && !cancel_restart) || !mState->station_idle || mState->pending_station || mState->station_working)
    {
        return {ModuleStatus::busy, "Finish the current Audio operation or clear the pending capture selection."};
    }
    if (!clears_capture && has_endpoints(draft) && mState->providers.native_audio.empty())
    {
        return {ModuleStatus::unavailable, "Native audio selections are unavailable."};
    }
    mState->pending_audio.emplace(State::ApplyAudio{expected_revision, std::move(configuration), cancel_restart, clears_capture});
    mState->audio.status = "Validating Audio settings";
    ++mState->view.revision;
    mState->wake.notify_one();
    return {ModuleStatus::ok, "Audio settings are pending validation and save."};
}

AudioActionResult OperatorController::open_file(const std::filesystem::path& absolute_path)
{
    if (!absolute_path.is_absolute())
    {
        return {ModuleStatus::invalid, "Select an absolute WAV file path."};
    }
    const std::lock_guard lock{mState->mutex};
    if (!mState->can_configure_audio())
    {
        return {ModuleStatus::busy, "Wait for the Audio control operation or stop the current source before selecting a recording."};
    }
    if (mState->audio.settings.capture)
    {
        return {ModuleStatus::unavailable, "Clear the sound card input selection to use a recording."};
    }
    mState->select_file(absolute_path);
    mState->audio.status = "Recording selected";
    mState->audio.fault.clear();
    return {};
}

AudioActionResult OperatorController::start()
{
    {
        const std::lock_guard lock{mState->mutex};
        if (mState->audio.settings.capture || !mState->audio.file_path)
        {
            return {ModuleStatus::unavailable, "Select a Developer WAV with no capture device configured."};
        }
        const auto status = mState->queue_file_start(*mState->audio.file_path, false);
        if (status != ModuleStatus::ok)
        {
            return action_result(status, "Stop the current file replay or wait for the current Audio operation.");
        }
    }
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::pause_resume(AudioSourceStamp source)
{
    const auto status = admit_pause(source);
    return action_result(status, status == ModuleStatus::stale ? "The selected source has changed." : "Pause and resume require an active file source.");
}

AudioActionResult OperatorController::stop()
{
    return action_result(request_stop(), "There is no active source to stop.");
}

AudioActionResult OperatorController::reconnect()
{
    const std::lock_guard lock{mState->mutex};
    auto& state = *mState;
    const auto allowed = state.reconnect_state();
    if (!allowed.available)
    {
        return {ModuleStatus::unavailable, allowed.reason};
    }
    // A fresh, full attempt at the operator's own selection, inside the same
    // bounded policy: the checked Stop first while receiving, then the same
    // endpoints again; a failed reconnect is retried like any attempt.
    state.recovery_capture_fault = false;
    state.recovery_failed_attempt.reset();
    state.scan_resume_wanted = false;
    const auto attempt = state.audio_recovery.reconnect(state.audio.settings.playback.has_value() || state.audio.settings.monitor.has_value(),
                                                        AudioRecoveryPolicy::Clock::now());
    if (state.view.phase == OperatorPhase::receiving)
    {
        state.capture_change = state.audio.settings;
        state.reconnect_attempt = attempt;
        state.after_stop = OperatorPhase::stopped;
        state.source_fault.clear();
        state.queue_stop(StationStopCause::operator_stop);
        state.view.status = "Reconnecting sound-card Audio";
    }
    else
    {
        state.queue_native_start(state.audio.settings, true, attempt);
    }
    state.wake.notify_all();
    return {ModuleStatus::ok, {}};
}

AudioActionResult OperatorController::route_subscriber(AudioSourceStamp source, SubscriptionId subscriber, bool enabled)
{
    const std::lock_guard lock{mState->mutex};
    if (source.source == 0U || source != mState->audio.input.source || subscriber.value == 0U ||
        mState->audio.subscribers.empty() || subscriber != mState->audio.subscribers.front().id)
    {
        return {ModuleStatus::stale, "The selected source or subscription has changed."};
    }
    if (mState->view.station.own_address.empty() || mState->audio.subscribers.front().state == AudioSubscriberState::incompatible)
    {
        return {ModuleStatus::unsupported, "The ALE route requires an applied own address and compatible Audio format."};
    }
    const auto phase = mState->view.phase;
    if (mState->closing || mState->audio_control_pending() || (phase != OperatorPhase::receiving && phase != OperatorPhase::replaying && phase != OperatorPhase::paused))
    {
        return {ModuleStatus::busy, "Routing requires an active Audio source without a pending control operation."};
    }
    const auto state = mState->audio.subscribers.front().state;
    if ((enabled && state == AudioSubscriberState::accepted) || (!enabled && state == AudioSubscriberState::stopped))
    {
        return {};
    }
    if (!mState->station_idle || mState->pending_station || mState->station_working)
    {
        return {ModuleStatus::busy, "Stop ALE scan or exchange before changing its route."};
    }
    mState->pending_audio.emplace(State::RouteSubscriber{source, subscriber, enabled});
    mState->wake.notify_one();
    return {ModuleStatus::ok, "Audio subscriber change queued."};
}

AudioActionResult OperatorController::abort_playback(AudioPlaybackToken token)
{
    const std::lock_guard lock{mState->mutex};
    if (!mState->audio.playback || mState->audio.playback_owner.empty() || mState->audio.playback->token != token)
    {
        return {ModuleStatus::stale, "The current output request has changed."};
    }
    if (mState->closing || mState->audio_control_pending() || mState->stop_pending)
    {
        return {ModuleStatus::busy, "Audio output already has a control operation pending."};
    }
    mState->pending_audio.emplace(State::AbortOutput{token});
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::set_monitor(AudioSourceStamp source, bool enabled)
{
    const std::lock_guard lock{mState->mutex};
    if (source.source == 0U || source != mState->audio.input.source)
    {
        return {ModuleStatus::stale, "The current Audio source has changed."};
    }
    const auto phase = mState->view.phase;
    if (mState->closing || mState->audio_control_pending() || (phase != OperatorPhase::receiving && phase != OperatorPhase::replaying && phase != OperatorPhase::paused))
    {
        return {ModuleStatus::busy, "Monitoring requires an active Audio source without a pending control operation."};
    }
    if (enabled && (mState->providers.native_audio.empty() || !mState->audio.settings.monitor || !mState->audio.input.actual_format ||
        !AudioMonitor::compatible(*mState->audio.input.actual_format, mState->audio.settings.monitor->format)))
    {
        return {ModuleStatus::unsupported, "Choose a native monitor output matching the source's PCM16 format."};
    }
    mState->pending_audio.emplace(State::ChangeMonitor{source, enabled});
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::set_monitor_level(std::uint8_t volume_percent, bool muted)
{
    const std::lock_guard lock{mState->mutex};
    if (volume_percent > 100U)
    {
        return {ModuleStatus::invalid, "Choose a monitor volume from 0 to 100 percent."};
    }
    if (mState->closing)
    {
        return {ModuleStatus::unavailable, "Audio is closing."};
    }
    mState->pending_monitor_level = State::MonitorLevel{volume_percent, muted};
    ++mState->view.revision;
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::set_rx_software_level(AudioSourceStamp source, SubscriptionId subscriber, std::uint32_t level)
{
    const std::lock_guard lock{mState->mutex};
    if (level > software_level_unity)
    {
        return {ModuleStatus::invalid, "Choose a software level from 0 to 10000."};
    }
    if (source.source == 0U || source != mState->audio.input.source || subscriber.value == 0U ||
        mState->audio.subscribers.empty() || subscriber != mState->audio.subscribers.front().id)
    {
        return {ModuleStatus::stale, "The live ALE source or subscriber has changed."};
    }
    if (!mState->can_adjust_rx_level())
    {
        return {ModuleStatus::unavailable, "Start live Audio input to adjust the ALE input level."};
    }
    mState->pending_rx_level = State::RxSoftwareLevel{source, subscriber, level};
    ++mState->view.revision;
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::set_tx_software_level(std::uint64_t playback_stream, std::uint32_t level)
{
    const std::lock_guard lock{mState->mutex};
    if (level > software_level_unity)
    {
        return {ModuleStatus::invalid, "Choose a software level from 0 to 10000."};
    }
    if (playback_stream == 0U || playback_stream != mState->audio.native.playback_stream)
    {
        return {ModuleStatus::stale, "The modem output configuration has changed."};
    }
    if (!mState->can_adjust_tx_level())
    {
        return {ModuleStatus::unavailable, "Configure an active PCM16 modem output to adjust its software level."};
    }
    mState->pending_tx_level = State::TxSoftwareLevel{playback_stream, level};
    ++mState->view.revision;
    mState->wake.notify_one();
    return {};
}

AudioActionResult OperatorController::set_recording_direction(RecordingDirection direction)
{
    if (!valid_recording_direction(direction))
    {
        return {ModuleStatus::invalid, "Choose RX, TX or Both."};
    }
    {
        const std::lock_guard lock{mState->mutex};
        if (!mState->can_set_recording_direction())
        {
            return {ModuleStatus::busy, "Finish the current Recording before changing direction."};
        }
        mState->recording_saving = true;
        ++mState->view.revision;
    }
    const auto saved = save_recording_direction(mState->providers.recording_settings, direction);
    const std::lock_guard lock{mState->mutex};
    mState->recording_saving = false;
    ++mState->view.revision;
    if (saved != ModuleStatus::ok)
    {
        return {saved, "The Recording choice could not be saved."};
    }
    mState->recording.settings_warning.clear();
    mState->recording.direction = direction;
    return {ModuleStatus::ok, {}};
}

AudioActionResult OperatorController::start_recording(AudioSourceStamp source, const std::filesystem::path& destination)
{
    return start_recording({.direction = RecordingDirection::rx, .rx_source = source, .rx_path = destination});
}

AudioActionResult OperatorController::start_recording(const RecordingStartRequest& request)
{
    if (!valid_recording_direction(request.direction))
    {
        return {ModuleStatus::invalid, "Choose RX, TX or Both."};
    }
    const auto valid_path = [](const std::filesystem::path& path)
    {
        const auto encoded = replay_path_utf8(path);
        return path.is_absolute() && encoded && !encoded->empty() && encoded->size() <= file_audio_path_max_bytes;
    };
    if ((records_rx(request.direction) && !valid_path(request.rx_path)) ||
        (records_tx(request.direction) && !valid_path(request.tx_path)))
    {
        return {ModuleStatus::invalid, "Choose an absolute destination for each WAV file."};
    }
    if (request.direction == RecordingDirection::both &&
        (request.rx_path.lexically_normal() == request.tx_path.lexically_normal() ||
         request.rx_path.lexically_normal() == RecordingCollection::timing_path_for(request.tx_path).lexically_normal()))
    {
        return {ModuleStatus::invalid, "Choose distinct RX and TX destinations."};
    }
    const std::lock_guard lock{mState->mutex};
    if ((records_rx(request.direction) && request.rx_source.source != 0U && request.rx_source != mState->audio.input.source) ||
        (records_tx(request.direction) && request.tx_stream != 0U && request.tx_stream != mState->audio.native.playback_stream))
    {
        return {ModuleStatus::stale, "The selected Audio input or modem output has changed."};
    }
    const auto ready = mState->recording_availability(request.direction);
    if (!ready.available)
    {
        return {ModuleStatus::unavailable, ready.reason};
    }
    if ((records_rx(request.direction) && request.rx_source.source == 0U) || (records_tx(request.direction) && request.tx_stream == 0U))
    {
        return {ModuleStatus::stale, "Refresh the Audio input or modem output selection."};
    }

    auto& audio = mState->audio;
    auto& recording = mState->recording;
    const auto rx_format = records_rx(request.direction) ? audio.input.actual_format : std::nullopt;
    const auto tx_format = records_tx(request.direction) ? std::optional{audio.native.actual_playback->format} : std::nullopt;
    audio.recording = {};
    recording.tx = {};
    recording.timing_path.reset();
    recording.timing_detail.clear();
    if (records_rx(request.direction))
    {
        audio.recording = {.state = AudioRecordingState::starting, .path = request.rx_path, .format = rx_format};
    }
    if (records_tx(request.direction))
    {
        recording.tx = {.state = AudioRecordingState::starting, .path = request.tx_path, .format = tx_format};
    }
    mState->pending_audio.emplace(State::StartRecording{request, rx_format, tx_format});
    ++mState->view.revision;
    mState->wake.notify_one();
    return {ModuleStatus::ok, "Recording start queued."};
}

AudioActionResult OperatorController::stop_recording()
{
    const std::lock_guard lock{mState->mutex};
    const auto ready = mState->recording_stop_availability();
    if (!ready.available)
    {
        return {ModuleStatus::unavailable, ready.reason};
    }
    mState->pending_audio.emplace(State::StopRecording{});
    ++mState->view.revision;
    mState->wake.notify_one();
    return {ModuleStatus::ok, "Recording stop queued."};
}

SettingsResult OperatorController::apply_settings(const StationDraft& draft)
{
    std::unique_lock lock{mState->mutex};
    ++mState->station_command_epoch;
    mState->scan_resume_wanted = false;
    if (!mState->can_edit_audio() || !mState->station_idle || mState->pending_station || mState->pending_radio || mState->station_working)
    {
        return {false, "Stop file replay or wait for the current station or Audio change."};
    }
    if (auto error = settings_error(draft); !error.empty())
    {
        return {false, std::string{error}};
    }
    // A link timeout that nothing would hold is not applied, and the result gives the
    // reason: no record yet, or a station without the setting.
    if (draft.link_timeout_s != mState->view.station.link_timeout_s && !mState->view.link_timeout.available)
    {
        return {false, mState->view.link_timeout.reason.empty() ? std::string{"The link timeout cannot be changed on this station."} : mState->view.link_timeout.reason};
    }
    mState->preferences_saving = true;
    lock.unlock();
    const auto& path = mState->providers.station_settings;
    std::error_code directory_error;
    const bool in_record = mState->record_authoritative;
    if (!in_record && !path.empty() && path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), directory_error);
    }
    // With a record the worker saves the identity there; the earlier file is not written.
    const bool saved = in_record || (!directory_error && (path.empty() || save_station_draft(path, draft).is_ok()));
    lock.lock();
    mState->preferences_saving = false;
    if (!saved)
    {
        return {false, "ALE station identity could not be saved. The previous identity is unchanged."};
    }
    if (!mState->closing && !mState->stop_pending && mState->view.phase == OperatorPhase::receiving &&
        mState->view.station.own_address != draft.own_address && mState->ale_enabled && !mState->audio.subscribers.empty())
    {
        mState->pending_audio.emplace(State::RouteSubscriber{mState->audio.input.source, mState->audio.subscribers.front().id, true, true});
        mState->wake.notify_one();
    }
    if (mState->record_authoritative)
    {
        mState->pending_identity = draft;
        mState->wake.notify_one();
    }
    mState->view.station = draft;
    mState->view.station_settings_warning.clear();
    ++mState->view.revision;
    return {true, {}};
}

ModuleStatus OperatorController::open_replay(std::filesystem::path absolute_path)
{
    if (!absolute_path.is_absolute())
    {
        return ModuleStatus::invalid;
    }
    {
        const std::lock_guard lock{mState->mutex};
        const auto status = mState->queue_file_start(std::move(absolute_path), true);
        if (status != ModuleStatus::ok)
        {
            return status;
        }
    }
    mState->wake.notify_one();
    return ModuleStatus::ok;
}

ModuleStatus OperatorController::pause_resume() noexcept
{
    return admit_pause(std::nullopt);
}

ModuleStatus OperatorController::admit_pause(std::optional<AudioSourceStamp> source) noexcept
{
    {
        const std::lock_guard lock{mState->mutex};
        if (source && (source->source == 0U || *source != mState->audio.input.source))
        {
            return ModuleStatus::stale;
        }
        const auto phase = mState->view.phase;
        if ((phase != OperatorPhase::replaying && phase != OperatorPhase::paused) || mState->pause_pending || mState->closing)
        {
            return ModuleStatus::unavailable;
        }
        mState->pause_pending = true;
        ++mState->view.revision;
    }
    mState->wake.notify_one();
    return ModuleStatus::ok;
}

ModuleStatus OperatorController::request_stop() noexcept
{
    {
        const std::lock_guard lock{mState->mutex};
        mState->cancel_audio_recovery(); // the operator's Stop wins any recovery
        if (!mState->can_stop_replay() || mState->ready || mState->leave_retained)
        {
            return ModuleStatus::unavailable;
        }
        mState->queue_stop(StationStopCause::operator_stop);
    }
    mState->wake.notify_one();
    return ModuleStatus::ok;
}

void OperatorController::request_close() noexcept
{
    {
        const std::lock_guard lock{mState->mutex};
        mState->cancel_audio_recovery();
        if (mState->ready || mState->closing)
        {
            return;
        }
        mState->closing = true;
        const auto phase = mState->view.phase;
        if (phase != OperatorPhase::stopping && phase != OperatorPhase::stop_retry)
        {
            mState->queue_stop(StationStopCause::operator_stop);
        }
        ++mState->view.revision;
    }
    mState->wake.notify_one();
}

bool OperatorController::close_ready() const noexcept
{
    const std::lock_guard lock{mState->mutex};
    return mState->ready;
}

bool OperatorController::can_exit_with_retained_cleanup() const noexcept
{
    const std::lock_guard lock{mState->mutex};
    return mState->view.phase == OperatorPhase::stop_retry && !mState->ready && mState->retained_exit_allowed();
}

ModuleStatus OperatorController::exit_with_retained_cleanup() noexcept
{
    {
        const std::lock_guard lock{mState->mutex};
        if (mState->view.phase != OperatorPhase::stop_retry || mState->ready)
        {
            return ModuleStatus::unavailable;
        }
        if (!mState->retained_exit_allowed())
        {
            return ModuleStatus::busy;
        }
        mState->closing = true;
        mState->leave_retained = true;
    }
    mState->wake.notify_one();
    return ModuleStatus::ok;
}

} // namespace modem_app::terminal
