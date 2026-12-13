/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/host/host_session.hpp"

#include <limits>

#include "modem/common/status.hpp"

namespace modem_app
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

static constexpr std::size_t ordinary_event_limit = HostSessionModel::event_capacity - 3U;

static HostSessionError copy_session_error(Status status) noexcept
{
    HostSessionError error{};
    error.code = status.code;
    const char* text = status.message != nullptr ? status.message : "unspecified";

    for (std::size_t i = 0U; i + 1U < error.message.size() && text[i] != '\0'; ++i)
    {
        error.message[i] = text[i];
    }

    return error;
}

static std::size_t session_family_index(std::span<const HostModuleDescriptor> catalog, std::string_view family_id) noexcept
{
    for (std::size_t i = 0U; i < catalog.size(); ++i)
    {
        if (catalog[i].family_id == family_id)
        {
            return i;
        }
    }

    return catalog.size();
}

static std::size_t session_mode_index(const HostModuleDescriptor& family, std::string_view mode_id) noexcept
{
    for (std::size_t i = 0U; i < family.modes.size(); ++i)
    {
        if (family.modes[i].mode_id == mode_id)
        {
            return i;
        }
    }

    return family.modes.size();
}

Status HostSessionModel::select_family(std::string_view family_id) noexcept
{
    const auto family = session_family_index(mCatalog, family_id);

    if (family == mCatalog.size())
    {
        return {StatusCode::invalid_argument, "Unknown family ID"};
    }

    mSelectedFamily = family;
    return Status::success();
}

Result<HostSessionId> HostSessionModel::configure(std::string_view family_id, std::string_view mode_id) noexcept
{
    if (mResourcesRetained || mOutstanding != 0U || mPhase == HostSessionPhase::starting || mStopRequested)
    {
        return Status{StatusCode::busy, "Drain and stop before configuring"};
    }

    const auto family = session_family_index(mCatalog, family_id);

    if (family == mCatalog.size())
    {
        return Status{StatusCode::invalid_argument, "Unknown family ID"};
    }

    const auto& descriptor = mCatalog[family];

    if (descriptor.availability != HostModuleAvailability::built_in)
    {
        return Status{StatusCode::unavailable, "Family is not integrated"};
    }

    const auto mode = session_mode_index(descriptor, mode_id);

    if (mode == descriptor.modes.size())
    {
        return Status{StatusCode::invalid_argument, "Unknown family mode ID"};
    }

    if (mSession == std::numeric_limits<HostSessionId>::max())
    {
        return Status{StatusCode::unavailable, "Session IDs exhausted"};
    }

    ++mSession;
    mLastRequest = 0U;
    mConfiguredFamily = family;
    mConfiguredMode = mode;
    mActiveFamily = mCatalog.size();
    mPhase = HostSessionPhase::configured;
    mLastError = {};
    mFaultLatched = false;
    return mSession;
}

bool HostSessionModel::event_space(std::size_t required, std::size_t limit) const noexcept
{
    return mEventCount + mReservations + required <= limit;
}

void HostSessionModel::push_event(const HostSessionEvent& event) noexcept
{
    mEvents[(mEventHead + mEventCount) % event_capacity] = event;
    ++mEventCount;
}

Result<HostRequestToken> HostSessionModel::admit(HostSessionId session, HostRequestId request, HostSessionOperation operation, std::size_t mode) noexcept
{
    if (session == 0U || session != mSession)
    {
        return Status{StatusCode::invalid_argument, "Stale or missing session ID"};
    }

    if (request == 0U || request <= mLastRequest)
    {
        return Status{StatusCode::invalid_argument, "Request ID must be nonzero and strictly increasing"};
    }

    const bool stop = operation == HostSessionOperation::stop;

    if (!stop && request == std::numeric_limits<HostRequestId>::max())
    {
        return Status{StatusCode::unavailable, "Final request ID is reserved for Stop"};
    }

    const auto command_limit = stop ? command_capacity : command_capacity - 1U;
    // Ordinary work leaves two stop-event credits and one first-fault credit.
    const auto event_limit = stop ? event_capacity - (mFaultLatched ? 0U : 1U) : ordinary_event_limit;

    if (mOutstanding >= command_limit || !event_space(2U, event_limit))
    {
        return Status{StatusCode::busy, "Command or completion-event capacity exhausted"};
    }

    std::size_t slot = 0U;

    while (slot < mPending.size() && mPending[slot].occupied)
    {
        ++slot;
    }

    if (slot == no_slot)
    {
        return Status{StatusCode::internal_error, "No command slot available"};
    }

    const HostRequestToken token{session, request};
    mPending[slot] = Pending{token, operation, mode, 0U, 0U, true, false, false, stop};
    ++mOutstanding;
    ++mReservations;
    mLastRequest = request;
    push_event(HostSessionEvent{token, operation, HostSessionEventKind::admitted});
    return token;
}

