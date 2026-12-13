/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "local_station.hpp"

#include "reception_events.hpp"
#include "shared/station/link_events.hpp"

#include <algorithm>
#include <chrono>
#include <string_view>

namespace modem_modules
{
namespace
{

using namespace modem_app::terminal;
namespace station = modem_app::station;

// The durations a station uses before any settings are active.
constexpr std::uint32_t default_duration_seconds = 30U;

[[nodiscard]] station::DeviceId device_identity(const std::array<std::uint8_t, 16U>& installation) noexcept
{
    station::DeviceId device{};
    for (const auto byte : installation)
    {
        static_cast<void>(device.push_back(byte));
    }
    return device;
}

[[nodiscard]] bool supported(station::Operation operation) noexcept
{
    using station::Operation;
    switch (operation)
    {
    case Operation::read_settings:
    case Operation::validate_settings:
    case Operation::apply_settings:
    case Operation::save_settings:
    case Operation::scan:
    case Operation::set_receive_enabled:
    case Operation::set_transmit_enabled:
    case Operation::sound:
    case Operation::call:
    case Operation::call_with_message:
    case Operation::send_linked_message:
    case Operation::unlink:
    case Operation::stop_ale:
        return true;
    default:
        return false;
    }
}

// The parts of a command's scope the station compares before any effect, as the
// wire reference's table names them: E station epoch, A active settings
// revision, C command scope, H channel generation, L link epoch.
enum Authority : unsigned
{
    authority_epoch = 1U,
    authority_revision = 2U,
    authority_command = 4U,
    authority_channel = 8U,
    authority_link = 16U
};

[[nodiscard]] unsigned authority_for(const station::StationRequest& request) noexcept
{
    using station::Operation;
    switch (request.operation)
    {
    case Operation::validate_settings:
    case Operation::apply_settings:
    case Operation::save_settings:
        return authority_epoch | authority_revision;
    case Operation::scan:
        return authority_epoch | authority_command;
    case Operation::set_receive_enabled:
        return request.enabled ? authority_epoch | authority_command : authority_epoch;
    case Operation::set_transmit_enabled:
        return request.enabled ? authority_epoch | authority_revision : 0U;
    case Operation::sound:
    case Operation::call:
    case Operation::call_with_message:
        return authority_epoch | authority_command | authority_channel;
    case Operation::send_linked_message:
    case Operation::unlink:
        return authority_epoch | authority_command | authority_link;
    default:
        break;
    }
    return 0U;
}

// The engine action one station command stands for.
[[nodiscard]] station::Action engine_action(const station::StationRequest& request) noexcept
{
    using station::Action;
    using station::Operation;
    switch (request.operation)
    {
    case Operation::scan:
        switch (request.scan_action)
        {
        case station::ScanAction::start:
            return Action::scan_start;
        case station::ScanAction::hold:
            return Action::scan_hold;
        case station::ScanAction::resume:
            return Action::scan_resume;
        case station::ScanAction::stop:
            break;
        }
        return Action::scan_stop;
    case Operation::sound:
        return request.sound_kind == station::SoundKind::twas ? Action::sound_twas : Action::sound_tis;
    case Operation::call:
        return Action::call;
    case Operation::call_with_message:
        return Action::call_with_message;
    case Operation::send_linked_message:
        return Action::send_message;
    default:
        break;
    }
    return Action::unlink;
}

[[nodiscard]] bool needs_store(const station::StationRequest& request) noexcept
{
    return request.operation == station::Operation::save_settings || (request.operation == station::Operation::apply_settings && request.apply_mode == station::ApplyMode::durable) ||
           (request.operation == station::Operation::set_transmit_enabled && request.enabled);
}

// A command that changes the settings: it waits while the saved record is loading,
// so that a late load can never overwrite a newer activation.
[[nodiscard]] bool changes_settings(const station::StationRequest& request) noexcept
{
    return request.operation == station::Operation::apply_settings || request.operation == station::Operation::save_settings ||
           (request.operation == station::Operation::set_transmit_enabled && request.enabled);
}

// The wire outcome of one engine command result.
struct Mapped
{
    station::Phase phase{};
    station::Status status{};
};

[[nodiscard]] Mapped map_result(station::CommandStatus status) noexcept
{
    using station::CommandStatus;
    switch (status)
    {
    case CommandStatus::ok:
        return {station::Phase::completed, station::Status::ok};
    case CommandStatus::busy:
        return {station::Phase::rejected, station::Status::busy};
    case CommandStatus::invalid:
        return {station::Phase::rejected, station::Status::invalid};
    case CommandStatus::unavailable:
        return {station::Phase::rejected, station::Status::unavailable};
    case CommandStatus::stale:
        return {station::Phase::rejected, station::Status::stale};
    case CommandStatus::failed:
        break;
    }
    return {station::Phase::failed, station::Status::station_failure};
}

// The host's own words for why the route could not be retired or started; the view
// is into the state passed, which the caller keeps alive for the whole expression.
[[nodiscard]] std::string_view receive_fault_text(const modem_app::terminal::StationReceiveState& state) noexcept
{
    const std::string_view text{state.fault.data()};
    return text.empty() ? std::string_view{"ALE receive could not be retired."} : text;
}

} // namespace

LocalStation::LocalStation(const LocalStationServices& services) noexcept : mServices{services}, mEnvironment{mServices}, mClock{*mServices.core}, mEngine{mEnvironment, mClock, mStorage.view()}
{
    // The engine's session identity is process-unique and nonzero, so it names
    // this station authority for its whole life and is never reissued. The boot
    // identity comes from the host and is unique across runs of the program, so
    // an event's (device, boot, sequence) is never reused after a restart.
    mBinding = mEngine.session();
    mBootId = mServices.core->issue_boot_identity();
    mDevice = device_identity(mServices.core->installation_id());
    mEngine.set_observer(this);
    mSnapshot.binding = mBinding;
    mSnapshot.revision = 1U;
    mSnapshot.scope.station_epoch = mEngine.session();
    mScope = mSnapshot.scope;
}

RoleViews LocalStation::roles() noexcept
{
    RoleViews views{};
    views.ale_station = this;
    views.station_owner = this;
    return views;
}

ModuleStatus LocalStation::start() noexcept
{
    mPhase = station::LifecyclePhase::connected;
    // The saved settings load on the host's own time; the station takes
    // commands that do not change settings whether or not a saved record
    // exists, and settings changes wait until the load has finished.
    mLoadGeneration = mDisableGeneration;
    if (mServices.store != nullptr && mServices.store->request_load() == ModuleStatus::ok)
    {
        mStoreUse = StoreUse::load;
    }
    refresh_snapshot();
    return ModuleStatus::ok;
}

ModuleStatus LocalStation::request_stop() noexcept
{
    return mEngine.idle() && mStoreUse == StoreUse::none && !mPersistRequested ? ModuleStatus::ok : ModuleStatus::busy;
}

ModuleStatus LocalStation::Release() noexcept
{
    // Only a station that holds nothing may be released.
    if (!mEngine.idle() || mStoreUse != StoreUse::none || mPersistRequested)
    {
        return ModuleStatus::busy;
    }
    delete this;
    return ModuleStatus::ok;
}

std::uint64_t LocalStation::monotonic_us() const noexcept
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(mClock.now().monotonic.time_since_epoch()).count());
}

// --- The station role ---------------------------------------------------------

