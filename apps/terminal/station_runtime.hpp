/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_exchange_history.hpp"
#include "ale_station_panel_contract.hpp"
#include "framework/module_registry.hpp"
#include "modem_radio_session.hpp"
#include "settings_sync.hpp"
#include "station_event_adapter.hpp"
#include "terminal/audio.hpp"
#include "terminal/station_host.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace modem_app::terminal
{

class HostStationServices;

// The sentence for why a station will not do something now, from its own typed reason.
// Empty for no reason.
[[nodiscard]] std::string_view station_inhibit_text(station::Inhibit inhibit) noexcept;

// One reception as the screen's consumers read it, with the small PC envelope that
// says how it arrived: whether live or recovered, whether the signal was live, replayed
// or injected, and where its UTC came from. The observation alone says none of that.
struct HeardReception
{
    AleRxObservation observation{};
    station::EventDelivery delivery{station::EventDelivery::recovered};
    station::Source source{station::Source::live};
    ReceptionTimeBasis time_basis{ReceptionTimeBasis::unknown};
};

// The live source an embedded modem's reception names. The modem has no PC
// receive route to activate a producer (publish_live_route does that for this
// PC's capture), so the host activates the reception's own session for
// reporting and the local LQA history. That session is the PC's stamp for the
// modem's input (reception_intake.hpp), never the modem's own input number.
// A recovered, replayed, injected or unidentified reception names none.
[[nodiscard]] inline std::optional<SessionStamp> embedded_live_producer(const HeardReception& heard) noexcept
{
    const auto& session = heard.observation.session;
    if (heard.delivery != station::EventDelivery::live || heard.source != station::Source::live || session.session == 0U || session.generation == 0U)
    {
        return std::nullopt;
    }
    return session;
}

// Whether a reception may feed automatic reporting: one that is live in delivery
// and in signal. A recovered one is for display and history, and a replayed or
// injected one is not device traffic. A reception without an envelope (nullptr)
// is this PC's replay path, which the reporting service judges by itself.
[[nodiscard]] inline bool reportable_reception(const HeardReception* heard) noexcept
{
    return heard == nullptr || (heard->delivery == station::EventDelivery::live && heard->source == station::Source::live);
}

// What the screen shows of a remote station: where the connection stands and what
// the modem behind it said. Present only when the station module is a remote one.
struct RemoteStationView
{
    RemoteLinkStatus link{};
    bool have_info{}; // The modem has answered Hello.
    station::ProviderInfo info{};
    bool have_snapshot{};         // The modem's state has been read at least once.
    station::Snapshot snapshot{}; // Its last state; not its present one once the link is not connected.
};

// The settings the module holds, as the screen shows them. Present once the
// module has an active record: from then on this record, not any file of an
// earlier version, is the source of the station's identity, plan, TX and answer
// preferences and durations.
struct StationRecordView
{
    std::string profile_name{};
    std::string own_address{};
    std::uint32_t sounding_duration_s{};
    std::uint32_t call_scan_duration_s{};
    bool transmit{};
    bool answer{};
    // The link inactivity timeout the record holds (0: no timeout), and whether
    // the station that holds the record has the setting at all. A modem with
    // firmware from before the setting does not; its record reads as the default.
    std::uint32_t link_timeout_s{};
    bool link_timeout_supported{};
};

// 50K view: the operator screen's handle on the local ALE station. The station
// itself is a loaded module the registry holds; this class is the PC's side of
// it. It turns the operator's calls into the module's station-role commands,
// turns the module's snapshot, results and events back into what the screen
// shows, and keeps the saved exchange history the screen lists.
//
// Detailed view: every call runs on the operator worker, the registry's control
// owner. Commands are copied into the role's requests and answered with the
// first result the module publishes; the long ones finish on later steps and
// show in the snapshot. The channel plan is saved by the module's settings store
// and its persistence state is shown from the result of that save. Identity, the
// TX and answer preferences and the two durations are the operator's own
// settings, kept by their own stores; this class applies them to the module when
// they differ from what it holds. Stopping goes through the module's host-local
// stop, so a host fault and an operator's stop stay different causes.
//
// 5th-grade view: this is the person who carries the operator's requests to the
// radio desk and carries back what the desk says, and who keeps the desk's
// notebook of calls.
class StationRuntime final
{
public:
    // The module must be created and started in the registry for the session. A
    // runtime with no module answers every action as unavailable.
    StationRuntime(ModuleRegistry& registry, std::optional<ModuleId> module, SessionStamp session, HostStationServices& host, std::filesystem::path plan_path,
                   std::filesystem::path exchange_history_path, bool durable_store);
    ~StationRuntime() noexcept;
    StationRuntime(const StationRuntime&) = delete;
    StationRuntime& operator=(const StationRuntime&) = delete;

    void set_identity(std::string_view own_address, std::string_view profile_name = {}, std::uint32_t sounding_duration_s = 0U, std::uint32_t call_scan_duration_s = 0U);
    // Automatic replies require this preference AND global TX permission and
    // operational readiness. Changing it does not alter an established exchange.
    void set_answer_preference(bool enabled) noexcept;
    // Scalar user permission. Disabling retains checked cleanup even if enabled again.
    // Requests the preference once. A refused remote submission is reported by
    // transmit_fault(); it does not confirm the modem changed its TX state.
    // A later explicit request may retry; the owner never retries by itself.
    void set_transmit_permission(bool enabled) noexcept;
    [[nodiscard]] StationCommandResult configure(const StationPlanDraft& draft);
    [[nodiscard]] StationCommandResult perform(StationAction action, std::uint64_t scope, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t sounding_duration_s,
                                               std::uint32_t call_scan_duration_s);
    // One turn of the module's owner step, then the results, events and snapshot it left.
    void step() noexcept;
    [[nodiscard]] ModuleStatus stop(StationStopCause cause) noexcept;
    [[nodiscard]] bool idle() const noexcept;
    [[nodiscard]] StationPanelSnapshot snapshot() const;
    // The durable directional exchange history, fed from the module's events on
    // this runtime's own step (never by UI polling); the revision changes with
    // every admitted event so consumers copy only when something happened.
    [[nodiscard]] ExchangeHistorySnapshot exchange_history() const;
    [[nodiscard]] std::uint64_t exchange_revision() const noexcept;
    // Moves whenever anything the screen shows of the station has changed, so the
    // operator worker publishes after a step only when something happened.
    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] std::optional<AudioPlaybackProgress> output() const noexcept;
    [[nodiscard]] ModuleStatus abort_output(AudioPlaybackToken token) noexcept;
    // The module's active settings, once it has any, and a count that moves each
    // time they are read afresh.
    [[nodiscard]] std::optional<StationRecordView> record() const;
    [[nodiscard]] std::uint64_t record_generation() const noexcept;
    // The operator's identity edit, applied and saved as one record. Only once the
    // module holds a record; before that the earlier file is where it is kept.
    void apply_identity(std::string_view profile_name, std::string_view own_address, std::uint32_t sounding_duration_s, std::uint32_t call_scan_duration_s, std::uint32_t link_timeout_s);
    // True once the module has finished loading what was saved, whatever it found,
    // and always when there is no module. Until then the station's settings are not
    // known, and an earlier file must not stand in for them.
    [[nodiscard]] bool load_resolved() const noexcept;
    // True while an admitted identity or answer change is applied or being saved.
    [[nodiscard]] bool settings_saving() const noexcept;
    // What the last save of each kind said, empty when it succeeded or none was made.
    [[nodiscard]] std::string identity_fault() const;
    [[nodiscard]] std::string answer_fault() const;
    [[nodiscard]] std::string transmit_fault() const;
    // What the last Enable or Disable ALE receive, or Resume, said when it did not
    // complete, empty when it did or none was asked.
    [[nodiscard]] std::string receive_fault() const;
    // Clears the hold a modem keeps after it lost its controller (its own command, the
    // operator's to give). It restores only the receive and scan the modem was doing; it
    // starts no transmission and changes no setting.
    void resume_after_controller_loss() noexcept;
    // The station is a remote one, on a modem the PC connects to. The settings are the
    // modem's: the PC reads them and never sends its own identity, preferences or plan on
    // its own, and the screen's reasons speak of the modem and not of PC Audio or Radio.
    void set_remote(bool remote) noexcept;
    [[nodiscard]] bool remote() const noexcept;
    // The connection and the modem's state, or nothing when the station is not remote.
    [[nodiscard]] std::optional<RemoteStationView> remote_view() const;
    // Connects to the named serial port, or ends the connection. Neither sends a
    // station command.
    [[nodiscard]] ModuleStatus connect_remote(std::string_view port) noexcept;
    void disconnect_remote() noexcept;
    // True while a station module serves this runtime, and so while it, and nothing
    // else, brings what the receiver heard to the screen.
    [[nodiscard]] bool serving() const noexcept;
    // The name of the audio input as the operator sees it, which the station's events
    // do not carry; it goes on each reception read back from them.
    void set_input_identity(std::string_view identity);
    // What the station published as receptions since the last call, as the
    // observations the screen's heard traffic, histories and reporting already read,
    // each once, in the order they were published. A reception that arrives again
    // (the same producer, boot and sequence) is dropped; the PC's receipt time is
    // stamped only on the first live delivery of one whose event holds no UTC.
    [[nodiscard]] std::vector<HeardReception> take_observations();
    // The operator's Enable or Disable ALE receive, as the station's own command. The
    // station records the request with the host's receive service; the worker then
    // starts or retires the route and reports back, which completes the command.
    void set_receive_enabled(bool enabled) noexcept;
    // Steps the module until it holds nothing more or the limit passes, so an
    // admitted save finishes and its result is shown before the worker lets go.
    void settle(std::chrono::milliseconds limit) noexcept;
    // Retires the module through its checked close. Busy means the host's steps are
    // still finishing it: call step() and ask again. Ok means it has stopped and
    // the registry holds nothing of it.
    [[nodiscard]] ModuleStatus close() noexcept;
    // Serves another station module (or none) from this same object, after close() has
    // retired the one it served: the operator moving the ALE station between this PC and
    // an embedded modem. The exchange history is reloaded from its file, the settings
    // start unresolved again, and the remote flag is set as given. Busy when the old
    // module has not been closed; nothing is changed then.
    // The modem's active settings record as last read, for the first-connect comparison:
    // known once it has answered, with no record when it holds none; the generation moves
    // each time it is read afresh. Only meaningful for a remote station.
    [[nodiscard]] SyncSide modem_settings() const;
    // Sends these settings to the modem as a durable Apply: saved on the modem, then made
    // active. The operator's own choice; nothing calls it on its own. The answer comes back
    // through take_settings_apply_result.
    [[nodiscard]] StationCommandResult apply_settings_durable(const station::Settings& settings);
    // The answer to the last apply_settings_durable, once, when it has finished.
    [[nodiscard]] std::optional<SyncApplyResult> take_settings_apply_result();
    // Asks the modem for its active record again; modem_settings' generation moves when it answers.
    void reread_modem_settings() noexcept;
    // The radio an embedded modem drives: its records as last read, and what became
    // of the last setup sent to it (modem_radio_session.hpp). Only a remote station
    // has one. A station on this PC answers not connected, and its radio stays the
    // PC radio module's: nothing here opens a PC radio or audio device.
    [[nodiscard]] ModemRadioView modem_radio() const;
    [[nodiscard]] std::uint64_t modem_radio_revision() const noexcept;
    // Asks for one fresh read of the modem's radio records, together with any read
    // already due. Without a connected modem that lists the read it does nothing.
    void refresh_modem_radio() noexcept;
    // The operator's setup for the modem's radio, drawn up on the records of
    // edit_scope. Ok means it will be sent on a later step; anything else carries
    // the reason, and nothing is sent. What the modem answers shows in modem_radio().
    [[nodiscard]] StationCommandResult apply_modem_radio(const station::RadioSetup& setup, std::uint64_t edit_scope);
    [[nodiscard]] ModuleStatus rebind(std::optional<ModuleId> module, std::filesystem::path plan_path, std::filesystem::path exchange_history_path, bool durable_store, bool remote);

private:
    struct State;
    std::unique_ptr<State> mState;
};

} // namespace modem_app::terminal