Result<HostRequestToken> HostSessionModel::request_start(HostSessionId session, HostRequestId request) noexcept
{
    if (mPhase != HostSessionPhase::configured || mOutstanding != 0U || mResourcesRetained)
    {
        return Status{StatusCode::unavailable, "Configure a fresh stopped session before start"};
    }

    const auto result = admit(session, request, HostSessionOperation::start, mConfiguredMode);

    if (result)
    {
        mPhase = HostSessionPhase::starting;
    }

    return result;
}

Result<HostRequestToken> HostSessionModel::request_mode(HostSessionId session, HostRequestId request, std::string_view family_id, std::string_view mode_id) noexcept
{
    if (mPhase != HostSessionPhase::active || mActiveFamily == mCatalog.size())
    {
        return Status{StatusCode::unavailable, "Session is not accepting mode requests"};
    }

    const auto& descriptor = mCatalog[mActiveFamily];

    if (family_id != descriptor.family_id)
    {
        return Status{StatusCode::invalid_argument, "Family ID does not identify the active session"};
    }

    const auto mode = session_mode_index(descriptor, mode_id);

    if (mode == descriptor.modes.size())
    {
        return Status{StatusCode::invalid_argument, "Unknown active-family mode ID"};
    }

    return admit(session, request, HostSessionOperation::set_mode, mode);
}

Result<HostRequestToken> HostSessionModel::request_command(HostSessionId session, HostRequestId request) noexcept
{
    if (mPhase != HostSessionPhase::active)
    {
        return Status{StatusCode::unavailable, "Session is not accepting commands"};
    }

    return admit(session, request, HostSessionOperation::command, mActiveMode);
}

bool HostSessionModel::request_pending(HostRequestToken token) const noexcept
{
    return find_pending(token) != no_slot;
}

bool HostSessionModel::can_cancel(HostRequestToken token) const noexcept
{
    const auto slot = find_pending(token);
    return slot != no_slot && !mPending[slot].committed;
}

Status HostSessionModel::observe_mode(HostSessionId session, std::string_view mode_id) noexcept
{
    if (session != mSession || mPhase != HostSessionPhase::active || mActiveFamily == mCatalog.size())
    {
        return {StatusCode::unavailable, "Mode observation requires the active session"};
    }

    const auto& family = mCatalog[mActiveFamily];
    const auto mode = session_mode_index(family, mode_id);

    if (mode == family.modes.size())
    {
        return {StatusCode::invalid_argument, "Observed mode is not in the active family"};
    }

    if (mode == mActiveMode)
    {
        return Status::success();
    }

    if (!event_space(1U, ordinary_event_limit))
    {
        return {StatusCode::busy, "Mode-observation event capacity exhausted"};
    }

    mActiveMode = mode;
    push_event(HostSessionEvent{{mSession, 0U}, HostSessionOperation::set_mode, HostSessionEventKind::state_changed});
    return Status::success();
}

Status HostSessionModel::report_stop_failure(HostRequestToken token, Status failure) noexcept
{
    const auto slot = find_pending(token);

    if (slot == no_slot || slot != mExecuting || mPending[slot].operation != HostSessionOperation::stop || failure.is_ok())
    {
        return {StatusCode::invalid_argument, "Stop failure requires the executing Stop and an error"};
    }

    if (!event_space(1U, event_capacity))
    {
        return {StatusCode::busy, "Drain events before reporting the Stop retry"};
    }

    mLastError = copy_session_error(failure);
    mFaultLatched = true;
    mPhase = HostSessionPhase::faulted;
    mPending[slot].retry_required = true;
    mPending[slot].dispatched = false;
    mExecuting = no_slot;
    push_event(HostSessionEvent{token, HostSessionOperation::stop, HostSessionEventKind::retry_required, mLastError});
    return Status::success();
}