station::ProviderInfo LocalStation::info() const noexcept
{
    using station::Operation;
    station::ProviderInfo result{};
    result.location = station::StationLocation::local;
    result.binding = mBinding;
    result.device_id = mDevice;
    static_cast<void>(result.firmware.assign("ale_local"));
    result.boot_id = mBootId;
    result.session_id = mEngine.session();
    result.limits = {.max_channels = 32U, .max_groups = 16U, .max_members = 32U, .max_address = 15U, .max_amd = 90U};
    const std::array<station::Capability, 13U> capabilities{{{Operation::read_settings, 0x0003U},
                                                             {Operation::validate_settings, 0x0001U},
                                                             {Operation::apply_settings, 0x0003U},
                                                             {Operation::save_settings, 0x0001U},
                                                             {Operation::set_receive_enabled, 0x0003U},
                                                             {Operation::scan, 0x000FU},
                                                             {Operation::set_transmit_enabled, 0x0003U},
                                                             {Operation::sound, 0x0003U},
                                                             {Operation::call, 0x0003U},
                                                             {Operation::call_with_message, 0x0001U},
                                                             {Operation::send_linked_message, 0x0001U},
                                                             {Operation::unlink, 0x0001U},
                                                             {Operation::stop_ale, 0x0001U}}};
    static_cast<void>(result.capabilities.assign(capabilities));
    result.station_features = station::feature_parked_tx_frequency | station::feature_peer_lqa | station::feature_link_timeout;
    // Link transitions (kind 3), peer reports (5) and configuration changes (6).
    // Receptions (1), AMD (2), link transitions (3), local quality (4), peer reports (5)
    // and configuration changes (6).
    result.event_kinds = static_cast<std::uint16_t>((1U << 0U) | (1U << 1U) | (1U << 2U) | (1U << 3U) | (1U << 4U) | (1U << 5U));
    result.connection = mPhase == station::LifecyclePhase::connected ? station::Readiness::ready : station::Readiness::not_ready;
    return result;
}

station::SubmitStatus LocalStation::submit(const station::StationRequestView& view) noexcept
{
    if (mPhase != station::LifecyclePhase::connected)
    {
        return station::SubmitStatus::unavailable;
    }
    auto place = std::ranges::find_if(mSlots, [](const Slot& slot) { return slot.state == SlotState::free; });
    if (place == mSlots.end())
    {
        return station::SubmitStatus::busy;
    }
    // Copy first, into the place the request will be executed from. A refused
    // copy leaves that place as it was.
    const auto copied = station::copy_request(view, place->request);
    if (copied != station::Status::ok)
    {
        return copied == station::Status::unsupported ? station::SubmitStatus::unsupported : station::SubmitStatus::invalid;
    }
    if (place->request.binding != mBinding)
    {
        return station::SubmitStatus::stale;
    }
    if (!supported(place->request.operation))
    {
        return station::SubmitStatus::unsupported;
    }
    const auto reserved = mLedger.reserve(place->request.correlation, station::admission_class(place->request.operation, place->request.enabled));
    if (reserved == station::SubmitStatus::accepted)
    {
        place->state = SlotState::queued;
        place->milestone = Milestone::none;
        place->exchange = 0U;
        place->in_job = false;
        place->retire_receive = false;
        place->order = ++mOrder;
        place->accepted_published = false;
        publish_pending();
    }
    return reserved;
}

station::ResultCount LocalStation::poll_results(std::span<station::StationCommandResult> results) noexcept
{
    station::ResultCount count{};
    while (count.written < results.size() && mResultsTaken != mResultsMade)
    {
        const auto& next = mResults[mResultsTaken % mResults.size()];
        results[count.written] = next;
        static_cast<void>(mLedger.consume(next.correlation, next.outcome.phase));
        ++mResultsTaken;
        ++count.written;
    }
    count.more_pending = mResultsTaken != mResultsMade;
    return count;
}

station::SnapshotCopy LocalStation::copy_snapshot(station::Revision after, station::Snapshot& snapshot) noexcept
{
    if (after == mSnapshot.revision)
    {
        return {station::SnapshotStatus::unchanged, mSnapshot.revision, mBinding};
    }
    snapshot = mSnapshot;
    return {after > mSnapshot.revision ? station::SnapshotStatus::stale : station::SnapshotStatus::current, mSnapshot.revision, mBinding};
}

station::EventBatch LocalStation::read_events(station::EventCursor cursor, std::span<station::StationEvent> events) noexcept
{
    const auto& device = mDevice;
    const auto first = mEventNext > mEvents.size() ? mEventNext - mEvents.size() : 1U;
    station::EventBatch batch{};
    batch.next_cursor = {device, mBootId, first};
    const bool fresh = cursor.boot == 0U && cursor.next_sequence == 0U;
    if (!fresh && (cursor.boot != mBootId || !(cursor.device == device)))
    {
        batch.status = station::EventBatchStatus::reset_required;
        return batch;
    }
    auto sequence = std::max(cursor.next_sequence, first);
    batch.lost_before_first = fresh ? 0U : sequence - std::max<std::uint64_t>(cursor.next_sequence, 1U);
    const auto limit = std::min(events.size(), station::max_events_per_read);
    while (batch.written < limit && sequence < mEventNext)
    {
        events[batch.written] = mEvents[sequence % mEvents.size()];
        ++batch.written;
        ++sequence;
    }
    batch.status = station::EventBatchStatus::ok;
    batch.next_cursor.next_sequence = sequence;
    batch.more_pending = sequence < mEventNext;
    return batch;
}

station::DetachStatus LocalStation::request_detach() noexcept
{
    if (mPhase == station::LifecyclePhase::detached)
    {
        return station::DetachStatus::detached;
    }
    if (mPhase != station::LifecyclePhase::detaching)
    {
        // From here ordinary commands are refused. The checked stop of the
        // station runs on the host's steps, which finish the detach.
        mPhase = station::LifecyclePhase::detaching;
        mStopIssued = false;
        return station::DetachStatus::started;
    }
    if (mStopFailed)
    {
        // The checked stop failed and the failure was kept. An explicit retry,
        // made after the device has recovered, issues the stop again.
        mStopFailed = false;
        mStopIssued = false;
        return station::DetachStatus::started;
    }
    return station::DetachStatus::already_detaching;
}

station::ProviderLifecycle LocalStation::lifecycle() const noexcept
{
    station::ProviderLifecycle result{};
    result.phase = mPhase;
    result.drained = mPhase == station::LifecyclePhase::detached;
    result.disposition = mDisposition;
    result.diagnostic = mStopDiagnostic;
    return result;
}

// --- The owner step -----------------------------------------------------------

bool LocalStation::idle() const noexcept
{
    return !work_remaining() && mEngine.idle() && mResultsTaken == mResultsMade;
}

// The host's stop, for the cause it names. It is the engine's own stop, so the
// open exchange is recorded as the cause says, and its progress is the typed stop
// state that pending commands and the detach read.
ModuleStatus LocalStation::stop(StationStopCause cause) noexcept
{
    // An action the station has not begun is not started after the station was
    // stopped; settings commands, which the host still waits for, are kept.
    cancel_queued_actions();
    const auto stopped = mEngine.stop(cause == StationStopCause::host_fault ? station::StopCause::host_fault : station::StopCause::operator_stop);
    switch (stopped)
    {
    case station::CommandStatus::ok:
        return ModuleStatus::ok;
    case station::CommandStatus::busy:
        return ModuleStatus::busy;
    case station::CommandStatus::invalid:
        return ModuleStatus::invalid;
    case station::CommandStatus::unavailable:
        return ModuleStatus::unavailable;
    case station::CommandStatus::stale:
        return ModuleStatus::stale;
    case station::CommandStatus::failed:
        break;
    }
    return ModuleStatus::failed;
}

bool LocalStation::work_remaining() const noexcept
{
    return mStoreUse != StoreUse::none || mPersistRequested || std::ranges::any_of(mSlots, [](const Slot& slot) { return slot.state != SlotState::free; });
}

void LocalStation::step() noexcept
{
    poll_store();
    start_persist();
    if (mPhase == station::LifecyclePhase::detaching && !mStopIssued)
    {
        // Queued commands that have not begun are cancelled. Then the station is
        // stopped with checked cleanup. A stop that fails (not one that is still
        // finishing) is kept and not repeated until a detach retry asks for it.
        cancel_queued();
        cancel_receive_commands();
        if (!mEnvironment.receive_retired())
        {
            mEnvironment.request_receive(false);
        }
        mStopIssued = true;
        const auto stopped = mEngine.stop(station::StopCause::operator_stop);
        if (stopped != station::CommandStatus::ok && stopped != station::CommandStatus::busy)
        {
            mStopFailed = true;
            mStopDiagnostic = mEngine.view().detail;
        }
        else
        {
            mStopDiagnostic = {};
        }
    }
    // What the host has already done is settled before the queue runs: a command that
    // arrives right after the host reported must not be refused for the one it finished.
    settle_waits_before_queue();
    run_queue();
    start_persist();
    mEngine.step();
    drain_observations();
    const auto view = mEngine.view();
    settle_idle_waits(view);
    settle_milestones(view);
    settle_cleanup_waits(view);
    if (mPhase == station::LifecyclePhase::detaching)
    {
        // A stop that was still finishing when it was asked can end in failure on
        // a later step. That failure is kept like one reported at once.
        if (mStopIssued && !mStopFailed && view.stop == station::StopProgress::failed)
        {
            mStopFailed = true;
            mStopDiagnostic = view.detail;
        }
        if (mStopIssued && !mStopFailed && mEnvironment.receive_retire_failed())
        {
            // The host could not retire the route. The failure is kept, and a detach
            // retry asks the host to retire it again.
            mStopFailed = true;
            if (!mStopDiagnostic.assign(receive_fault_text(mEnvironment.receive_state())))
            {
                mStopDiagnostic.clear();
            }
        }
        finish_detach(view);
    }
    refresh_snapshot();
}

