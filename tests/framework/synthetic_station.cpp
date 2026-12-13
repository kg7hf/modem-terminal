/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// A stand-in ALE station provider for the framework tests. It is loaded as a
// real module and reached only through ModuleRegistry. It runs no modem, no
// radio and no audio: it keeps the role's promises about copies, reserved
// results, snapshots, event cursors and detaching, and nothing else. The
// "station" does its work when results are polled, which stands in for the
// owner context a real provider runs on.
//
// A test changes TERMINAL_ST01_STATION_SESSION to say that the station came
// back under a new session. The stand-in then issues a new binding and takes
// in two events that happened while it was away, as recovered history.
#include "synthetic_station.hpp"

#include "shared/station/ale_result_reservations.hpp"
#include "terminal/ale_station.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <new>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;
namespace station = modem_app::station;

constexpr station::Token fixture_boot = 2U;
constexpr station::Token fixture_epoch = 3U;
constexpr std::size_t retained_events = 4U;
constexpr std::size_t events_missed_while_away = 2U;

std::uint64_t requested_session() noexcept
{
    const auto* text = std::getenv("TERMINAL_ST01_STATION_SESSION");
    return text == nullptr ? 0U : std::strtoull(text, nullptr, 10);
}

// How a hosted fixture behaves: normally, with a start that fails, or with a
// stop, drain and Release that each answer busy until the host has stepped it.
enum class Behavior : std::uint8_t
{
    normal,
    start_fails,
    slow_retirement
};

class StationFixture final : public Module, public AleStationProvider, public StationOwner
{
public:
    explicit StationFixture(station::StationLocation location, const LocalStationServices* services = nullptr, Behavior behavior = Behavior::normal) noexcept : mLocation{location}, mBehavior{behavior}
    {
        if (services != nullptr)
        {
            // The pointers are copied; the context is never borrowed.
            mServices = *services;
            mHosted = true;
        }
        mSnapshot.revision = 1U;
        mSnapshot.binding = mBinding;
        mSession = requested_session();
        mSnapshot.scope.station_epoch = fixture_epoch;
        mSnapshot.scope.command_scope = 4U;
        static_cast<void>(mDevice.push_back(std::uint8_t{0x01U}));
    }

    RoleViews roles() noexcept override
    {
        RoleViews views{};
        views.ale_station = this;
        views.station_owner = mHosted ? this : nullptr;
        return views;
    }

    // The host's owner step. It uses the host's services the way a local
    // station does, so a test can watch the calls and try to re-enter from them.
    void step() noexcept override
    {
        ++mSteps;
        if (mServices.core != nullptr)
        {
            static_cast<void>(mServices.core->issue_identity());
        }
        if (mServices.radio != nullptr)
        {
            static_cast<void>(mServices.radio->state());
        }
        if (mPhase == station::LifecyclePhase::detaching)
        {
            ++mDetachSteps;
        }
        work();
    }

    // The host's stop: the fixture shows the cause it was given in its snapshot's
    // diagnostic and has nothing to retire.
    ModuleStatus stop(StationStopCause cause) noexcept override
    {
        static_cast<void>(mSnapshot.diagnostic.assign(cause == StationStopCause::host_fault ? "stopped for a host fault" : "stopped by the operator"));
        ++mSnapshot.revision;
        return ModuleStatus::ok;
    }

    // Idle also needs every result taken: an unread result keeps the station busy.
    bool idle() const noexcept override { return mRequestsDone == mRequestCount && mResultsTaken == mResultsMade && mPhase != station::LifecyclePhase::detaching; }
    ModuleDiagnostic diagnostic() const noexcept override { return {}; }
    ModuleStatus start() noexcept override
    {
        if (mBehavior == Behavior::start_fails)
        {
            return ModuleStatus::failed;
        }
        mPhase = station::LifecyclePhase::connected;
        return ModuleStatus::ok;
    }
    // A slow retirement answers busy until the host has stepped the module. The
    // detach itself takes two steps, so the stop is first asked after step two:
    // it needs a third step, the drain a fourth and Release a fifth.
    ModuleStatus request_stop() noexcept override { return slow_retirement() && mSteps < 3U ? ModuleStatus::busy : ModuleStatus::ok; }
    ModuleStatus drain() noexcept override { return slow_retirement() && mSteps < 4U ? ModuleStatus::busy : ModuleStatus::ok; }
    ModuleStatus Release() noexcept override
    {
        if (slow_retirement() && mSteps < 5U)
        {
            return ModuleStatus::busy;
        }
        delete this;
        return ModuleStatus::ok;
    }

    station::ProviderInfo info() const noexcept override
    {
        station::ProviderInfo result{};
        result.location = mLocation;
        result.binding = mBinding;
        result.device_id = mDevice;
        result.boot_id = fixture_boot;
        result.session_id = 1U;
        result.limits = {.max_channels = 32U, .max_groups = 16U, .max_members = 32U, .max_address = 15U, .max_amd = 90U};
        static_cast<void>(result.capabilities.push_back({station::Operation::scan, 0x000FU}));
        static_cast<void>(result.capabilities.push_back({station::Operation::stop_ale, 0x0001U}));
        result.connection = station::Readiness::ready;
        return result;
    }

