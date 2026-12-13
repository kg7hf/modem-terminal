/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/control_service.hpp"

#include "identity.hpp"
#include "shared/ale/control_owner.hpp"

#include <algorithm>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <new>
#include <utility>

namespace modem_app
{
namespace
{

struct Work
{
    AleControlTicket ticket;
    AleControlCommand command;
};

struct Slot
{
    std::optional<Work> queued{};
    std::optional<AleControlResult> result{};
    bool reserved{};

    [[nodiscard]] std::optional<Work> take_work() noexcept { return std::exchange(queued, std::nullopt); }
    [[nodiscard]] std::optional<AleControlResult> take_result() noexcept
    {
        if (result)
        {
            reserved = false;
        }
        return std::exchange(result, std::nullopt);
    }
};

constexpr Status stale_context{StatusCode::invalid_argument, "ALE command targets an older owner, source or channel"};

bool channel_bound(AleControlAction action) noexcept
{
    switch (action)
    {
    case AleControlAction::hold_scan:
    case AleControlAction::resume_scan:
    case AleControlAction::arm_link:
    case AleControlAction::toggle_answer:
    case AleControlAction::call_link:
    case AleControlAction::call_lqa:
    case AleControlAction::terminate_link:
        return true;
    default:
        return false;
    }
}

bool replaces_context(AleControlAction action) noexcept
{
    switch (action)
    {
    case AleControlAction::restore:
    case AleControlAction::apply:
    case AleControlAction::open:
    case AleControlAction::listen:
    case AleControlAction::start_scan:
    case AleControlAction::tune_hold:
    case AleControlAction::start:
    case AleControlAction::stop:
    case AleControlAction::restart:
        return true;
    default:
        return false;
    }
}

bool matches_scope(AleControlAction action, const AleControlScope& expected, const AleControlScope& current) noexcept
{
    return expected.owner != 0U && expected.owner == current.owner && expected.revision == current.revision && expected.epoch == current.epoch &&
           (!channel_bound(action) || expected.channel_generation == current.channel_generation);
}

template <std::size_t N> bool terminated(const std::array<char, N>& text) noexcept
{
    return std::ranges::find(text, '\0') != text.end();
}

bool bounded_path(const std::filesystem::path& path) noexcept
{
    const auto& native = path.native();
    return !native.empty() && native.size() <= ale_control_path_limit && native.find(std::filesystem::path::value_type{}) == native.npos;
}

Status validate_command(AleControlCommand& command) noexcept
{
    const auto action = command.action;
    if (action > AleControlAction::restart || !terminated(command.peer) || !terminated(command.output_device) || !terminated(command.expected.origin) || !terminated(command.expected.destination) ||
        !terminated(command.recording_name))
    {
        return {StatusCode::invalid_argument, "Invalid ALE command or identity"};
    }
    if (action == AleControlAction::open || action == AleControlAction::export_replay)
    {
        if (!bounded_path(command.path) || (action == AleControlAction::open && command.recording_name.front() == '\0'))
        {
            return {StatusCode::invalid_argument, "Recording path or name is invalid or exceeds the ALE selection limit"};
        }
    }
    else
    {
        command.path.clear();
    }

    if (action == AleControlAction::apply)
    {
        return validate_ale_station_profile(command.profile);
    }
    command.profile = {};
    return Status::success();
}

} // namespace

struct AleControlService::State
{
    State(const AleReceiveClock& clock, std::filesystem::path profile_path, bool preview, AleCaptureDevice* capture, AleRadioFactory* radios, std::uint64_t id) noexcept
        : owner{clock, std::move(profile_path), preview, capture, radios}, identity{id}
    {
        published.scope = current_scope();
    }

    [[nodiscard]] AleControlScope current_scope() const noexcept
    {
        const auto received = owner.snapshot();
        return {identity, revision, {received.session.configured_session, received.profile.generation}, owner.scan().capture_tag};
    }

    void advance_context() noexcept
    {
        if (revision != std::numeric_limits<std::uint64_t>::max())
        {
            ++revision;
        }
    }