void LocalStation::settle_waits_before_queue() noexcept
{
    for (auto& slot : mSlots)
    {
        if (slot.state == SlotState::waiting_milestone && slot.milestone == Milestone::receive_state)
        {
            settle_receive(slot);
        }
    }
    settle_idle_waits(mEngine.view());
}

void LocalStation::finish_detach(const station::EngineView& view) noexcept
{
    if (mStopIssued && !mStopFailed && view.stop == station::StopProgress::done && mEngine.idle() && !work_remaining() && mEnvironment.receive_retired())
    {
        mPhase = station::LifecyclePhase::detached;
        mDisposition = station::StationDisposition::stopped;
    }
}

// --- Commands -------------------------------------------------------------------

bool LocalStation::command_job_running() const noexcept
{
    return std::ranges::any_of(mSlots, [](const Slot& slot) { return slot.state == SlotState::waiting_store; });
}

LocalStation::Slot* LocalStation::next_ready() noexcept
{
    const bool command_job = command_job_running();
    Slot* best = nullptr;
    for (auto& slot : mSlots)
    {
        if (slot.state != SlotState::queued)
        {
            continue;
        }
        const auto admission = station::admission_class(slot.request.operation, slot.request.enabled);
        // While a command's settings job runs, ordinary commands wait and cleanup
        // and read-only control commands pass; a command that needs the store waits
        // for any job to finish; and a change of the settings waits for the saved
        // record to load.
        if ((command_job && admission == station::AdmissionClass::ordinary) || (needs_store(slot.request) && mStoreUse != StoreUse::none) ||
            (changes_settings(slot.request) && mStoreUse == StoreUse::load))
        {
            continue;
        }
        if (best == nullptr || slot.order < best->order)
        {
            best = &slot;
        }
    }
    return best;
}

void LocalStation::run_queue() noexcept
{
    while (Slot* slot = next_ready())
    {
        execute(*slot);
    }
}

// Where the transmit cleanup of a Disable TX stands. A stop that took the cleanup
// over clears the engine's own transmit-cleanup flag before it has finished, so
// the stop's progress is read as well: the cleanup is done only when neither is
// outstanding, and a failed stop is a failed cleanup.
namespace
{

enum class CleanupOutcome : std::uint8_t
{
    done,
    waiting,
    failed
};

[[nodiscard]] CleanupOutcome cleanup_outcome(const station::EngineView& view) noexcept
{
    if (view.transmit_cleanup == station::CleanupState::failed || view.stop == station::StopProgress::failed)
    {
        return CleanupOutcome::failed;
    }
    if (view.transmit_cleanup == station::CleanupState::retrying || view.stop == station::StopProgress::pending)
    {
        return CleanupOutcome::waiting;
    }
    return CleanupOutcome::done;
}

} // namespace

// The scope fields this command uses are compared with the station's committed
// state now, before any effect. An unused field is not compared.
bool LocalStation::authority_current(const station::StationRequest& request) noexcept
{
    const auto needed = authority_for(request);
    if (needed == 0U)
    {
        return true;
    }
    const auto now = current_scope(mEngine.view());
    const auto& given = request.scope;
    return !(((needed & authority_epoch) != 0U && given.station_epoch != now.station_epoch) || ((needed & authority_revision) != 0U && given.config_revision != now.config_revision) ||
             ((needed & authority_command) != 0U && given.command_scope != now.command_scope) || ((needed & authority_channel) != 0U && given.channel_generation != now.channel_generation) ||
             ((needed & authority_link) != 0U && given.link_epoch != now.link_epoch));
}

void LocalStation::execute(Slot& slot) noexcept
{
    using station::Operation;
    const auto& request = slot.request;
    if (request.binding != mBinding)
    {
        publish(slot, station::Phase::rejected, station::Status::stale, "The station authority changed.", nullptr, nullptr, station::ResultOrigin::provider);
        release(slot);
        return;
    }
    if (!authority_current(request))
    {
        publish(slot, station::Phase::rejected, station::Status::stale, "The station context changed. Review the current state and retry.");
        release(slot);
        return;
    }
    const bool control = station::admission_class(request.operation, request.enabled) == station::AdmissionClass::control;
    if (!control && !slot.accepted_published)
    {
        publish(slot, station::Phase::accepted, station::Status::ok);
        slot.accepted_published = true;
    }
    switch (request.operation)
    {
    case Operation::read_settings:
    case Operation::validate_settings:
    case Operation::apply_settings:
    case Operation::save_settings:
        execute_settings(slot);
        break;
    case Operation::set_transmit_enabled:
        execute_transmit_preference(slot);
        break;
    case Operation::set_receive_enabled:
        execute_receive(slot);
        break;
    default:
        execute_station_action(slot);
        break;
    }
}

void LocalStation::execute_station_action(Slot& slot) noexcept
{
    using station::Action;
    using station::Operation;
    const auto& request = slot.request;
    if (request.operation == Operation::stop_ale)
    {
        // A receive change still waiting for the host is withdrawn: the stop retires
        // the route itself, and its checked cleanup is complete only when the route
        // is retired as well as the engine idle.
        cancel_receive_commands();
        const auto stopped = mEngine.stop(station::StopCause::operator_stop);
        const bool stopping = stopped == station::CommandStatus::ok || stopped == station::CommandStatus::busy;
        if (stopping && !mEnvironment.receive_retired())
        {
            mEnvironment.request_receive(false);
        }
        if (stopped == station::CommandStatus::busy || (stopping && !mEnvironment.receive_retired()))
        {
            slot.retire_receive = true;
            slot.state = SlotState::waiting_idle;
            return;
        }
        finish(slot, {stopped, {}});
        return;
    }
    const Action action = engine_action(request);
    const bool call = action == Action::call || action == Action::call_with_message;
    if (call)
    {
        // The call's own notices are told to this command from the first one on.
        slot.state = SlotState::waiting_milestone;
        slot.milestone = Milestone::link_up;
        mStarting = &slot;
    }
    else if (action == Action::unlink)
    {
        // An unlink ends with the exchange it ends. That exchange's notices,
        // including a failure of the unlink transmission, are told to this command.
        slot.state = SlotState::waiting_milestone;
        slot.milestone = Milestone::link_retired;
        slot.exchange = mEngine.view().exchange_id;
        mStarting = &slot;
    }
    const auto sounding = mActive.revision != 0U ? mActive.settings.sounding_seconds : default_duration_seconds;
    const auto call_scan = mActive.revision != 0U ? mActive.settings.call_scan_seconds : default_duration_seconds;
    const auto done = mEngine.perform(action, request.scope.command_scope, request.peer.view(), request.directed_lqa, request.text.view(), sounding, call_scan);
    mStarting = nullptr;
    if (slot.state == SlotState::free)
    {
        return; // Settled by its own exchange notices while it started.
    }
    if (action == Action::scan_stop && done.status == station::CommandStatus::busy)
    {
        // The stop is accepted and its cleanup continues on the host's steps.
        slot.state = SlotState::waiting_idle;
        return;
    }
    if (done.status != station::CommandStatus::ok)
    {
        finish(slot, done);
        return;
    }
    begin_milestone(slot, action);
}