Status HostSessionModel::retry_stop(HostRequestToken token) noexcept
{
    const auto slot = find_pending(token);

    if (slot == no_slot || !mPending[slot].retry_required || mPending[slot].operation != HostSessionOperation::stop)
    {
        return {StatusCode::invalid_argument, "No failed Stop with this correlation ID"};
    }

    if (!event_space(1U, event_capacity))
    {
        return {StatusCode::busy, "Drain events before retrying Stop"};
    }

    mPending[slot].retry_required = false;
    mPhase = HostSessionPhase::stopping;
    push_event(HostSessionEvent{token, HostSessionOperation::stop, HostSessionEventKind::retrying});
    return Status::success();
}

void HostSessionModel::cancel_uncommitted() noexcept
{
    for (auto& pending : mPending)
    {
        if (pending.occupied && !pending.committed && pending.operation != HostSessionOperation::stop)
        {
            pending.cancel_requested = true;
        }
    }
}

Result<HostRequestToken> HostSessionModel::request_stop(HostSessionId session, HostRequestId request) noexcept
{
    if (mStopRequested || (!mResourcesRetained && mOutstanding == 0U))
    {
        return Status{StatusCode::unavailable, "No live work to stop, or stop is already pending"};
    }

    const auto result = admit(session, request, HostSessionOperation::stop, mConfiguredMode);

    if (result)
    {
        mStopRequested = true;
        mPhase = HostSessionPhase::stopping;
        cancel_uncommitted();
    }

    return result;
}

std::size_t HostSessionModel::find_pending(HostRequestToken token) const noexcept
{
    if (token.session == 0U || token.session != mSession || token.request == 0U)
    {
        return no_slot;
    }

    for (std::size_t i = 0U; i < mPending.size(); ++i)
    {
        if (mPending[i].occupied && mPending[i].token == token)
        {
            return i;
        }
    }

    return no_slot;
}

Status HostSessionModel::request_cancel(HostRequestToken token) noexcept
{
    const auto slot = find_pending(token);

    if (slot == no_slot)
    {
        return {StatusCode::invalid_argument, "Unknown, stale, or retired request"};
    }

    auto& pending = mPending[slot];

    if (pending.committed)
    {
        return {StatusCode::unavailable, "Stop and committed operations are not cancellable"};
    }

    pending.cancel_requested = true;
    return Status::success();
}

bool HostSessionModel::cancellation_requested(HostRequestToken token) const noexcept
{
    const auto slot = find_pending(token);
    return slot != no_slot && mPending[slot].cancel_requested;
}

Result<HostSessionWork> HostSessionModel::take_work() noexcept
{
    if (mExecuting != no_slot)
    {
        return Status{StatusCode::busy, "Backend still owns the executing operation"};
    }

    // Scan is bounded by command_capacity, including retirement of cancelled
    // queued requests. No backend call, wait, or lock occurs in this loop.
    for (std::size_t attempt = 0U; attempt < command_capacity; ++attempt)
    {
        std::size_t next = no_slot;

        for (std::size_t i = 0U; i < mPending.size(); ++i)
        {
            if (mPending[i].occupied && (next == no_slot || mPending[i].token.request < mPending[next].token.request))
            {
                next = i;
            }
        }

        if (next == no_slot)
        {
            break;
        }

        auto& pending = mPending[next];

        if (pending.retry_required)
        {
            return Status{StatusCode::unavailable, "Stop is awaiting explicit retry"};
        }

        if (pending.cancel_requested)
        {
            finish(next, HostSessionEventKind::cancelled, Status::success());
            continue;
        }

        pending.dispatched = true;
        mExecuting = next;

        if (pending.operation == HostSessionOperation::start)
        {
            mResourcesRetained = true;
        }

        const auto& family = mCatalog[mConfiguredFamily];
        return HostSessionWork{pending.token, pending.operation, family.family_id, family.modes[pending.mode].mode_id};
    }

    return Status{StatusCode::unavailable, "No queued work"};
}