    [[nodiscard]] AleControlResult execute(const Work& work) noexcept
    {
        const auto action = work.command.action;
        AleControlResult result{work.ticket, action};
        // Admission validated the published scope. An already accepted Stop
        // still applies to this owner if a running Start just changed its epoch.
        const bool current = action == AleControlAction::stop ? work.ticket.scope.owner == identity : matches_scope(action, work.ticket.scope, current_scope());
        if (!current)
        {
            result.error = copy_ale_control_error(stale_context);
            return result;
        }

        if (replaces_context(action))
        {
            advance_context();
        }
        result.error = owner.execute(work.command);
        if (result.error.code == StatusCode::ok && (action == AleControlAction::apply || action == AleControlAction::restore))
        {
            result.profile = owner.station_profile();
        }
        return result;
    }

    void publish(std::optional<AleControlResult> result = {}) noexcept
    {
        // Observing an EOF state before the drain guarantees that final report
        // comparisons include the decoder's terminal flush.
        const auto report_state = owner.replay_state();
        bool quality_changed = false;
        for (std::size_t i = 0U; i < AleReceiveService::observation_capacity; ++i)
        {
            const auto next = owner.observation();
            if (!next)
            {
                break;
            }
            const auto& observation = next.value();
            if (observation.origin == AleObservationOrigin::decoded)
            {
                quality_changed |= quality.observe(observation);
            }

            const std::lock_guard lock{mutex};
            observations[next_observation] = observation;
            next_observation = (next_observation + 1U) % observations.size();
            if (observation_count < observations.size())
            {
                ++observation_count;
            }
            else
            {
                ++dropped;
            }
        }

        owner.update_replay_summary(report_state);
        AleControlSnapshot snapshot{
            .scope = current_scope(),
            .receive = owner.snapshot(),
            .replay = owner.replay(),
            .report_state = report_state,
            .replay_summary = owner.replay_summary(),
            .source = owner.source(),
            .live = owner.live(),
            .scan = owner.scan(),
            .link = owner.link_status(),
            .radio_owned = owner.radio_owned(),
            .stop_required = owner.stop_required(),
            .receive_level = owner.receive_level(),
            .path = owner.path(),
        };
        const std::lock_guard lock{mutex};
        published = std::move(snapshot);
        if (quality_changed)
        {
            published_quality = quality;
        }
        if (result)
        {
            auto& slot = result->action == AleControlAction::stop ? stop : ordinary;
            slot.result = std::move(result);
        }
    }