// The engine has taken the command. Completion waits for the milestone the wire
// names; a command with no milestone beyond its start is completed now.
void LocalStation::begin_milestone(Slot& slot, station::Action action) noexcept
{
    using station::Action;
    switch (action)
    {
    case Action::scan_hold:
        slot.milestone = Milestone::hold_settled;
        break;
    case Action::sound_twas:
    case Action::sound_tis:
        slot.milestone = Milestone::sound_played;
        break;
    case Action::call:
    case Action::call_with_message:
        if (slot.exchange == 0U)
        {
            slot.exchange = mEngine.view().exchange_id;
        }
        slot.milestone = Milestone::link_up;
        break;
    case Action::send_message:
        slot.milestone = Milestone::message_played;
        break;
    case Action::unlink:
        slot.milestone = Milestone::link_retired;
        break;
    default:
        finish(slot, {station::CommandStatus::ok, {}});
        return;
    }
    slot.state = SlotState::waiting_milestone;
}

// Disabling TX takes effect at once, whatever else is pending. The preference is
// saved afterwards, in order after any older save, and the command is completed
// when that save has finished and the transmit cleanup is done; a failed save
// leaves the disable in force and reports the failure with the revisions as they
// stand. Enabling TX is saved first and takes effect only when the save has
// succeeded, so a failed save never leaves TX newly on.
void LocalStation::execute_transmit_preference(Slot& slot) noexcept
{
    const auto& request = slot.request;
    if (request.enabled)
    {
        execute_enable(slot);
        return;
    }
    ++mDisableGeneration;
    mEngine.set_transmit_permission(false);
    note_preferences();
    if (mStoreUse == StoreUse::load)
    {
        // The saved record is still loading. It is activated with TX off, and
        // the disable is saved with it.
        slot.state = SlotState::waiting_store;
        mPersistRequested = true;
        return;
    }
    if (mActive.revision == 0U || mServices.store == nullptr)
    {
        settle_disable(slot);
        return;
    }
    slot.state = SlotState::waiting_store;
    mPersistRequested = true;
}

void LocalStation::execute_enable(Slot& slot) noexcept
{
    if (mActive.revision == 0U || mServices.store == nullptr)
    {
        mEngine.set_transmit_permission(true);
        note_preferences();
        finish(slot, {station::CommandStatus::ok, {}});
        return;
    }
    mCommitting = mActive;
    mCommitting.revision = mActive.revision + 1U;
    mCommitting.settings.tx_preference = true;
    if (mServices.store->request_commit(mCommitting) != ModuleStatus::ok)
    {
        mPersistence = station::PersistencePhase::failed;
        publish(slot, station::Phase::failed, station::Status::persistence_failure, "The TX permission could not be saved.");
        release(slot);
        return;
    }
    mStoreUse = StoreUse::enable;
    mApplyCorrelation = slot.request.correlation;
    mApplyGeneration = mDisableGeneration;
    mPersistence = station::PersistencePhase::saving;
    slot.state = SlotState::waiting_store;
}

// A Disable TX is complete when its save is settled and the transmit cleanup it
// started is finished. A cleanup that failed is reported as the failure it is;
// TX stays disabled and a repeated Disable retries the cleanup.
void LocalStation::settle_disable(Slot& slot) noexcept
{
    const auto view = mEngine.view();
    switch (cleanup_outcome(view))
    {
    case CleanupOutcome::done:
        finish(slot, {station::CommandStatus::ok, {}});
        break;
    case CleanupOutcome::waiting:
        slot.state = SlotState::waiting_cleanup;
        break;
    case CleanupOutcome::failed:
        publish(slot, station::Phase::failed, station::Status::station_failure, view.detail.view());
        release(slot);
        break;
    }
}

void LocalStation::settle_cleanup_waits(const station::EngineView& view) noexcept
{
    for (auto& slot : mSlots)
    {
        if (slot.state != SlotState::waiting_cleanup)
        {
            continue;
        }
        switch (cleanup_outcome(view))
        {
        case CleanupOutcome::done:
            finish(slot, {station::CommandStatus::ok, {}});
            break;
        case CleanupOutcome::failed:
            publish(slot, station::Phase::failed, station::Status::station_failure, view.detail.view());
            release(slot);
            break;
        case CleanupOutcome::waiting:
            break;
        }
    }
}

// A stop that was busy is finished when the station is idle, or has failed: the
// station then stays not idle until a stop is asked again, so waiting for idle
// alone would never end.
void LocalStation::settle_idle_waits(const station::EngineView& view) noexcept
{
    const bool failed = view.stop == station::StopProgress::failed;
    const bool idle = mEngine.idle();
    for (auto& slot : mSlots)
    {
        if (slot.state != SlotState::waiting_idle)
        {
            continue;
        }
        if (failed)
        {
            publish(slot, station::Phase::failed, station::Status::station_failure, view.detail.view());
            release(slot);
        }
        else if (slot.retire_receive && mEnvironment.receive_retire_failed())
        {
            // The host acted on the request to retire the route and could not.
            publish(slot, station::Phase::failed, station::Status::station_failure, receive_fault_text(mEnvironment.receive_state()));
            release(slot);
        }
        else if (idle && (!slot.retire_receive || mEnvironment.receive_retired()))
        {
            finish(slot, {station::CommandStatus::ok, {}});
        }
    }
}

// Completes the commands whose wire milestone the station has now reached, or
// reports the failure that ended them first.
void LocalStation::settle_milestones(const station::EngineView& view) noexcept
{
    for (auto& slot : mSlots)
    {
        if (slot.state == SlotState::waiting_milestone)
        {
            settle_milestone(slot, view);
        }
    }
}

void LocalStation::settle_milestone(Slot& slot, const station::EngineView& view) noexcept
{
    switch (slot.milestone)
    {
    case Milestone::hold_settled:
        settle_hold(slot, view);
        break;
    case Milestone::sound_played:
        settle_sound(slot, view);
        break;
    case Milestone::message_played:
        settle_message(slot, view);
        break;
    case Milestone::link_retired:
        // A bound unlink is settled by its exchange's notices.
        if (slot.exchange == 0U && view.link == station::LinkPhase::idle)
        {
            finish(slot, {station::CommandStatus::ok, {}});
        }
        break;
    case Milestone::receive_state:
        settle_receive(slot);
        break;
    case Milestone::link_up:
    case Milestone::none:
        break; // A call is settled by its exchange notices.
    }
}

// The operator's receive request goes to the host, which starts or retires the route
// on its own turn. It is refused while a scan or an exchange is under way and while
// another receive change is waiting for the host, so that one request is in flight at
// a time. It is complete when the route is actually receiving (Enable) or actually
// retired (Disable), and it fails with the host's reason when the host could not.
void LocalStation::execute_receive(Slot& slot) noexcept
{
    if (!mEnvironment.has_receive())
    {
        publish(slot, station::Phase::rejected, station::Status::unavailable, "The ALE receive route is not available.");
        release(slot);
        return;
    }
    // A stop that is still retiring the route owns the host's request: no other change
    // may overwrite its wish to stop.
    const bool in_flight = std::ranges::any_of(mSlots,
                                               [&slot](const Slot& other)
                                               {
                                                   return &other != &slot && ((other.state == SlotState::waiting_milestone && other.milestone == Milestone::receive_state) ||
                                                                              (other.state == SlotState::waiting_idle && other.retire_receive));
                                               });
    const auto view = mEngine.view();
    if (in_flight || view.scan != station::ScanPhase::stopped || view.link != station::LinkPhase::idle || !mEngine.idle())
    {
        publish(slot, station::Phase::rejected, station::Status::busy,
                in_flight ? "A receive change is already waiting for the host." : "Stop ALE scan or exchange before changing its receive route.");
        release(slot);
        return;
    }
    mEnvironment.request_receive(slot.request.enabled);
    slot.state = SlotState::waiting_milestone;
    slot.milestone = Milestone::receive_state;
}