Status HostSessionModel::report_progress(HostRequestToken token, std::uint64_t completed, std::uint64_t total) noexcept
{
    const auto slot = find_pending(token);

    if (slot == no_slot || slot != mExecuting)
    {
        return {StatusCode::invalid_argument, "Progress requires the executing request"};
    }

    auto& pending = mPending[slot];

    if (total == 0U || completed > total || completed < pending.completed || (pending.total != 0U && total != pending.total))
    {
        return {StatusCode::invalid_argument, "Progress must be monotonic within a fixed nonzero total"};
    }

    if (!event_space(1U, ordinary_event_limit))
    {
        return {StatusCode::busy, "Progress-event capacity exhausted"};
    }

    pending.completed = completed;
    pending.total = total;
    push_event(HostSessionEvent{token, pending.operation, HostSessionEventKind::progress, {}, completed, total});
    return Status::success();
}

Status HostSessionModel::mark_committed(HostRequestToken token) noexcept
{
    const auto slot = find_pending(token);

    if (slot == no_slot || slot != mExecuting)
    {
        return {StatusCode::invalid_argument, "Commit requires the executing request"};
    }

    auto& pending = mPending[slot];

    if (pending.committed)
    {
        return Status::success();
    }

    if (pending.cancel_requested)
    {
        return {StatusCode::busy, "Cancellation was requested before commit"};
    }

    if (!event_space(1U, ordinary_event_limit))
    {
        return {StatusCode::busy, "Commit-event capacity exhausted"};
    }

    pending.committed = true;
    push_event(HostSessionEvent{token, pending.operation, HostSessionEventKind::committed});
    return Status::success();
}

void HostSessionModel::finish(std::size_t slot, HostSessionEventKind outcome, Status status, bool retained_after_failed_start) noexcept
{
    const auto pending = mPending[slot];
    const bool success = outcome == HostSessionEventKind::completed;

    if (outcome == HostSessionEventKind::failed)
    {
        mLastError = copy_session_error(status);
    }

    switch (pending.operation)
    {
    case HostSessionOperation::start:
        mResourcesRetained = success || retained_after_failed_start;
        mActiveFamily = success ? mConfiguredFamily : mCatalog.size();

        if (success)
        {
            mActiveMode = pending.mode;
        }

        if (outcome == HostSessionEventKind::failed)
        {
            mFaultLatched = true;
        }

        mPhase = mStopRequested ? HostSessionPhase::stopping : mFaultLatched ? HostSessionPhase::faulted : success ? HostSessionPhase::active : HostSessionPhase::stopped;
        break;

    case HostSessionOperation::set_mode:
        if (success)
        {
            mActiveMode = pending.mode;
        }

        break;

    case HostSessionOperation::stop:
        mStopRequested = false;

        if (success)
        {
            mResourcesRetained = false;
            mActiveFamily = mCatalog.size();
            mPhase = HostSessionPhase::stopped;
            mFaultLatched = false;
            mLastError = {};
        }
        else
        {
            // Failed stop cannot prove that backend ownership was returned.
            mResourcesRetained = true;
            mFaultLatched = true;
            mPhase = HostSessionPhase::faulted;
        }

        break;

    case HostSessionOperation::command:
    case HostSessionOperation::none:
        break;
    }

    // Every admitted request already owns this terminal-event credit.
    --mReservations;
    push_event(HostSessionEvent{pending.token, pending.operation, outcome, copy_session_error(status), pending.completed, pending.total});
    mPending[slot] = {};
    --mOutstanding;

    if (mExecuting == slot)
    {
        mExecuting = no_slot;
    }
}

