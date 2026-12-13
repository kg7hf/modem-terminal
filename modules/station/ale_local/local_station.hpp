/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The local ALE station module: the ALE station engine behind the station role.
//
// 50K view: this is a loaded module that runs the ALE station on this PC with the
// PC's Radio and Audio. The operator screen talks to it only through the seven
// calls of the station role, and the host calls its owner step on every tick of
// the control owner. The module holds one station engine, the adapters that
// connect it to the host's devices, and the bookkeeping the role promises:
// copied requests, reserved results, snapshots, and an event ring.
//
// Detailed view: a command is copied and its results are reserved when it is
// submitted. It runs on a later owner step, in order, with its accepted result
// and then its one terminal result. A command is completed at the milestone the
// wire reference names for it, not when the engine merely took it: a hold when
// the channel is held, a sounding when it has played and the radio is unkeyed, a
// call when the link is up, a message when it has played, an unlink when the
// link is retired, a stop when cleanup is done. Settings that must be saved wait
// on the host's settings store; until that job finishes later settings changes
// wait too, while Stop ALE and Disable TX never wait. Disabling TX takes effect
// at once and is saved afterwards, and no older settings change can switch TX
// back on. The snapshot is built on each step from the engine's view and
// republished under a new provider revision only when it changed. The engine's
// exchange facts become link-transition and peer-report events at the moment
// they happen. Detaching stops the station with checked cleanup on the host's
// steps and reports drained only when the engine, the store job and every
// admitted command are finished; a cleanup that failed is kept and a repeated
// detach issues the stop again.
//
// 5th-grade view: this is the radio desk in a box. You hand written orders to
// the front window and keep a receipt. Every so often the desk takes the next
// order and does it, and the receipt tells you how it went, when it is truly done.

#include "host_environment.hpp"