void LocalStation::settle_receive(Slot& slot) noexcept
{
    using modem_app::terminal::StationReceivePhase;
    const auto state = mEnvironment.receive_state();
    // Until the host has acted on this request, the state is the one before it: an
    // earlier failure is not this request's.
    if (!state.settled || state.requested != slot.request.enabled)
    {
        return;
    }
    if (state.phase == StationReceivePhase::faulted)
    {
        publish(slot, station::Phase::failed, station::Status::station_failure, std::string_view{state.fault.data()});
        release(slot);
    }
    else if (slot.request.enabled && state.phase == StationReceivePhase::receiving)
    {
        finish(slot, {station::CommandStatus::ok, {}});
    }
    else if (!slot.request.enabled && state.phase == StationReceivePhase::stopped)
    {
        finish(slot, {station::CommandStatus::ok, {}});
    }
    else if (state.phase == StationReceivePhase::stopped)
    {
        // The host examined the request and the route is not running: not a success.
        publish(slot, station::Phase::failed, station::Status::station_failure, "ALE receive did not start.");
        release(slot);
    }
}

// A receive change that the station was stopped or detached before it finished is
// cancelled, and a queued one is never started.
void LocalStation::cancel_receive_commands() noexcept
{
    for (auto& slot : mSlots)
    {
        const bool queued = slot.state == SlotState::queued && slot.request.operation == station::Operation::set_receive_enabled;
        const bool waiting = slot.state == SlotState::waiting_milestone && slot.milestone == Milestone::receive_state;
        if (waiting)
        {
            // The host has not necessarily acted on it: its wish must not outlive the
            // command, or the worker could start the route after the stop.
            mEnvironment.revoke_receive();
        }
        if (queued || waiting)
        {
            publish(slot, station::Phase::cancelled, station::Status::cancelled, "The station was stopped.");
            release(slot);
        }
    }
}

void LocalStation::settle_hold(Slot& slot, const station::EngineView& view) noexcept
{
    if (view.scan == station::ScanPhase::manual_hold)
    {
        finish(slot, {station::CommandStatus::ok, {}});
    }
    else if (view.scan == station::ScanPhase::stopped || view.scan == station::ScanPhase::faulted)
    {
        publish(slot, station::Phase::failed, station::Status::station_failure, "The scan stopped before the channel was held.");
        release(slot);
    }
}

// A sounding is read from the engine's typed result for it: played, cut short by
// a Disable TX or a stop, or failed.
void LocalStation::settle_sound(Slot& slot, const station::EngineView& view) noexcept
{
    if (view.sounding)
    {
        return;
    }
    switch (view.sounding_result)
    {
    case station::SoundingResult::played:
        settle_receive_restored(slot, view);
        break;
    case station::SoundingResult::interrupted:
        publish(slot, station::Phase::cancelled, station::Status::cancelled, "The sounding was interrupted before it finished.");
        release(slot);
        break;
    case station::SoundingResult::failed:
        publish(slot, station::Phase::failed, station::Status::station_failure, view.detail.view());
        release(slot);
        break;
    case station::SoundingResult::none:
        break;
    }
}

// A transmission is over for the operator when receive is back as well. If the
// receive route cannot be restored the scan has stopped, and the command says so.
void LocalStation::settle_receive_restored(Slot& slot, const station::EngineView& view) noexcept
{
    // A scan that has stopped or faulted is evidence that receive was not restored,
    // whatever the pending flag says: a retired route clears it. Restoration is
    // complete only when it is no longer pending and the scan is still running.
    if (view.scan == station::ScanPhase::stopped || view.scan == station::ScanPhase::faulted)
    {
        publish(slot, station::Phase::failed, station::Status::station_failure, "Receive could not be restored after the transmission.");
        release(slot);
    }
    else if (!view.receive_pending)
    {
        finish(slot, {station::CommandStatus::ok, {}});
    }
}

void LocalStation::settle_message(Slot& slot, const station::EngineView& view) noexcept
{
    if (view.message == station::MessagePhase::transmitted)
    {
        settle_receive_restored(slot, view);
    }
    else if (view.message == station::MessagePhase::failed)
    {
        publish(slot, station::Phase::failed, station::Status::station_failure, view.detail.view());
        release(slot);
    }
    else if (view.message == station::MessagePhase::cancelled)
    {
        publish(slot, station::Phase::cancelled, station::Status::cancelled, "The message was cancelled.");
        release(slot);
    }
}

// A call is completed when its link is up and failed when the exchange ends
// without one. An operator stop is a cancellation, not a station failure.
void LocalStation::settle_link(Slot& slot, const station::ExchangeNotice& notice) noexcept
{
    if (notice.outcome == station::ExchangeOutcome::linked)
    {
        publish(slot, station::Phase::completed, station::Status::ok);
        release(slot);
        return;
    }
    if (notice.end == station::ExchangeEnd::none)
    {
        return; // Progress that is not yet a link.
    }
    if (notice.end == station::ExchangeEnd::operator_stop)
    {
        publish(slot, station::Phase::cancelled, station::Status::cancelled, notice.detail.view());
    }
    else
    {
        publish(slot, station::Phase::failed, station::Status::station_failure, notice.detail.view());
    }
    release(slot);
}

// An unlink is completed when the exchange has ended by its own unlinking or by
// the peer's closure first. A stop is a cancellation, and an unlink whose
// transmission or cleanup failed is a failure that says so.
void LocalStation::settle_unlink(Slot& slot, const station::ExchangeNotice& notice) noexcept
{
    using station::ExchangeEnd;
    switch (notice.end)
    {
    case ExchangeEnd::none:
        return; // Progress, not the end.
    case ExchangeEnd::unlinked:
    case ExchangeEnd::peer_closed:
    case ExchangeEnd::ended_early:
    case ExchangeEnd::inactivity:
        publish(slot, station::Phase::completed, station::Status::ok);
        break;
    case ExchangeEnd::operator_stop:
        publish(slot, station::Phase::cancelled, station::Status::cancelled, notice.detail.view());
        break;
    case ExchangeEnd::response_timeout:
    case ExchangeEnd::acknowledgment_timeout:
    case ExchangeEnd::hard_failure:
    case ExchangeEnd::station_fault:
        publish(slot, station::Phase::failed, station::Status::station_failure, notice.detail.view());
        break;
    }
    release(slot);
}

void LocalStation::cancel_queued_actions() noexcept
{
    cancel_receive_commands();
    for (auto& slot : mSlots)
    {
        if (slot.state != SlotState::queued)
        {
            continue;
        }
        using station::Operation;
        switch (slot.request.operation)
        {
        case Operation::scan:
        case Operation::sound:
        case Operation::call:
        case Operation::call_with_message:
        case Operation::send_linked_message:
        case Operation::unlink:
            publish(slot, station::Phase::cancelled, station::Status::cancelled, "The station was stopped.");
            release(slot);
            break;
        default:
            break;
        }
    }
}

void LocalStation::cancel_queued() noexcept
{
    for (auto& slot : mSlots)
    {
        if (slot.state == SlotState::queued)
        {
            publish(slot, station::Phase::cancelled, station::Status::cancelled, "The station is detaching.");
            release(slot);
        }
    }
}

void LocalStation::finish(Slot& slot, const station::CommandResult& result) noexcept
{
    const auto mapped = map_result(result.status);
    publish(slot, mapped.phase, mapped.status, result.detail.view());
    release(slot);
}

void LocalStation::release(Slot& slot) noexcept
{
    slot.state = SlotState::free;
    slot.milestone = Milestone::none;
    slot.in_job = false;
    slot.retire_receive = false;
    publish_pending();
}

void LocalStation::publish(Slot& slot, station::Phase phase, station::Status status, std::string_view diagnostic, const station::SettingsCheck* check, const station::SettingsRecord* settings,
                           station::ResultOrigin origin) noexcept
{
    const auto& request = slot.request;
    if (!mLedger.publish(request.correlation, phase))
    {
        return;
    }
    auto& result = mResults[mResultsMade % mResults.size()];
    result = {};
    result.correlation = request.correlation;
    result.operation = request.operation;
    result.binding = request.binding;
    result.origin = origin;
    result.outcome.phase = phase;
    result.outcome.status = status;
    // The scope of the committed state at this moment, not of the last snapshot.
    result.outcome.scope = current_scope(mEngine.view());
    result.outcome.saved_revision = mSavedKnown ? mSaved.revision : 0U;
    static_cast<void>(result.outcome.diagnostic.assign(diagnostic.substr(0U, station::max_reason_bytes)));
    if (check != nullptr)
    {
        result.outcome.errors = check->errors;
    }
    if (settings != nullptr)
    {
        result.settings = *settings;
    }
    ++mResultsMade;
}

