/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "resource_claim.hpp"
#include "terminal/ale_station.hpp"
#include "terminal/module.hpp"
#include "terminal/station_host.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>

namespace modem_app::terminal
{

// What a closed HTTP client ended with: its last snapshot and the completion
// it still held, if the host had not polled it.
struct HttpClientFinal
{
    HttpClientSnapshot snapshot{};
    std::optional<HttpCompletion> completion{};
};

struct ModuleId
{
    std::uint64_t value{};
    friend constexpr bool operator==(ModuleId, ModuleId) noexcept = default;
};

enum class ModuleRole : std::uint8_t
{
    lifecycle,
    file_audio,
    ale_receive,
    radio,
    native_audio,
    recording,
    logging,
    http_client,
    ale_station
};

struct ModuleDiagnostics
{
    ModuleDiagnostic last{};
    std::array<char, 160U> native_load_error{};
};

// One registry in the process, accessed only by its serialized control owner.
// IDs are non-owning and process-unique. No producer handles, callbacks or
// function pointers escape. A failed close retains the entire entry and can
// be retried with the same ID. Call checked shutdown before destroying this
// owner. If destruction cannot complete shutdown, the process retains this
// registry and answers replacement loads with an error until restart.
struct HostSupervision;

class ModuleRegistry
{
public:
    static constexpr std::size_t capacity = 8U;

    explicit ModuleRegistry(std::shared_ptr<HostSupervision> supervision = {}) noexcept;
    ~ModuleRegistry() noexcept;
    ModuleRegistry(const ModuleRegistry&) = delete;
    ModuleRegistry& operator=(const ModuleRegistry&) = delete;
    ModuleRegistry(ModuleRegistry&&) = delete;
    ModuleRegistry& operator=(ModuleRegistry&&) = delete;