    AleControlOwner owner;
    const std::uint64_t identity;
    std::uint64_t revision{1U};
    AleQualityHistory quality{};
    mutable std::mutex mutex{};
    std::condition_variable changed{};
    bool closing{};
    bool preparing{};
    Slot ordinary{};
    Slot stop{};
    AleControlSnapshot published{};
    std::optional<AleQualityHistory> published_quality{};
    std::array<AleReceiveObservation, ale_control_observation_capacity> observations{};
    std::size_t next_observation{};
    std::size_t observation_count{};
    std::uint64_t dropped{};
};

AleControlService::AleControlService(const AleReceiveClock& clock, std::filesystem::path profile_path, bool preview, AleCaptureDevice* capture, AleRadioFactory* radios) noexcept
{
    const auto identity = terminal::detail::issue_identity();
    if (identity != 0U)
    {
        mState.reset(new (std::nothrow) State{clock, std::move(profile_path), preview, capture, radios, identity});
    }
}

AleControlService::~AleControlService() noexcept
{
    if (mState && !mState->owner.can_destroy())
    {
        ::modem::common::critical_error({StatusCode::busy, "Stop and drain ALE control before destroying its owner or injected ports"});
    }
}

bool AleControlService::available() const noexcept
{
    return static_cast<bool>(mState);
}

AleControlScope AleControlService::scope() const noexcept
{
    if (!mState)
    {
        return {};
    }
    const std::lock_guard lock{mState->mutex};
    return mState->published.scope;
}

Result<AleControlTicket> AleControlService::submit(AleControlScope expected, AleControlCommand command) noexcept
{
    if (!mState)
    {
        return Status{StatusCode::unavailable, "ALE control service is unavailable"};
    }
    const auto valid = validate_command(command);
    if (!valid.is_ok())
    {
        return valid;
    }

    const std::lock_guard lock{mState->mutex};
    if (mState->closing)
    {
        return Status{StatusCode::unavailable, "ALE control service is closing"};
    }
    if (mState->preparing)
    {
        return Status{StatusCode::busy, "Wait for ALE replay preparation"};
    }
    if (!matches_scope(command.action, expected, mState->published.scope))
    {
        return stale_context;
    }
    const bool stopping = command.action == AleControlAction::stop;
    auto& slot = stopping ? mState->stop : mState->ordinary;
    if (slot.reserved || (!stopping && (mState->stop.reserved || mState->published.stop_required)))
    {
        return Status{StatusCode::busy, "Wait for the pending ALE action or retry Stop"};
    }
    const auto request = terminal::detail::issue_identity();
    if (request == 0U)
    {
        return Status{StatusCode::unavailable, "ALE control request IDs exhausted"};
    }
    const AleControlTicket ticket{expected, request};
    slot.queued.emplace(Work{ticket, std::move(command)});
    slot.reserved = true;
    mState->changed.notify_one();
    return ticket;
}

AleControlUpdate AleControlService::collect() noexcept
{
    AleControlUpdate update;
    if (!mState)
    {
        return update;
    }
    const std::lock_guard lock{mState->mutex};
    update.snapshot = mState->published;
    update.ordinary_result = mState->ordinary.take_result();
    update.stop_result = mState->stop.take_result();
    update.quality = std::exchange(mState->published_quality, std::nullopt);
    update.observation_count = std::exchange(mState->observation_count, 0U);
    update.dropped_observations = mState->dropped;
    for (std::size_t i = 0U; i < update.observation_count; ++i)
    {
        const auto index = (mState->next_observation + mState->observations.size() - update.observation_count + i) % mState->observations.size();
        update.observations[i] = mState->observations[index];
    }
    return update;
}

Status AleControlService::prepare_replay(const std::filesystem::path& path, const AleReceiveProfileDraft& draft, AleReplayPacing pacing) noexcept
{
    if (!mState)
    {
        return {StatusCode::unavailable, "ALE control service is unavailable"};
    }
    {
        const std::lock_guard lock{mState->mutex};
        if (mState->closing)
        {
            return {StatusCode::unavailable, "ALE control service is closing"};
        }
        if (mState->preparing || mState->ordinary.reserved || mState->stop.reserved || mState->published.scope.revision != 1U)
        {
            return {StatusCode::busy, "Prepare replay before submitting ALE work"};
        }
        mState->preparing = true;
    }
    const auto result = mState->owner.prepare_replay(path, draft, pacing);
    if (result.is_ok())
    {
        mState->advance_context();
        mState->publish();
    }
    {
        const std::lock_guard lock{mState->mutex};
        mState->preparing = false;
    }
    return result;
}

void AleControlService::step() noexcept
{
    if (!mState)
    {
        return;
    }
    std::optional<Work> work;
    {
        const std::lock_guard lock{mState->mutex};
        if (mState->closing)
        {
            return;
        }
        work = mState->stop.queued ? mState->stop.take_work() : mState->ordinary.take_work();
    }

    auto result = work ? std::optional{mState->execute(*work)} : std::nullopt;
    mState->owner.update_radio();
    mState->publish(std::move(result));
}

HostSessionError AleControlService::run() noexcept
{
    if (!mState)
    {
        return copy_ale_control_error({StatusCode::unavailable, "ALE control service is unavailable"});
    }
    for (;;)
    {
        {
            std::unique_lock lock{mState->mutex};
            mState->changed.wait_for(lock, std::chrono::milliseconds{10}, [this]() noexcept { return mState->closing || mState->stop.queued.has_value() || mState->ordinary.queued.has_value(); });
            if (mState->closing)
            {
                break;
            }
        }
        step();
    }
    return shutdown();
}

void AleControlService::request_shutdown() noexcept
{
    if (mState)
    {
        const std::lock_guard lock{mState->mutex};
        mState->closing = true;
        mState->changed.notify_one();
    }
}

HostSessionError AleControlService::shutdown() noexcept
{
    if (!mState)
    {
        return {};
    }
    request_shutdown();
    {
        const std::lock_guard lock{mState->mutex};
        for (auto* slot : {&mState->stop, &mState->ordinary})
        {
            if (const auto cancelled = slot->take_work())
            {
                slot->result = AleControlResult{cancelled->ticket, cancelled->command.action, copy_ale_control_error({StatusCode::unavailable, "ALE action cancelled during shutdown"})};
            }
        }
    }
    const auto stopped = mState->owner.can_destroy() ? HostSessionError{} : mState->owner.stop_input();
    mState->advance_context();
    mState->publish();
    return stopped;
}

} // namespace modem_app