// --- Settings -------------------------------------------------------------------

void LocalStation::execute_settings(Slot& slot) noexcept
{
    using station::Operation;
    const auto& request = slot.request;
    if (request.operation == Operation::read_settings)
    {
        const auto& record = request.settings_selector == station::SettingsSelector::active ? mActive : mSaved;
        const bool present = request.settings_selector == station::SettingsSelector::active ? mActive.revision != 0U : mSavedKnown;
        if (!present)
        {
            publish(slot, station::Phase::rejected, station::Status::unavailable, "No settings are available.");
        }
        else
        {
            publish(slot, station::Phase::completed, station::Status::ok, "", nullptr, &record);
        }
        release(slot);
        return;
    }
    if (request.operation == Operation::validate_settings)
    {
        const auto check = mEngine.validate(*request.candidate);
        if (check.ok())
        {
            publish(slot, station::Phase::completed, station::Status::ok);
        }
        else
        {
            publish(slot, station::Phase::rejected, station::Status::invalid, check.reason, &check);
        }
        release(slot);
        return;
    }
    if (request.operation == Operation::apply_settings)
    {
        execute_apply(slot);
        return;
    }
    execute_save(slot);
}

void LocalStation::execute_apply(Slot& slot) noexcept
{
    const auto& request = slot.request;
    const auto check = mEngine.validate(*request.candidate);
    if (!check.ok())
    {
        publish(slot, station::Phase::rejected, station::Status::invalid, check.reason, &check);
        release(slot);
        return;
    }
    if (request.apply_mode == station::ApplyMode::volatile_only)
    {
        const auto applied = mEngine.apply(*request.candidate);
        if (applied.status != station::CommandStatus::ok)
        {
            finish(slot, applied);
            return;
        }
        mActive = {.revision = mActive.revision + 1U, .settings = station::at_current_schema(*request.candidate)};
        add_config_event();
        publish(slot, station::Phase::completed, station::Status::ok, "", nullptr, &mActive);
        release(slot);
        return;
    }
    // Durable: the complete candidate is saved first and activated once the
    // save has succeeded, so a failed save leaves both records as they were.
    if (!mEngine.idle())
    {
        publish(slot, station::Phase::rejected, station::Status::busy, "Stop the scan and exchange before changing the channel plan.");
        release(slot);
        return;
    }
    mCommitting = {.revision = mActive.revision + 1U, .settings = station::at_current_schema(*request.candidate)};
    if (mServices.store == nullptr || mServices.store->request_commit(mCommitting) != ModuleStatus::ok)
    {
        mPersistence = station::PersistencePhase::failed;
        publish(slot, station::Phase::failed, station::Status::persistence_failure, "The settings could not be saved.");
        release(slot);
        return;
    }
    mStoreUse = StoreUse::apply;
    mApplyCorrelation = request.correlation;
    mApplyGeneration = mDisableGeneration;
    mPersistence = station::PersistencePhase::saving;
    slot.state = SlotState::waiting_store;
}

// Save persists the active record. It is handed to the store with any older
// preference save, as one job, when the store is free.
void LocalStation::execute_save(Slot& slot) noexcept
{
    if (mActive.revision == 0U)
    {
        publish(slot, station::Phase::rejected, station::Status::unavailable, "There are no active settings to save.");
        release(slot);
        return;
    }
    slot.state = SlotState::waiting_store;
    mPersistRequested = true;
}

void LocalStation::poll_store() noexcept
{
    if (mServices.store == nullptr || mStoreUse == StoreUse::none)
    {
        return;
    }
    const auto polled = mServices.store->poll();
    if (polled && *polled)
    {
        finish_store(**polled);
    }
}

// Hands the current active record to the store as one job, when the store is
// free. Every command that waits for a save of the active record is bound to
// this job and completes with it; one that arrives later waits for the next.
void LocalStation::start_persist() noexcept
{
    if (!mPersistRequested || mStoreUse != StoreUse::none)
    {
        return;
    }
    mCommitting = mActive;
    const auto admitted = mServices.store != nullptr ? mServices.store->request_commit(mCommitting) : ModuleStatus::unavailable;
    if (admitted == ModuleStatus::busy)
    {
        return; // The store is finishing another job; try again on the next step.
    }
    mPersistRequested = false;
    if (admitted != ModuleStatus::ok)
    {
        mPersistence = station::PersistencePhase::failed;
        for (auto& slot : mSlots)
        {
            if (slot.state == SlotState::waiting_store)
            {
                publish(slot, station::Phase::failed, station::Status::persistence_failure, "The settings could not be saved.");
                release(slot);
            }
        }
        return;
    }
    mStoreUse = StoreUse::persist;
    mPersistence = station::PersistencePhase::saving;
    for (auto& slot : mSlots)
    {
        slot.in_job = slot.state == SlotState::waiting_store;
    }
}

void LocalStation::finish_store(const StationSettingsJob& job) noexcept
{
    const auto use = std::exchange(mStoreUse, StoreUse::none);
    if (use == StoreUse::load)
    {
        if (job.status == ModuleStatus::ok && job.record)
        {
            activate_loaded(*job.record);
        }
        else if (job.status != ModuleStatus::ok)
        {
            mPersistence = station::PersistencePhase::failed;
        }
        resolve_load_waiters();
        return;
    }
    if (use == StoreUse::apply)
    {
        finish_apply(job);
        return;
    }
    if (use == StoreUse::enable)
    {
        finish_enable(job);
        return;
    }
    finish_persist(job);
}

// The saved copy is the record the store was given, whatever the active record
// has become since; a preference that changed meanwhile is saved by a job of its own.
void LocalStation::finish_persist(const StationSettingsJob& job) noexcept
{
    const bool saved = job.status == ModuleStatus::ok;
    if (saved)
    {
        mSaved = mCommitting;
        mSavedKnown = true;
        const bool behind = mActive.revision != mCommitting.revision;
        mPersistRequested = mPersistRequested || behind;
        mPersistence = mPersistRequested ? station::PersistencePhase::saving : station::PersistencePhase::clean;
        add_config_event();
    }
    else
    {
        mPersistence = station::PersistencePhase::failed;
    }
    // Only the commands the job was started for complete with it. A command that
    // joined the wait after the job began stays waiting for the next one.
    for (auto& slot : mSlots)
    {
        if (slot.state != SlotState::waiting_store || !slot.in_job)
        {
            continue;
        }
        if (saved && slot.request.operation == station::Operation::set_transmit_enabled)
        {
            settle_disable(slot); // Saved; the transmit cleanup must be done too.
            continue;
        }
        if (saved)
        {
            publish(slot, station::Phase::completed, station::Status::ok);
        }
        else
        {
            publish(slot, station::Phase::failed, station::Status::persistence_failure, "The settings could not be saved.");
        }
        release(slot);
    }
}

void LocalStation::finish_apply(const StationSettingsJob& job) noexcept
{
    auto slot = std::ranges::find_if(mSlots, [this](const Slot& candidate) { return candidate.state == SlotState::waiting_store && candidate.request.correlation == mApplyCorrelation; });
    if (slot == mSlots.end())
    {
        return;
    }
    if (job.status != ModuleStatus::ok)
    {
        mPersistence = station::PersistencePhase::failed;
        publish(*slot, station::Phase::failed, station::Status::persistence_failure, "The settings could not be saved.");
        release(*slot);
        return;
    }
    // The record is saved as committed. It is activated with TX off if TX was
    // disabled after this change began: an older change never switches TX back on.
    auto candidate = station::at_current_schema(*slot->request.candidate); // validated before the save began
    const bool disabled_since = mDisableGeneration != mApplyGeneration;
    if (disabled_since)
    {
        candidate.tx_preference = false;
    }
    const auto applied = mEngine.apply(candidate);
    mSaved = mCommitting;
    mSavedKnown = true;
    if (applied.status == station::CommandStatus::ok)
    {
        mActive = {.revision = mActive.revision + 1U, .settings = candidate};
        mPersistRequested = mPersistRequested || disabled_since;
        mPersistence = mPersistRequested ? station::PersistencePhase::saving : station::PersistencePhase::clean;
    }
    else
    {
        mPersistence = station::PersistencePhase::saved_not_active;
    }
    add_config_event();
    if (applied.status != station::CommandStatus::ok)
    {
        publish(*slot, station::Phase::failed, station::Status::station_failure, "Saved, but the station could not activate the settings.");
    }
    else
    {
        publish(*slot, station::Phase::completed, station::Status::ok, "", nullptr, &mActive);
    }
    release(*slot);
}