#include "modem/m141/modulation/ale_tx_render_host.hpp"
#include "shared/station/ale_result_reservations.hpp"
#include "shared/station/station_engine.hpp"
#include "terminal/ale_station.hpp"
#include "terminal/module.hpp"
#include "terminal/station_host.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace modem_modules
{

// The host's monotonic time as the clock the station engine reads.
class HostClock final : public modem_app::AleReceiveClock
{
public:
    explicit HostClock(modem_app::terminal::StationHostCore& core) noexcept : mCore{core} {}
    [[nodiscard]] modem_app::AleObservationTime now() const noexcept override { return {mCore.monotonic_now(), std::nullopt}; }

private:
    modem_app::terminal::StationHostCore& mCore;
};

class LocalStation final : public modem_app::terminal::Module, public modem_app::terminal::AleStationProvider, public modem_app::terminal::StationOwner, private modem_app::station::ExchangeObserver
{
public:
    // The bundle must carry the host core; the factory checks it.
    explicit LocalStation(const modem_app::terminal::LocalStationServices& services) noexcept;

    // Module.
    modem_app::terminal::RoleViews roles() noexcept override;
    modem_app::terminal::ModuleDiagnostic diagnostic() const noexcept override { return {}; }
    modem_app::terminal::ModuleStatus start() noexcept override;
    modem_app::terminal::ModuleStatus request_stop() noexcept override;
    modem_app::terminal::ModuleStatus drain() noexcept override { return modem_app::terminal::ModuleStatus::ok; }
    modem_app::terminal::ModuleStatus Release() noexcept override;

    // The station role.
    modem_app::station::ProviderInfo info() const noexcept override;
    modem_app::station::SubmitStatus submit(const modem_app::station::StationRequestView& request) noexcept override;
    modem_app::station::ResultCount poll_results(std::span<modem_app::station::StationCommandResult> results) noexcept override;
    modem_app::station::SnapshotCopy copy_snapshot(modem_app::station::Revision after, modem_app::station::Snapshot& snapshot) noexcept override;
    modem_app::station::EventBatch read_events(modem_app::station::EventCursor cursor, std::span<modem_app::station::StationEvent> events) noexcept override;
    modem_app::station::DetachStatus request_detach() noexcept override;
    modem_app::station::ProviderLifecycle lifecycle() const noexcept override;

    // The host's owner step.
    void step() noexcept override;
    bool idle() const noexcept override;
    modem_app::terminal::ModuleStatus stop(modem_app::terminal::StationStopCause cause) noexcept override;

private:
    enum class SlotState : std::uint8_t
    {
        free,
        queued,
        waiting_store,     // A settings job is running for this command.
        waiting_idle,      // Stop ALE or scan stop waits for the station to finish its cleanup.
        waiting_milestone, // The engine took the command; its wire milestone is not reached yet.
        waiting_cleanup    // Disable TX: saved, and the transmit cleanup is still being finished.
    };

    // The milestone at which a command that the engine only starts is completed.
    enum class Milestone : std::uint8_t
    {
        none,
        hold_settled,
        sound_played,
        link_up,
        message_played,
        link_retired,
        receive_state
    };

    struct Slot
    {
        modem_app::station::StationRequest request{};
        SlotState state{SlotState::free};
        Milestone milestone{Milestone::none};
        std::uint64_t order{};
        std::uint64_t exchange{}; // The directed exchange a call waits on.
        bool accepted_published{};
        bool in_job{}; // A save job in flight was started for this command.
        bool retire_receive{}; // A stop that also waits for the receive route to be retired.
    };

    // What a settings job was for.
    enum class StoreUse : std::uint8_t
    {
        none,
        load,
        apply,
        enable,
        persist
    };

    void on_exchange(const modem_app::station::ExchangeNotice& notice) noexcept override;

    // Commands.
    void run_queue() noexcept;
    [[nodiscard]] Slot* next_ready() noexcept;
    void execute(Slot& slot) noexcept;
    [[nodiscard]] bool authority_current(const modem_app::station::StationRequest& request) noexcept;
    void execute_station_action(Slot& slot) noexcept;
    void execute_transmit_preference(Slot& slot) noexcept;
    void begin_milestone(Slot& slot, modem_app::station::Action action) noexcept;
    void execute_settings(Slot& slot) noexcept;
    void execute_apply(Slot& slot) noexcept;
    void execute_save(Slot& slot) noexcept;
    void settle_milestones(const modem_app::station::EngineView& view) noexcept;
    void settle_milestone(Slot& slot, const modem_app::station::EngineView& view) noexcept;
    void settle_hold(Slot& slot, const modem_app::station::EngineView& view) noexcept;
    void settle_sound(Slot& slot, const modem_app::station::EngineView& view) noexcept;
    void settle_message(Slot& slot, const modem_app::station::EngineView& view) noexcept;
    void execute_enable(Slot& slot) noexcept;
    void execute_receive(Slot& slot) noexcept;
    void settle_receive(Slot& slot) noexcept;
    void settle_receive_restored(Slot& slot, const modem_app::station::EngineView& view) noexcept;
    void settle_disable(Slot& slot) noexcept;
    void settle_cleanup_waits(const modem_app::station::EngineView& view) noexcept;
    void settle_unlink(Slot& slot, const modem_app::station::ExchangeNotice& notice) noexcept;
    void resolve_load_waiters() noexcept;
    void finish_enable(const modem_app::terminal::StationSettingsJob& job) noexcept;
    void settle_idle_waits(const modem_app::station::EngineView& view) noexcept;
    void settle_link(Slot& slot, const modem_app::station::ExchangeNotice& notice) noexcept;
    void cancel_queued() noexcept;
    void cancel_queued_actions() noexcept;
    void cancel_receive_commands() noexcept;
    void settle_waits_before_queue() noexcept;
    void publish(Slot& slot, modem_app::station::Phase phase, modem_app::station::Status status, std::string_view diagnostic = {}, const modem_app::station::SettingsCheck* check = nullptr,
                 const modem_app::station::SettingsRecord* settings = nullptr, modem_app::station::ResultOrigin origin = modem_app::station::ResultOrigin::station) noexcept;
    void finish(Slot& slot, const modem_app::station::CommandResult& result) noexcept;
    void release(Slot& slot) noexcept;

    // The settings store.
    void poll_store() noexcept;
    void start_persist() noexcept;
    void finish_store(const modem_app::terminal::StationSettingsJob& job) noexcept;
    void finish_apply(const modem_app::terminal::StationSettingsJob& job) noexcept;
    void finish_persist(const modem_app::terminal::StationSettingsJob& job) noexcept;
    void activate_loaded(const modem_app::station::SettingsRecord& record) noexcept;
    void note_preferences() noexcept;
    [[nodiscard]] bool command_job_running() const noexcept;

    // The snapshot and the events.
    void refresh_snapshot() noexcept;
    [[nodiscard]] modem_app::station::Scope current_scope(const modem_app::station::EngineView& view) const noexcept;
    [[nodiscard]] modem_app::station::ReceivePhase receive_phase() const noexcept;
    [[nodiscard]] modem_app::station::Snapshot build_snapshot(const modem_app::station::EngineView& view) const noexcept;
    void fill_readiness(modem_app::station::Snapshot& out) const noexcept;
    void fill_actions(modem_app::station::Snapshot& out, const modem_app::station::EngineView& view) const noexcept;
    void publish_pending() noexcept;
    std::uint64_t add_event(modem_app::station::EventKind kind, modem_app::station::EventBody body) noexcept;
    void drain_observations() noexcept;
    void publish_observation(const modem_app::terminal::AleRxObservation& observation) noexcept;
    void add_config_event() noexcept;
    void finish_detach(const modem_app::station::EngineView& view) noexcept;
    [[nodiscard]] bool work_remaining() const noexcept;
    [[nodiscard]] std::uint64_t monotonic_us() const noexcept;

    modem_app::terminal::LocalStationServices mServices;
    HostEnvironment mEnvironment;
    HostClock mClock;
    ::modem::m141::AleHostTxStorage mStorage;
    modem_app::station::Engine mEngine;

    modem_app::station::LifecyclePhase mPhase{modem_app::station::LifecyclePhase::connecting};
    modem_app::station::StationDisposition mDisposition{modem_app::station::StationDisposition::attached};
    bool mStopIssued{};
    bool mStopFailed{};
    modem_app::station::Reason mStopDiagnostic{};
    modem_app::station::Binding mBinding{};
    std::uint64_t mBootId{};                // Fresh for each station instance, from the host.
    modem_app::station::DeviceId mDevice{}; // The host's installation identity: the same on every run.

    modem_app::station::ResultReservations mLedger{};
    std::array<Slot, modem_app::station::ResultReservations::max_outstanding> mSlots{};
    std::uint64_t mOrder{};
    std::array<modem_app::station::StationCommandResult, modem_app::station::ResultReservations::max_live_results> mResults{};
    std::size_t mResultsMade{};
    std::size_t mResultsTaken{};

    modem_app::station::SettingsRecord mActive{};
    modem_app::station::SettingsRecord mSaved{};
    bool mSavedKnown{};
    modem_app::station::PersistencePhase mPersistence{modem_app::station::PersistencePhase::clean};
    StoreUse mStoreUse{StoreUse::none};
    // The record handed to the store by the job in flight: what a success saves.
    modem_app::station::SettingsRecord mCommitting{};
    std::uint64_t mApplyCorrelation{};
    // Every admitted Disable TX counts. An older settings change never switches
    // TX back on: a durable apply that began before a later disable activates
    // with TX off and its own record is saved as committed.
    std::uint64_t mDisableGeneration{};
    std::uint64_t mApplyGeneration{};
    std::uint64_t mLoadGeneration{}; // The disable count when the saved record was asked for.
    bool mPersistRequested{};

    modem_app::station::Snapshot mSnapshot{};
    modem_app::station::Scope mScope{};
    std::array<modem_app::station::StationEvent, modem_app::station::event_ring_records> mEvents{};
    std::uint64_t mEventNext{1U};
    Slot* mStarting{}; // The call being started, so its first notices find it.
};

} // namespace modem_modules