Status HostSessionModel::complete(HostRequestToken token, HostSessionEventKind outcome, Status status, bool retained_after_failed_start) noexcept
{
    const auto slot = find_pending(token);

    if (slot == no_slot || slot != mExecuting || !mPending[slot].dispatched)
    {
        return {StatusCode::invalid_argument, "Completion requires the outstanding backend operation"};
    }

    if (outcome != HostSessionEventKind::completed && outcome != HostSessionEventKind::cancelled && outcome != HostSessionEventKind::failed)
    {
        return {StatusCode::invalid_argument, "Outcome is not terminal"};
    }

    if ((outcome == HostSessionEventKind::failed) == status.is_ok())
    {
        return {StatusCode::invalid_argument, "Terminal outcome and status disagree"};
    }

    if (outcome == HostSessionEventKind::cancelled && (!mPending[slot].cancel_requested || mPending[slot].committed))
    {
        return {StatusCode::invalid_argument, "Cancellation was not requested or is too late"};
    }

    if (mPending[slot].operation == HostSessionOperation::stop && outcome != HostSessionEventKind::completed)
    {
        return {StatusCode::invalid_argument, "A failed Stop remains outstanding; use report_stop_failure"};
    }

    if (retained_after_failed_start && (mPending[slot].operation != HostSessionOperation::start || outcome != HostSessionEventKind::failed))
    {
        return {StatusCode::invalid_argument, "Retained-start ownership requires a failed Start"};
    }

    // Completion may win a cooperative cancellation race. Only the backend can
    // attest whether its actual effect completed or was safely cancelled.
    finish(slot, outcome, status, retained_after_failed_start);
    return Status::success();
}

Status HostSessionModel::report_fault(HostSessionId session, Status failure) noexcept
{
    if (session == 0U || session != mSession || failure.is_ok() || (!mResourcesRetained && mOutstanding == 0U))
    {
        return {StatusCode::invalid_argument, "Fault requires the current live session and an error"};
    }

    if (mFaultLatched)
    {
        return Status::success();
    }

    if (!event_space(1U, event_capacity))
    {
        return {StatusCode::busy, "Fault-event capacity exhausted"};
    }

    mFaultLatched = true;
    mLastError = copy_session_error(failure);
    mPhase = mStopRequested ? HostSessionPhase::stopping : HostSessionPhase::faulted;
    cancel_uncommitted();
    push_event(HostSessionEvent{{mSession, 0U}, HostSessionOperation::none, HostSessionEventKind::faulted, mLastError});
    return Status::success();
}

Result<HostSessionEvent> HostSessionModel::poll_event() noexcept
{
    if (mEventCount == 0U)
    {
        return Status{StatusCode::unavailable, "No queued event"};
    }

    const auto event = mEvents[mEventHead];
    mEventHead = (mEventHead + 1U) % event_capacity;
    --mEventCount;
    return event;
}

HostSessionSnapshot HostSessionModel::snapshot() const noexcept
{
    HostSessionSnapshot result{};
    result.phase = mPhase;
    result.configured_session = mSession;
    if (!mCatalog.empty())
    {
        result.selected_family = mCatalog[mSelectedFamily].family_id;
    }

    if (mConfiguredFamily != mCatalog.size())
    {
        const auto& family = mCatalog[mConfiguredFamily];
        result.configured_family = family.family_id;
        result.configured_mode = family.modes[mConfiguredMode].mode_id;
    }

    if (mActiveFamily != mCatalog.size())
    {
        result.active_session = mSession;
        result.active_family = mCatalog[mActiveFamily].family_id;
        result.active_mode = mCatalog[mActiveFamily].modes[mActiveMode].mode_id;
    }

    if (mExecuting != no_slot)
    {
        const auto& pending = mPending[mExecuting];
        result.executing = pending.token;
        result.cancellation_requested = pending.cancel_requested;
        result.committed = pending.committed;
    }

    for (const auto& pending : mPending)
    {
        if (pending.occupied && pending.operation == HostSessionOperation::stop)
        {
            result.stop_request = pending.token;
            result.stop_retry_required = pending.retry_required;
            break;
        }
    }

    result.last_error = mLastError;
    result.outstanding_commands = mOutstanding;
    result.queued_events = mEventCount;
    result.resources_retained = mResourcesRetained;
    return result;
}

bool HostSessionModel::can_destroy() const noexcept
{
    return mOutstanding == 0U && !mResourcesRetained;
}

} // namespace modem_app