// The saved record is activated as loaded, except that a Disable TX made while
// it was loading is kept: the record's TX preference is then off, and the saved
// copy is brought up to date by a save of its own.
void LocalStation::activate_loaded(const station::SettingsRecord& record) noexcept
{
    auto settings = record.settings;
    const bool disabled_since = mDisableGeneration != mLoadGeneration;
    if (disabled_since)
    {
        settings.tx_preference = false;
    }
    const auto check = mEngine.validate(settings);
    if (!check.ok() || mEngine.apply(settings).status != station::CommandStatus::ok)
    {
        mPersistence = station::PersistencePhase::failed;
        return;
    }
    // A record saved before the link timeout existed is schema 1 and means the
    // default; both copies are kept at the current schema.
    mActive = {.revision = 1U, .settings = station::at_current_schema(settings)};
    mSaved = {.revision = 1U, .settings = station::at_current_schema(record.settings)};
    mSavedKnown = true;
    if (disabled_since)
    {
        mPersistRequested = true;
        mPersistence = station::PersistencePhase::saving;
    }
    add_config_event();
}

// With no record to save against, a Disable TX that waited for the load has
// nothing left to save: it is complete when its transmit cleanup is.
void LocalStation::resolve_load_waiters() noexcept
{
    if (mActive.revision != 0U)
    {
        return;
    }
    mPersistRequested = false;
    for (auto& slot : mSlots)
    {
        if (slot.state == SlotState::waiting_store && slot.request.operation == station::Operation::set_transmit_enabled)
        {
            settle_disable(slot);
        }
    }
}

// An enable is saved first. It takes effect only when the save succeeded and no
// Disable TX came after it was asked for; a failed save changes nothing.
void LocalStation::finish_enable(const StationSettingsJob& job) noexcept
{
    auto slot = std::ranges::find_if(mSlots, [this](const Slot& candidate) { return candidate.state == SlotState::waiting_store && candidate.request.correlation == mApplyCorrelation; });
    if (slot == mSlots.end())
    {
        return;
    }
    if (job.status != ModuleStatus::ok)
    {
        mPersistence = station::PersistencePhase::failed;
        publish(*slot, station::Phase::failed, station::Status::persistence_failure, "The TX permission could not be saved.");
        release(*slot);
        return;
    }
    mSaved = mCommitting;
    mSavedKnown = true;
    if (mDisableGeneration != mApplyGeneration)
    {
        // A newer Disable TX stands; the saved copy is brought up to date by a save.
        mPersistRequested = true;
        mPersistence = station::PersistencePhase::saving;
        add_config_event();
        publish(*slot, station::Phase::cancelled, station::Status::cancelled, "TX was disabled after this request.");
        release(*slot);
        return;
    }
    mEngine.set_transmit_permission(true);
    note_preferences();
    mPersistRequested = mPersistRequested || !(mActive.settings == mSaved.settings);
    mPersistence = mPersistRequested ? station::PersistencePhase::saving : station::PersistencePhase::clean;
    add_config_event();
    publish(*slot, station::Phase::completed, station::Status::ok);
    release(*slot);
}

// The scalar permission and answer preferences the station holds are part of the
// active record. A change made outside apply keeps the readback coherent.
void LocalStation::note_preferences() noexcept
{
    if (mActive.revision == 0U)
    {
        return;
    }
    const auto& held = mEngine.settings();
    if (mActive.settings.tx_preference != held.tx_preference || mActive.settings.auto_answer != held.auto_answer)
    {
        mActive.settings.tx_preference = held.tx_preference;
        mActive.settings.auto_answer = held.auto_answer;
        ++mActive.revision;
        add_config_event();
    }
}

// --- Events -----------------------------------------------------------------------

std::uint64_t LocalStation::add_event(station::EventKind kind, station::EventBody body) noexcept
{
    auto& event = mEvents[mEventNext % mEvents.size()];
    event = {};
    event.meta.kind = kind;
    event.meta.boot = mBootId;
    event.meta.sequence = mEventNext;
    event.meta.station_epoch = mEngine.session();
    event.meta.monotonic_us = monotonic_us();
    event.meta.time_basis = station::TimeBasis::occurrence;
    event.meta.source = station::Source::live;
    event.meta.utc = station::UtcTime{.unix_milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
                                      .source = station::UtcSource::execution_host_clock};
    event.delivery = station::EventDelivery::live;
    event.body = body;
    return mEventNext++;
}

// What the receiver heard, up to a bounded number per step, becomes events: the
// reception itself and the supplementary facts that point back at it. The time of
// a reception is when the receiver published it, not when the signal arrived, so
// the event says publication_only and holds no UTC.
void LocalStation::drain_observations() noexcept
{
    constexpr unsigned per_step = 8U;
    modem_app::terminal::AleRxObservation observation{};
    for (unsigned count = 0U; count < per_step; ++count)
    {
        if (mEnvironment.poll_observation(observation) != ModuleStatus::ok)
        {
            return;
        }
        publish_observation(observation);
    }
}

void LocalStation::publish_observation(const modem_app::terminal::AleRxObservation& observation) noexcept
{
    auto facts = station::reception_facts_from(observation);
    const auto slot = mEventNext % mEvents.size();
    const auto sequence = add_event(station::EventKind::reception, facts.reception);
    auto& meta = mEvents[slot].meta;
    meta.sample = facts.sample;
    meta.input_epoch = facts.input_epoch;
    meta.channel_generation = facts.channel_generation;
    meta.source = facts.source;
    meta.time_basis = station::TimeBasis::publication_only;
    meta.utc.reset();
    // A supplementary event keeps its parent's receive facts and takes only its own
    // kind and sequence: the parent is publication-only, so it has no UTC either.
    const auto parent = meta;
    const auto supplement = [this, &parent](station::EventKind kind, station::EventBody body)
    {
        const auto child = add_event(kind, std::move(body));
        auto& child_meta = mEvents[child % mEvents.size()].meta;
        child_meta.sample = parent.sample;
        child_meta.input_epoch = parent.input_epoch;
        child_meta.channel_generation = parent.channel_generation;
        child_meta.source = parent.source;
        child_meta.time_basis = parent.time_basis;
        child_meta.utc.reset();
    };
    for (auto& amd : facts.amd.values())
    {
        auto body = amd;
        body.reception_sequence = sequence;
        supplement(station::EventKind::amd_received, body);
    }
    if (facts.quality)
    {
        facts.quality->reception_sequence = sequence;
        supplement(station::EventKind::local_quality, *facts.quality);
    }
    for (auto& report : facts.peer_reports.values())
    {
        auto body = report;
        body.reception_sequence = sequence;
        supplement(station::EventKind::peer_lqa, body);
    }
}

void LocalStation::add_config_event() noexcept
{
    add_event(station::EventKind::config_change, station::ConfigChange{.active_revision = mActive.revision,
                                                                       .saved_revision = mSavedKnown ? mSaved.revision : 0U,
                                                                       .active_policy = mActive.settings.loss_policy,
                                                                       .saved_policy = mSaved.settings.loss_policy,
                                                                       .persistence = mPersistence});
}

void LocalStation::on_exchange(const station::ExchangeNotice& notice) noexcept
{
    // A call that is starting learns its exchange from the first notice.
    if (mStarting != nullptr && notice.local_origin && mStarting->exchange == 0U)
    {
        mStarting->exchange = notice.exchange_id;
    }
    if (const auto transition = station::link_transition_for(notice, 0U))
    {
        add_event(station::EventKind::link_transition, *transition);
    }
    else if (notice.peer_lqa)
    {
        station::PeerLqaEvent report{};
        report.exchange_id = notice.exchange_id;
        static_cast<void>(report.peer.assign(notice.peer.view()));
        report.report = *notice.peer_lqa;
        add_event(station::EventKind::peer_lqa, report);
    }
    for (auto& slot : mSlots)
    {
        if (slot.state != SlotState::waiting_milestone || slot.exchange != notice.exchange_id)
        {
            continue;
        }
        if (slot.milestone == Milestone::link_up)
        {
            settle_link(slot, notice);
            return;
        }
        if (slot.milestone == Milestone::link_retired)
        {
            settle_unlink(slot, notice);
            return;
        }
    }
}