    station::SubmitStatus submit(const station::StationRequestView& request) noexcept override
    {
        rebind_if_asked();
        if (mPhase != station::LifecyclePhase::connected)
        {
            return station::SubmitStatus::unavailable;
        }
        auto& place = mRequests[mRequestCount % mRequests.size()];
        if (mRequestCount - mRequestsDone == mRequests.size())
        {
            return station::SubmitStatus::busy;
        }
        // Copy first, into the place the request will be executed from. A
        // refused copy leaves that place as it was.
        const auto copied = station::copy_request(request, place);
        if (copied != station::Status::ok)
        {
            return copied == station::Status::unsupported ? station::SubmitStatus::unsupported : station::SubmitStatus::invalid;
        }
        if (place.binding != mBinding)
        {
            // Prepared against a station authority this provider no longer has.
            return station::SubmitStatus::stale;
        }
        const auto reserved = mLedger.reserve(place.correlation, station::admission_class(place.operation, place.enabled));
        if (reserved == station::SubmitStatus::accepted)
        {
            ++mRequestCount;
        }
        return reserved;
    }

    station::ResultCount poll_results(std::span<station::StationCommandResult> results) noexcept override
    {
        rebind_if_asked();
        work();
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

    station::SnapshotCopy copy_snapshot(station::Revision after, station::Snapshot& snapshot) noexcept override
    {
        rebind_if_asked();
        if (after == mSnapshot.revision)
        {
            return {station::SnapshotStatus::unchanged, mSnapshot.revision, mBinding};
        }
        snapshot = mSnapshot;
        return {after > mSnapshot.revision ? station::SnapshotStatus::stale : station::SnapshotStatus::current, mSnapshot.revision, mBinding};
    }

    station::EventBatch read_events(station::EventCursor cursor, std::span<station::StationEvent> events) noexcept override
    {
        rebind_if_asked();
        const auto first = mEventNext > retained_events ? mEventNext - retained_events : 1U;
        station::EventBatch batch{};
        batch.next_cursor = {mDevice, fixture_boot, first};
        const bool fresh = cursor.boot == 0U && cursor.next_sequence == 0U;
        if (!fresh && (cursor.boot != fixture_boot || !(cursor.device == mDevice)))
        {
            batch.status = station::EventBatchStatus::reset_required;
            return batch;
        }
        auto sequence = std::max(cursor.next_sequence, first);
        batch.lost_before_first = fresh ? 0U : sequence - std::max<std::uint64_t>(cursor.next_sequence, 1U);
        const auto limit = std::min(events.size(), station::max_events_per_read);
        while (batch.written < limit && sequence < mEventNext)
        {
            events[batch.written] = mEvents[sequence % retained_events];
            ++batch.written;
            ++sequence;
        }
        batch.status = station::EventBatchStatus::ok;
        batch.next_cursor.next_sequence = sequence;
        batch.more_pending = sequence < mEventNext;
        return batch;
    }

    station::DetachStatus request_detach() noexcept override
    {
        if (mPhase == station::LifecyclePhase::detached)
        {
            return station::DetachStatus::detached;
        }
        if (mLocation == station::StationLocation::remote)
        {
            // Control is given up at once. The modem carries on under its
            // own loss policy, here "continue operation".
            mPhase = station::LifecyclePhase::detached;
            mDisposition = station::StationDisposition::continuing;
            return station::DetachStatus::detached;
        }
        if (mPhase != station::LifecyclePhase::detaching)
        {
            // The local station has begun its checked stop and still holds
            // its radio and audio.
            mPhase = station::LifecyclePhase::detaching;
            mDetachSteps = 0U;
            return station::DetachStatus::started;
        }
        if (mHosted && mDetachSteps < 2U)
        {
            // The hosted station finishes its stop on the host's steps.
            return station::DetachStatus::already_detaching;
        }
        // Asked again: the stop has finished in the meantime.
        mPhase = station::LifecyclePhase::detached;
        mDisposition = station::StationDisposition::stopped;
        return station::DetachStatus::detached;
    }

    station::ProviderLifecycle lifecycle() const noexcept override
    {
        station::ProviderLifecycle result{};
        result.phase = mPhase;
        result.drained = mPhase == station::LifecyclePhase::detached;
        result.disposition = mDisposition;
        return result;
    }

private:
    // The station is back under a new session: a new binding, a new provider
    // revision, and the events of the absence taken in as history.
    void rebind_if_asked() noexcept
    {
        const auto session = requested_session();
        if (session == mSession)
        {
            return;
        }
        mSession = session;
        ++mBinding;
        mSnapshot.binding = mBinding;
        ++mSnapshot.revision;
        for (std::size_t missed = 0U; missed < events_missed_while_away; ++missed)
        {
            add_event(station::EventDelivery::recovered);
        }
    }

    void add_event(station::EventDelivery delivery) noexcept
    {
        auto& event = mEvents[mEventNext % retained_events];
        event = {};
        event.meta.kind = station::EventKind::config_change;
        event.meta.boot = fixture_boot;
        event.meta.sequence = mEventNext;
        event.meta.station_epoch = fixture_epoch;
        event.delivery = delivery;
        event.body = station::ConfigChange{.active_revision = mActive.revision};
        ++mEventNext;
        mSnapshot.event_next = mEventNext;
    }

    void work() noexcept
    {
        for (; mRequestsDone != mRequestCount; ++mRequestsDone)
        {
            execute(mRequests[mRequestsDone % mRequests.size()]);
        }
    }

    void publish(const station::StationRequest& request, station::Phase phase, station::Status status, const station::SettingsRecord* settings = nullptr,
                 station::ResultOrigin origin = station::ResultOrigin::station) noexcept
    {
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
        result.outcome.scope = mSnapshot.scope;
        if (station::is_terminal(phase) && !request.peer.empty())
        {
            // Echo what the station kept, to show it is the owned copy.
            std::array<char, station::max_address_bytes + 1U + station::max_amd_bytes> echo{};
            auto end = std::ranges::copy(request.peer.view(), echo.begin()).out;
            *end++ = ':';
            end = std::ranges::copy(request.text.view(), end).out;
            static_cast<void>(result.outcome.diagnostic.assign({echo.data(), static_cast<std::size_t>(end - echo.begin())}));
        }
        if (settings != nullptr)
        {
            result.settings = *settings;
        }
        ++mResultsMade;
    }

    void execute(const station::StationRequest& request) noexcept
    {
        using station::Operation;
        if (request.binding != mBinding)
        {
            // Admitted under a binding that ended before the command was
            // handed on. The provider answers; the station never sees it.
            publish(request, station::Phase::rejected, station::Status::stale, nullptr, station::ResultOrigin::provider);
            return;
        }
        const bool unconditional =
            request.operation == Operation::stop_ale || request.operation == Operation::read_settings || (request.operation == Operation::set_transmit_enabled && !request.enabled);
        if (!unconditional && request.scope.station_epoch != mSnapshot.scope.station_epoch)
        {
            publish(request, station::Phase::rejected, station::Status::stale);
            return;
        }
        if (request.operation == Operation::read_settings)
        {
            if (mActive.revision == 0U)
            {
                publish(request, station::Phase::rejected, station::Status::unavailable);
            }
            else
            {
                publish(request, station::Phase::completed, station::Status::ok, &mActive);
            }
            return;
        }
        publish(request, station::Phase::accepted, station::Status::ok);
        if (request.operation == Operation::apply_settings && request.candidate)
        {
            mActive = {.revision = mActive.revision + 1U, .settings = *request.candidate};
            mSnapshot.scope.config_revision = mActive.revision;
            ++mSnapshot.revision;
            add_event(station::EventDelivery::live);
        }
        else if (request.operation == Operation::set_transmit_enabled)
        {
            mSnapshot.tx_preference = request.enabled;
            ++mSnapshot.revision;
        }
        publish(request, station::Phase::completed, station::Status::ok);
    }

    [[nodiscard]] bool slow_retirement() const noexcept { return mBehavior == Behavior::slow_retirement; }

    station::StationLocation mLocation;
    Behavior mBehavior{Behavior::normal};
    std::size_t mSteps{};
    LocalStationServices mServices{};
    bool mHosted{};
    std::size_t mDetachSteps{};
    station::DeviceId mDevice{};
    station::LifecyclePhase mPhase{station::LifecyclePhase::connecting};
    station::StationDisposition mDisposition{station::StationDisposition::attached};
    station::Binding mBinding{1U};
    std::uint64_t mSession{};
    station::ResultReservations mLedger{};
    station::Snapshot mSnapshot{};
    station::SettingsRecord mActive{};
    std::array<station::StationRequest, station::ResultReservations::max_outstanding> mRequests{};
    std::size_t mRequestCount{};
    std::size_t mRequestsDone{};
    std::array<station::StationCommandResult, station::ResultReservations::max_live_results> mResults{};
    std::size_t mResultsMade{};
    std::size_t mResultsTaken{};
    std::array<station::StationEvent, retained_events> mEvents{};
    std::uint64_t mEventNext{1U};
};

} // namespace

modem_app::terminal::Module* make_station_fixture(std::string_view location, const modem_app::terminal::LocalStationServices* services) noexcept
{
    if (location == "local-host" || location == "local-host-start-fails" || location == "local-host-slow")
    {
        // A hosted local station is refused without the services it needs.
        if (services == nullptr || services->core == nullptr)
        {
            return nullptr;
        }
        const auto behavior = location == "local-host-start-fails" ? Behavior::start_fails : (location == "local-host-slow" ? Behavior::slow_retirement : Behavior::normal);
        return new (std::nothrow) StationFixture{station::StationLocation::local, services, behavior};
    }
    if (location != "local" && location != "remote")
    {
        return nullptr;
    }
    return new (std::nothrow) StationFixture{location == "remote" ? station::StationLocation::remote : station::StationLocation::local};
}

} // namespace modem_test