    [[nodiscard]] static bool restart_required() noexcept;
    [[nodiscard]] ModuleResult<ModuleId> load(const std::filesystem::path& absolute_path, std::span<const ModuleId> dependencies = {}) noexcept;
    [[nodiscard]] ModuleStatus create(ModuleId module, SessionStamp session, ModuleRole role = ModuleRole::lifecycle, Resources resources = Resources::none) noexcept;
    // Creates a local station: a station provider that runs on this PC with the
    // host's Radio and Audio, reached through the services. The registry keeps
    // its own copy of the bundle for the life of the entry, so the host's service
    // objects must outlive the entry. A bundle without the core is refused. The
    // module must offer the owner-step view; the host calls step_station on every
    // tick from creation until close_station reports ok.
    [[nodiscard]] ModuleStatus create_local_station(ModuleId module, SessionStamp session, const LocalStationServices& services) noexcept;
    [[nodiscard]] ModuleStatus configure_file(ModuleId module, SessionStamp session, std::string_view path, AudioSourceStamp source) noexcept;
    [[nodiscard]] ModuleStatus configure_ale(ModuleId module, SessionStamp session, const AleRxProfile& profile) noexcept;
    [[nodiscard]] ModuleStatus configure_radio(ModuleId module, SessionStamp session, const RadioEndpoint& endpoint) noexcept;
    [[nodiscard]] ModuleResult<AudioListResult> enumerate_audio(ModuleId module, SessionStamp session, AudioDirection direction, std::span<AudioDeviceDescriptor> output) noexcept;
    [[nodiscard]] ModuleResult<AudioListResult> audio_formats(ModuleId module, SessionStamp session, AudioDirection direction, const AudioDeviceId& device, std::span<AudioFormat> output) noexcept;
    [[nodiscard]] ModuleStatus supports_audio(ModuleId module, SessionStamp session, AudioDirection direction, const AudioEndpointSelection& endpoint) noexcept;
    [[nodiscard]] ModuleStatus configure_native_audio(ModuleId module, SessionStamp session, const NativeAudioConfiguration& configuration) noexcept;
    [[nodiscard]] ModuleResult<AudioNativeSnapshot> native_audio_snapshot(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<AudioHardwareLevel> hardware_audio_level(ModuleId module, SessionStamp session, AudioDirection direction) noexcept;
    [[nodiscard]] ModuleResult<AudioHardwareLevel> set_hardware_audio_level(ModuleId module, SessionStamp session, AudioDirection direction, AudioLevelSetting level) noexcept;
    [[nodiscard]] ModuleStatus start(ModuleId module) noexcept;
    [[nodiscard]] ModuleResult<RadioTicket> submit_radio(ModuleId module, SessionStamp session, const RadioRequest& request) noexcept;
    [[nodiscard]] ModuleResult<std::optional<RadioCompletion>> poll_radio_operation(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<RadioSnapshot> radio_snapshot(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus cancel_radio_key(ModuleId module, SessionStamp session, RadioTicket ticket) noexcept;
    [[nodiscard]] ModuleResult<AudioCaptureResult> read_capture(ModuleId module, SessionStamp session, std::span<std::byte> buffer) noexcept;
    void note_audio_ingress(ModuleId module, const AudioBlockInfo& block) noexcept;
    [[nodiscard]] ModuleResult<AudioInputSnapshot> input_snapshot(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<std::optional<std::uint64_t>> file_total_frames(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<AudioPlaybackToken> begin_audio_playback(ModuleId module, SessionStamp session, std::uint64_t stream) noexcept;
    [[nodiscard]] ModuleStatus submit_audio_playback(ModuleId module, AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes) noexcept;
    [[nodiscard]] ModuleStatus finish_audio_playback(ModuleId module, AudioPlaybackToken token, std::uint64_t end_frame) noexcept;
    [[nodiscard]] ModuleResult<AudioPlaybackProgress> audio_playback_progress(ModuleId module, AudioPlaybackToken token) noexcept;
    [[nodiscard]] ModuleStatus abort_audio_playback(ModuleId module, AudioPlaybackToken token) noexcept;
    [[nodiscard]] ModuleStatus finish_ale_file(ModuleId module, SessionStamp session, std::uint64_t end_frame) noexcept;
    [[nodiscard]] ModuleStatus submit_ale(ModuleId module, const AudioBlockInfo& block, std::span<const std::byte> pcm,
                                          std::uint32_t input_level = ale_unadjusted_input_level) noexcept;
    [[nodiscard]] ModuleStatus gap_ale(ModuleId module, const AudioDiscontinuity& gap) noexcept;
    [[nodiscard]] ModuleResult<std::optional<AleRxObservation>> poll_ale_observation(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<AleRxProgress> ale_progress(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus fence_ale_channel(ModuleId module, SessionStamp session, const AleStationRxContext& context) noexcept;
    [[nodiscard]] ModuleStatus poll_ale_protocol(ModuleId module, SessionStamp session, ::modem_app::AleProtocolObservation& observation) noexcept;
    [[nodiscard]] ModuleResult<AleStationRxActivity> ale_station_activity(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus configure_recording(ModuleId module, AudioSourceStamp source, std::string_view path, const AudioFormat& format) noexcept;
    [[nodiscard]] ModuleStatus submit_recording(ModuleId module, const AudioBlockInfo& block, std::span<const std::byte> bytes) noexcept;
    [[nodiscard]] ModuleResult<RecordingProgress> recording_progress(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<RecordingProgress> close_recording(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus set_logging_filter(ModuleId module, SessionStamp session, LogLevel level,
                                                  LogCategory category) noexcept;
    [[nodiscard]] ModuleStatus submit_log(ModuleId module, SessionStamp session, const LogRecord& record) noexcept;
    [[nodiscard]] ModuleResult<std::size_t> drain_log_display(ModuleId module, SessionStamp session,
                                                             std::span<LogRecord> out) noexcept;
    [[nodiscard]] ModuleStatus set_logging_file(ModuleId module, SessionStamp session, std::string_view path) noexcept;
    [[nodiscard]] ModuleResult<LoggingSnapshot> logging_snapshot(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<LoggingSnapshot> close_logging(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<HttpTicket> submit_http(ModuleId module, SessionStamp session, const HttpPostRequest& request) noexcept;
    [[nodiscard]] ModuleResult<std::optional<HttpCompletion>> poll_http(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus cancel_http(ModuleId module, SessionStamp session, HttpTicket ticket) noexcept;
    [[nodiscard]] ModuleResult<HttpClientSnapshot> http_snapshot(ModuleId module, SessionStamp session) noexcept;
    // Stops, drains and releases the client, and returns what it ended with,
    // including a completion the host had not polled yet.
    [[nodiscard]] ModuleResult<HttpClientFinal> close_http(ModuleId module, SessionStamp session) noexcept;
    // The complete ALE station role. These forward to the provider on the
    // registry's control owner, so the seven provider calls are never made
    // concurrently. Every argument and result is a bounded copy; the request
    // view need only live until submit_station returns.
    [[nodiscard]] ModuleResult<station::ProviderInfo> station_info(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<station::SubmitStatus> submit_station(ModuleId module, SessionStamp session,
                                                                     const station::StationRequestView& request) noexcept;
    [[nodiscard]] ModuleResult<station::ResultCount> poll_station_results(ModuleId module, SessionStamp session,
                                                                          std::span<station::StationCommandResult> results) noexcept;
    [[nodiscard]] ModuleResult<station::SnapshotCopy> copy_station_snapshot(ModuleId module, SessionStamp session, station::Revision after,
                                                                            station::Snapshot& snapshot) noexcept;
    [[nodiscard]] ModuleResult<station::EventBatch> read_station_events(ModuleId module, SessionStamp session, station::EventCursor cursor,
                                                                        std::span<station::StationEvent> events) noexcept;
    [[nodiscard]] ModuleResult<station::DetachStatus> request_station_detach(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<station::ProviderLifecycle> station_lifecycle(ModuleId module, SessionStamp session) noexcept;
    // Asks the provider to detach and closes it once it reports that it has
    // drained. Until then this returns busy and keeps the whole entry, so
    // results and events stay readable and the call can be repeated. On ok
    // it returns the provider's final lifecycle, which says what became of the station:
    // stopped for a local station, continuing or unknown for a remote one.
    // close() and shutdown() apply the same rule without returning it.
    [[nodiscard]] ModuleResult<station::ProviderLifecycle> close_station(ModuleId module, SessionStamp session) noexcept;
    // The station's owner step. Valid while the entry is running, which includes
    // the time close_station keeps answering busy until the provider has drained.
    // A station call, a step or a lifecycle call into a station root does not
    // nest: while one runs, any of those, and load, create, start, close and
    // shutdown, answer busy. Typed device forwards underneath stay allowed.
    [[nodiscard]] ModuleStatus step_station(ModuleId module, SessionStamp session) noexcept;
    // False while the station holds any admitted command, activity, cleanup or
    // result the host has not taken. The host's manual Radio gate asks this.
    [[nodiscard]] ModuleResult<bool> station_idle(ModuleId module, SessionStamp session) noexcept;
    // Stops the station for the stated cause with checked cleanup: ok when it is
    // finished, busy while the host's steps are still finishing it, and any other
    // status for a hard failure that a repeated call retries. It is guarded and
    // serialized like the owner step and is valid for as long as the owner step is.
    [[nodiscard]] ModuleStatus stop_station(ModuleId module, SessionStamp session, StationStopCause cause) noexcept;
    // A remote station provider's connection, which the host makes and reads on the
    // control owner. Connect opens the named serial port and starts the handshake; it
    // sends no station command. Both answer unsupported for a provider that is not
    // remote. They are guarded like the owner step.
    [[nodiscard]] ModuleStatus connect_remote(ModuleId module, SessionStamp session, std::string_view port) noexcept;
    [[nodiscard]] ModuleResult<RemoteLinkStatus> remote_status(ModuleId module, SessionStamp session) noexcept;
    // Ends the connection with a Detach and closes the port; the module stays for a new connect.
    [[nodiscard]] ModuleStatus disconnect_remote(ModuleId module, SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus close(ModuleId module) noexcept;
    [[nodiscard]] ModuleStatus shutdown() noexcept;
    [[nodiscard]] ModuleDiagnostics diagnostics() const noexcept;

private:
    [[nodiscard]] ModuleStatus create_entry(ModuleId module, SessionStamp session, ModuleRole role, Resources resources, const LocalStationServices* services) noexcept;
    [[nodiscard]] ModuleStatus close_entry(ModuleId module, SessionStamp session, RecordingProgress* recording, LoggingSnapshot* logging,
                                           HttpClientFinal* http = nullptr, station::ProviderLifecycle* station = nullptr) noexcept;
    struct State;
    std::unique_ptr<State> mState;
};

} // namespace modem_app::terminal
