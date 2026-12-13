/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_exchange_history.hpp"
#include "ale_station_panel_contract.hpp"
#include "answer_policy_store.hpp"
#include "audio_panel_contract.hpp"
#include "local_lqa_history.hpp"
#include "logging_panel_contract.hpp"
#include "modem_backend_store.hpp"
#include "modem_panel_contract.hpp"
#include "modem_radio_panel.hpp"
#include "operator_contract.hpp"
#include "radio_panel_contract.hpp"
#include "recording_panel_contract.hpp"
#include "reporting_panel_contract.hpp"
#include "shared/station/amd_presets.hpp"
#include "shared/station/contact_directory.hpp"
#include "tx_permission_store.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace modem_app::terminal
{

struct OperatorProviders
{
    std::filesystem::path audio;
    std::filesystem::path ale;
    std::filesystem::path native_audio{};
    std::filesystem::path audio_settings{};
    std::filesystem::path recording{};
    // The radio provider; empty when this package ships none.
    std::filesystem::path radio{};
    std::filesystem::path station_plan{};
    std::filesystem::path station_settings{};
    std::filesystem::path radio_settings{};
    std::filesystem::path contact_directory{};
    std::filesystem::path amd_presets{};
    std::filesystem::path logging{};
    std::filesystem::path logging_settings{};
    // The optional HTTP client provider; empty when this package ships none.
    std::filesystem::path network{};
    std::filesystem::path reporting_settings{};
    std::filesystem::path answer_policy{};
    std::filesystem::path tx_permission{};
    std::filesystem::path recording_settings{};
    std::filesystem::path recordings_directory{};
    std::filesystem::path reception_logs_directory{};
    std::filesystem::path exchange_history{};
    // The local ALE station module; empty when this package ships none, which
    // leaves every station action unavailable.
    std::filesystem::path station_module{};
    // The one authoritative file of the station's settings. Empty means the
    // settings cannot be saved; the files of earlier versions are read once to
    // fill it and are never written.
    std::filesystem::path station_record{};
    // The small file that keeps this installation's station identity across runs.
    std::filesystem::path station_installation{};
    // The embedded modem: the remote station module this package ships, the file that
    // remembers where the station runs, and whether THIS run uses the modem. The choice
    // in the file is restored at start; an admitted idle switch can also move the station.
    std::filesystem::path station_module_remote{};
    std::filesystem::path modem_backend{};
    bool embedded_modem{};
    // Reuse the startup read that selected the backend, including its error.
    std::optional<ModemBackendLoad> modem_backend_loaded{};
};

// Copied on Settings open and after a tool is saved, outside the receive snapshots.
struct AleOperatorTools
{
    std::vector<AleContact> contacts{};
    std::vector<AmdPreset> presets{};
    std::string contact_warning{};
    std::string preset_warning{};
};

struct OperatorLocalLqaSnapshot
{
    std::uint64_t revision{};
    LocalLqaHistorySnapshot history{};
};

struct OperatorExchangeSnapshot
{
    std::uint64_t revision{};
    ExchangeHistorySnapshot history{};
};

// The worker exclusively owns the replay session. Public calls only update the
// bounded command state or copy the current view. The window may close after
// close_ready(), including after deliberate retention on failed teardown.
class OperatorController final : public AudioPanelCommands, public StationPanelCommands, public ReportingPanelCommands
{
public:
    explicit OperatorController(OperatorProviders providers, std::chrono::milliseconds block_interval = std::chrono::milliseconds{10});
    ~OperatorController() noexcept;
    OperatorController(const OperatorController&) = delete;
    OperatorController& operator=(const OperatorController&) = delete;

    [[nodiscard]] std::optional<OperatorSnapshot> snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] AudioSupervisionSnapshot audio_supervision_snapshot() const;
    [[nodiscard]] std::optional<AudioPanelSnapshot> audio_snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] std::optional<RecordingPanelSnapshot> recording_snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] AudioActionResult set_recording_direction(RecordingDirection direction);
    [[nodiscard]] AudioActionResult start_recording(const RecordingStartRequest& request);
    [[nodiscard]] std::optional<StationPanelSnapshot> station_snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] std::optional<RadioPanelSnapshot> radio_snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] std::optional<OperatorLocalLqaSnapshot> local_lqa_snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] std::optional<OperatorExchangeSnapshot> exchange_snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] std::optional<LoggingPanelSnapshot> logging_snapshot_after(std::uint64_t revision) const;
    [[nodiscard]] SettingsResult apply_logging_settings(const LoggingSettingsDraft& draft);
    // The automatic-answer preference (V1-03): saves to its own file first -
    // a failed save is returned, never shown as applied - then hands the
    // preference to the station runtime on the worker. Nothing here arms TX,
    // reconfigures the station or touches an existing link.
    [[nodiscard]] SettingsResult apply_answer_policy(const AnswerPolicyDraft& draft);
    [[nodiscard]] AnswerPolicyDraft saved_answer_policy() const;
    // True while an admitted identity or answer change is queued, being applied or
    // being saved by the station. The fault of a failed save is shown through the
    // snapshot's station settings warning and answer_policy_fault().
    [[nodiscard]] bool station_settings_saving() const;
    // Non-empty when the saved preference could not be LOADED (the default
    // then stands in, said rather than silent); a successful save clears it.
    [[nodiscard]] std::string answer_policy_fault() const;
    [[nodiscard]] std::optional<ReportingPanelSnapshot> reporting_snapshot_after(std::uint64_t revision) const;
    // Reporting: send_one only queues the operator's one explicit send for the
    // control worker, which revalidates it; admission is not completion.
    [[nodiscard]] SettingsResult send_one(std::uint64_t id) override;
    [[nodiscard]] SettingsResult disable() override;
    [[nodiscard]] SettingsResult set_automatic_send(bool enabled) override;
    [[nodiscard]] SettingsResult apply_settings(const ReportingSettingsDraft& draft) override;
    [[nodiscard]] RadioPanelCommands radio_commands();
    [[nodiscard]] AleOperatorTools ale_operator_tools() const;
    // The Modem tab. The snapshot is a copy of what the station provider last said;
    // none of the calls below sends a station command except the receive switch, which
    // is the operator's own. Connect opens the COM port and reads the modem; it sets
    // nothing on it.
    [[nodiscard]] ModemPanelSnapshot modem_snapshot() const;
    // Remembers where the next start runs the station. Empty when saved, else why not.
    [[nodiscard]] std::string remember_modem_backend(const ModemBackendSettings& settings);
    [[nodiscard]] StationCommandResult connect_modem(std::string_view port);
    [[nodiscard]] StationCommandResult disconnect_modem();
    [[nodiscard]] StationCommandResult set_modem_receive(bool enabled);
    // Clears the hold a modem keeps after it lost its controller: its own command, and the
    // operator's to give. It starts no transmission and changes no setting.
    [[nodiscard]] StationCommandResult resume_modem();
    // Moves the ALE station to where the saved choice says (this PC or the modem) without
    // restarting. Refused, with the reason, unless the station is idle: ALE receive on this
    // PC is off, or the modem is disconnected. Nothing else of the PC is touched.
    [[nodiscard]] StationCommandResult switch_modem_backend();
    // The operator's answer when the modem's settings differ from modem-terminal's. Neither
    // is ever done on its own. The first sends the PC profile to the modem, saved there; the
    // second saves the modem's record as the PC profile and keeps the old one as a backup.
    // loss_policy: 1, 2 or 3 when neither side has chosen one (the modem will not start receive
    // or a scan with none), else 0.
    [[nodiscard]] StationCommandResult use_pc_settings(std::uint8_t loss_policy = 0U);
    [[nodiscard]] StationCommandResult keep_modem_settings();
    // The Radio tab when the station runs on the modem: the modem's radio catalog, its
    // saved setup and what it bound, as last read, and what became of the last setup
    // sent. With the station on this PC the snapshot says so and holds nothing else.
    // The revision moves when the snapshot changed, so a view copies it only then.
    [[nodiscard]] ModemRadioPanelSnapshot modem_radio_snapshot() const;
    [[nodiscard]] std::uint64_t modem_radio_revision() const noexcept;
    // Asks the modem for its radio records again: the Radio tab was opened, or the
    // operator pressed Refresh. One read however often it is asked while one is due.
    void refresh_modem_radio() noexcept;
    // Sends the operator's setup to the modem, which saves it and hands it to its radio
    // service. edit_scope is the snapshot's, from the records the setup was drawn up
    // on. Ok means queued for the modem; the snapshot then tells accepted, saved,
    // refused, failed or unanswered apart. It goes to the modem through the station
    // provider and nowhere else: no radio or audio device of this PC is opened.
    [[nodiscard]] StationCommandResult apply_modem_radio(const station::RadioSetup& setup, std::uint64_t edit_scope);
    // Where the station runs now.
    [[nodiscard]] bool embedded_modem() const noexcept;
    [[nodiscard]] SettingsResult apply_contacts(const std::vector<AleContact>& contacts);
    [[nodiscard]] SettingsResult apply_amd_presets(const std::vector<AmdPreset>& presets);

    [[nodiscard]] StationCommandResult configure_channels(const StationPlanDraft& plan) override;
    [[nodiscard]] StationCommandResult scan(StationScanAction action) override;
    [[nodiscard]] StationCommandResult set_transmit_enabled(bool enabled) override;
    [[nodiscard]] StationCommandResult sound(std::uint64_t scope, StationSounding kind) override;
    [[nodiscard]] StationCommandResult call(std::uint64_t scope, std::string_view peer, bool request_lqa) override;
    [[nodiscard]] StationCommandResult unlink(std::uint64_t scope) override;
    [[nodiscard]] StationCommandResult call_with_message(std::uint64_t scope, std::string_view peer, std::string_view text) override;
    [[nodiscard]] StationCommandResult send_message(std::uint64_t scope, std::string_view peer, std::string_view text) override;

    [[nodiscard]] AudioActionResult refresh_devices() override;
    [[nodiscard]] AudioActionResult request_formats(AudioFormatTarget target, const AudioDeviceId& device) override;
    [[nodiscard]] AudioActionResult apply_settings(std::uint64_t expected_revision, const AudioSettingsDraft& draft) override;
    [[nodiscard]] AudioActionResult open_file(const std::filesystem::path& absolute_path) override;
    [[nodiscard]] AudioActionResult start() override;
    [[nodiscard]] AudioActionResult pause_resume(AudioSourceStamp source) override;
    [[nodiscard]] AudioActionResult stop() override;
    [[nodiscard]] AudioActionResult route_subscriber(AudioSourceStamp source, SubscriptionId subscriber, bool enabled) override;
    [[nodiscard]] AudioActionResult abort_playback(AudioPlaybackToken token) override;
    [[nodiscard]] AudioActionResult set_monitor(AudioSourceStamp source, bool enabled) override;
    [[nodiscard]] AudioActionResult reconnect() override;
    [[nodiscard]] AudioActionResult set_monitor_level(std::uint8_t volume_percent, bool muted) override;
    [[nodiscard]] AudioActionResult start_recording(AudioSourceStamp source, const std::filesystem::path& destination) override;
    [[nodiscard]] AudioActionResult stop_recording() override;
    [[nodiscard]] AudioActionResult set_rx_software_level(AudioSourceStamp source, SubscriptionId subscriber, std::uint32_t level) override;
    [[nodiscard]] AudioActionResult set_tx_software_level(std::uint64_t playback_stream, std::uint32_t level) override;
    [[nodiscard]] SettingsResult apply_settings(const StationDraft& draft);
    [[nodiscard]] ModuleStatus open_replay(std::filesystem::path absolute_path);
    [[nodiscard]] ModuleStatus pause_resume() noexcept;
    [[nodiscard]] ModuleStatus request_stop() noexcept;
    void request_close() noexcept;
    [[nodiscard]] bool close_ready() const noexcept;
    [[nodiscard]] bool can_exit_with_retained_cleanup() const noexcept;
    [[nodiscard]] ModuleStatus exit_with_retained_cleanup() noexcept;

private:
    [[nodiscard]] StationCommandResult admit_station(StationAction action, std::uint64_t scope = 0U,
                                                    std::string_view peer = {}, bool request_lqa = false, std::string_view message = {});
    [[nodiscard]] ModuleStatus admit_pause(std::optional<AudioSourceStamp> source) noexcept;
    struct State;
    [[nodiscard]] StationCommandResult queue_settings_choice(bool use_pc, std::uint8_t loss_policy);
    std::unique_ptr<State> mState;
};

} // namespace modem_app::terminal