// --- The snapshot -----------------------------------------------------------------

void LocalStation::publish_pending() noexcept
{
    // The admitted, unfinished mutations in the order they were admitted.
    std::array<const Slot*, station::ResultReservations::max_outstanding> open{};
    std::size_t count{};
    for (const auto& slot : mSlots)
    {
        if (slot.state != SlotState::free && station::admission_class(slot.request.operation, slot.request.enabled) != station::AdmissionClass::control)
        {
            open[count++] = &slot;
        }
    }
    // At most fourteen entries, ordered by insertion: bounded and plain.
    for (std::size_t next = 1U; next < count; ++next)
    {
        const Slot* moving = open[next];
        std::size_t place = next;
        while (place > 0U && open[place - 1U]->order > moving->order)
        {
            open[place] = open[place - 1U];
            --place;
        }
        open[place] = moving;
    }
    station::BoundedList<station::Pending, station::max_pending> pending{};
    for (std::size_t index = 0U; index < count && index < station::max_pending; ++index)
    {
        static_cast<void>(pending.push_back({mEngine.session(), open[index]->request.correlation, open[index]->request.operation, station::Phase::accepted}));
    }
    if (!(pending == mSnapshot.pending))
    {
        mSnapshot.pending = pending;
        ++mSnapshot.revision;
    }
}

// The scope tokens of the station's committed state: what a command built from
// a snapshot has to match.
station::Scope LocalStation::current_scope(const station::EngineView& view) const noexcept
{
    station::Scope scope{};
    scope.station_epoch = mEngine.session();
    scope.command_scope = view.command_scope;
    scope.config_revision = mActive.revision;
    scope.channel_generation = mEnvironment.receive_generation();
    scope.link_epoch = view.exchange_id;
    return scope;
}

// The receive phase the snapshot shows is the host's: what the operator asked for and
// where the route stands, not a guess from whether audio is running.
station::ReceivePhase LocalStation::receive_phase() const noexcept
{
    using modem_app::terminal::StationReceivePhase;
    switch (mEnvironment.receive_state().phase)
    {
    case StationReceivePhase::starting:
        return station::ReceivePhase::starting;
    case StationReceivePhase::receiving:
        return station::ReceivePhase::receiving;
    case StationReceivePhase::stopping:
        return station::ReceivePhase::stopping;
    case StationReceivePhase::faulted:
        return station::ReceivePhase::faulted;
    case StationReceivePhase::stopped:
        break;
    }
    return station::ReceivePhase::stopped;
}

station::Snapshot LocalStation::build_snapshot(const station::EngineView& view) const noexcept
{
    station::Snapshot out{};
    out.binding = mBinding;
    out.scope = current_scope(view);
    out.saved_revision = mSavedKnown ? mSaved.revision : 0U;
    out.receive = receive_phase();
    out.scan = view.scan;
    out.link = view.link;
    out.message = view.message;
    if (view.current_channel)
    {
        out.channel_index = static_cast<std::uint8_t>(*view.current_channel);
    }
    out.group_index = mEngine.settings().selected_group;
    out.peer = view.peer;
    if (view.exchange_id != 0U)
    {
        out.current_exchange = view.exchange_id;
    }
    out.confirmed_hz = view.confirmed_hz;
    out.tx_preference = view.transmit_armed;
    const auto& call = view.actions[static_cast<std::size_t>(station::Action::call)];
    out.tx_effective = call.available;
    out.inhibit = call.available ? station::Inhibit::none : call.inhibit;
    fill_readiness(out);
    out.cleanup = view.transmit_cleanup_pending ? station::CleanupPhase::pending : station::CleanupPhase::none;
    out.persistence = mPersistence;
    out.active_loss_policy = mActive.settings.loss_policy;
    out.saved_loss_policy = mSaved.settings.loss_policy;
    out.peer_lqa = view.peer_lqa;
    out.pending = mSnapshot.pending;
    out.event_next = mEventNext;
    out.event_first_retained = mEventNext > mEvents.size() ? mEventNext - mEvents.size() : 1U;
    fill_actions(out, view);
    static_cast<void>(out.diagnostic.assign(view.detail.view()));
    return out;
}

// Whether the host's radio and Audio let the station receive and transmit.
void LocalStation::fill_readiness(station::Snapshot& out) const noexcept
{
    using station::Readiness;
    const auto radio = mEnvironment.radio();
    const bool radio_ready = radio.phase == station::RadioPhase::receive_confirmed || radio.phase == station::RadioPhase::transmit_confirmed;
    const bool bound = radio.phase != station::RadioPhase::no_provider;
    out.rx_readiness = !bound ? Readiness::unavailable : (radio_ready && mEnvironment.live_input_ready() ? Readiness::ready : Readiness::not_ready);
    out.tx_readiness = !bound ? Readiness::unavailable : (radio_ready && mEnvironment.output_ready() ? Readiness::ready : Readiness::not_ready);
}

// The wire's action list, in ascending (operation, variant) order. An action
// whose target state already holds is harmless to repeat, so it is available on
// the wire; a presenter that needs it disabled reads the state.
void LocalStation::fill_actions(station::Snapshot& out, const station::EngineView& view) const noexcept
{
    using station::Operation;
    const auto state_of = [&view](station::Action action)
    {
        const auto& item = view.actions[static_cast<std::size_t>(action)];
        return std::pair{item.available || item.redundant, item.available || item.redundant ? station::Inhibit::none : item.inhibit};
    };
    const auto add = [&out, &state_of](Operation operation, std::uint8_t variant, station::Action action)
    {
        const auto [available, reason] = state_of(action);
        static_cast<void>(out.actions.push_back({operation, variant, available, reason}));
    };
    add(Operation::apply_settings, 0U, station::Action::configure_channels);
    add(Operation::apply_settings, 1U, station::Action::configure_channels);
    const bool can_save = mServices.store != nullptr && mStoreUse == StoreUse::none && mActive.revision != 0U;
    static_cast<void>(out.actions.push_back({Operation::save_settings, 0U, can_save, can_save ? station::Inhibit::none : station::Inhibit::busy}));
    // Enabling or disabling receive needs the host's receive route and nothing else.
    const bool can_receive = mEnvironment.has_receive();
    const auto receive_reason = can_receive ? station::Inhibit::none : station::Inhibit::radio_not_ready;
    static_cast<void>(out.actions.push_back({Operation::set_receive_enabled, 0U, can_receive, receive_reason}));
    static_cast<void>(out.actions.push_back({Operation::set_receive_enabled, 1U, can_receive, receive_reason}));
    add(Operation::scan, 0U, station::Action::scan_start);
    add(Operation::scan, 1U, station::Action::scan_hold);
    add(Operation::scan, 2U, station::Action::scan_resume);
    add(Operation::scan, 3U, station::Action::scan_stop);
    add(Operation::set_transmit_enabled, 0U, station::Action::disarm_transmit);
    add(Operation::set_transmit_enabled, 1U, station::Action::arm_transmit);
    add(Operation::sound, 0U, station::Action::sound_twas);
    add(Operation::sound, 1U, station::Action::sound_tis);
    add(Operation::call, 0U, station::Action::call);
    add(Operation::call, 1U, station::Action::call);
    add(Operation::call_with_message, 0U, station::Action::call_with_message);
    add(Operation::send_linked_message, 0U, station::Action::send_message);
    add(Operation::unlink, 0U, station::Action::unlink);
    static_cast<void>(out.actions.push_back({Operation::stop_ale, 0U, true, station::Inhibit::none}));
}

void LocalStation::refresh_snapshot() noexcept
{
    const auto view = mEngine.view();
    auto next = build_snapshot(view);
    // The revision is the provider's own: it moves only when the state does.
    next.revision = mSnapshot.revision;
    if (!(next == mSnapshot))
    {
        next.revision = mSnapshot.revision + 1U;
        mSnapshot = next;
    }
    mScope = mSnapshot.scope;
}

} // namespace modem_modules
