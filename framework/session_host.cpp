/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "session_host.hpp"

#include "identity.hpp"

#include <algorithm>
#include <limits>
#include <span>

namespace modem_app::terminal
{
namespace
{

constexpr std::uint32_t observer_bit(std::size_t index) noexcept
{
    return 2U << index;
}

} // namespace

ActionAvailability SessionHost::action(CommandKind kind) const noexcept
{
    const auto phase = mSnapshot.phase;
    switch (kind)
    {
    case CommandKind::start:
        return {kind, phase == Phase::configured ? ModuleStatus::ok : ModuleStatus::unavailable};
    case CommandKind::tune:
        return {kind, phase == Phase::active ? ModuleStatus::ok : ModuleStatus::unavailable};
    case CommandKind::stop:
        return {kind, phase == Phase::idle || phase == Phase::stopped || mPending[stop_slot].work.token.request != 0U ? ModuleStatus::unavailable : ModuleStatus::ok};
    }
    return {kind, ModuleStatus::unsupported};
}

ModuleResult<SessionStamp> SessionHost::configure() noexcept
{
    if ((mSnapshot.phase != Phase::idle && mSnapshot.phase != Phase::stopped) || mDeliveries[stop_completion].recipients != 0U)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    const auto session = detail::issue_identity();
    if (session == 0U || mSnapshot.session.generation == std::numeric_limits<std::uint64_t>::max())
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    mSnapshot.session = {session, mSnapshot.session.generation + 1U};
    mSnapshot.phase = Phase::configured;
    mSnapshot.fault = ModuleStatus::ok;
    mLastRequest = 0U;
    publish();
    return mSnapshot.session;
}

ModuleResult<RequestToken> SessionHost::submit(SessionStamp session, std::uint64_t request, Command command) noexcept
{
    if (session.session == 0U || session != mSnapshot.session)
    {
        return std::unexpected(ModuleStatus::stale);
    }
    const bool stopping = command.kind == CommandKind::stop;
    if (request == 0U || request <= mLastRequest || (!stopping && request == std::numeric_limits<std::uint64_t>::max()))
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    if (const auto availability = action(command.kind); availability.status != ModuleStatus::ok)
    {
        return std::unexpected(availability.status);
    }
    if (command.kind == CommandKind::tune && command.frequency_hz == 0U)
    {
        return std::unexpected(ModuleStatus::invalid);
    }

    std::size_t work_slot = stop_slot;
    std::size_t delivery_slot = stop_completion;
    if (!stopping)
    {
        const auto ordinary_work = std::span{mPending}.first<command_capacity>();
        const auto ordinary_delivery = std::span{mDeliveries}.first<completion_capacity>();
        const auto work = std::ranges::find_if(ordinary_work, [](const Pending& item) { return item.work.token.request == 0U; });
        const auto delivery = std::ranges::find_if(ordinary_delivery, [](const Delivery& item) { return item.recipients == 0U; });
        if (work == ordinary_work.end() || delivery == ordinary_delivery.end())
        {
            return std::unexpected(ModuleStatus::busy);
        }
        work_slot = static_cast<std::size_t>(work - ordinary_work.begin());
        delivery_slot = static_cast<std::size_t>(delivery - ordinary_delivery.begin());
    }

    const RequestToken token{session, request};
    const Work work{token, command};
    mPending[work_slot] = {work, delivery_slot, false, stopping};
    mDeliveries[delivery_slot] = {{work}, completion_recipients(), false};
    mLastRequest = request;

    if (stopping)
    {
        mSnapshot.phase = Phase::stopping;
        cancel_uncommitted();
    }
    if (command.kind == CommandKind::start)
    {
        mSnapshot.phase = Phase::starting;
    }
    publish();
    return token;
}

std::size_t SessionHost::locate_work(RequestToken token) const noexcept
{
    if (token.request == 0U || token.session != mSnapshot.session)
    {
        return no_work;
    }
    const auto match = std::ranges::find_if(mPending, [token](const Pending& item) { return item.work.token == token; });
    return static_cast<std::size_t>(match - mPending.begin());
}

ModuleResult<Work> SessionHost::take_work() noexcept
{
    if (mExecuting != no_work)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    std::size_t next = no_work;
    for (std::size_t index = 0U; index < mPending.size(); ++index)
    {
        const auto request = mPending[index].work.token.request;
        if (request != 0U && (next == no_work || request < mPending[next].work.token.request))
        {
            next = index;
        }
    }
    if (next == no_work)
    {
        return std::unexpected(ModuleStatus::empty);
    }
    if (next == stop_slot && mSnapshot.stop_retry_required)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    mExecuting = next;
    return mPending[next].work;
}

ModuleStatus SessionHost::cancel(RequestToken token) noexcept
{
    const auto index = locate_work(token);
    if (index == no_work)
    {
        return ModuleStatus::stale;
    }
    auto& entry = mPending[index];
    if (entry.committed)
    {
        return ModuleStatus::busy;
    }
    if (index == mExecuting)
    {
        entry.cancel_requested = true;
    }
    else
    {
        finish(index, Outcome::cancelled, ModuleStatus::ok);
    }
    return ModuleStatus::ok;
}

ModuleStatus SessionHost::commit(RequestToken token) noexcept
{
    const auto index = locate_work(token);
    if (index == no_work || index != mExecuting)
    {
        return ModuleStatus::stale;
    }
    if (mPending[index].cancel_requested)
    {
        return ModuleStatus::busy;
    }
    mPending[index].committed = true;
    return ModuleStatus::ok;
}

bool SessionHost::cancellation_requested(RequestToken token) const noexcept
{
    const auto index = locate_work(token);
    return index != no_work && mPending[index].cancel_requested;
}

ModuleStatus SessionHost::complete(RequestToken token, Outcome outcome, ModuleStatus status) noexcept
{
    const auto index = locate_work(token);
    if (index == no_work || index != mExecuting)
    {
        return ModuleStatus::stale;
    }
    const bool completed = outcome == Outcome::completed;
    if (outcome > Outcome::failed || (outcome == Outcome::failed) != (status != ModuleStatus::ok) || (index == stop_slot && !completed) ||
        (outcome == Outcome::cancelled && (!mPending[index].cancel_requested || mPending[index].committed)) || (completed && mPending[index].cancel_requested))
    {
        return ModuleStatus::invalid;
    }
    finish(index, outcome, status);
    return ModuleStatus::ok;
}

ModuleStatus SessionHost::defer_stop(RequestToken token, ModuleStatus failure) noexcept
{
    if (locate_work(token) != stop_slot || mExecuting != stop_slot)
    {
        return ModuleStatus::stale;
    }
    if (failure == ModuleStatus::ok)
    {
        return ModuleStatus::invalid;
    }
    mExecuting = no_work;
    mSnapshot.fault = failure;
    mSnapshot.stop_retry_required = true;
    publish();
    return ModuleStatus::ok;
}

ModuleStatus SessionHost::retry_stop(RequestToken token) noexcept
{
    if (locate_work(token) != stop_slot)
    {
        return ModuleStatus::stale;
    }
    if (!mSnapshot.stop_retry_required)
    {
        return ModuleStatus::invalid;
    }
    mSnapshot.stop_retry_required = false;
    publish();
    return ModuleStatus::ok;
}

ModuleStatus SessionHost::report_fault(SessionStamp session, ModuleStatus fault) noexcept
{
    if (session.session == 0U || session != mSnapshot.session)
    {
        return ModuleStatus::stale;
    }
    if (fault == ModuleStatus::ok || mSnapshot.phase == Phase::stopped)
    {
        return ModuleStatus::invalid;
    }
    mSnapshot.fault = fault;
    if (mSnapshot.phase != Phase::stopping)
    {
        mSnapshot.phase = Phase::faulted;
    }
    cancel_uncommitted();
    publish();
    return ModuleStatus::ok;
}

void SessionHost::cancel_uncommitted() noexcept
{
    for (std::size_t index = 0U; index < stop_slot; ++index)
    {
        auto& item = mPending[index];
        if (item.work.token.request != 0U && !item.committed)
        {
            if (index == mExecuting)
            {
                item.cancel_requested = true;
            }
            else
            {
                finish(index, Outcome::cancelled, ModuleStatus::ok);
            }
        }
    }
}

void SessionHost::finish(std::size_t index, Outcome outcome, ModuleStatus status) noexcept
{
    auto& entry = mPending[index];
    auto& delivery = mDeliveries[entry.completion_slot];
    delivery.completion.outcome = outcome;
    delivery.completion.status = status;
    delivery.completion.sequence = next_sequence();
    delivery.terminal = true;
    if (index == mExecuting)
    {
        mExecuting = no_work;
    }

    if (index == stop_slot)
    {
        mSnapshot.phase = Phase::stopped;
        mSnapshot.stop_retry_required = false;
    }
    else if (entry.work.command.kind == CommandKind::start && mSnapshot.phase == Phase::starting)
    {
        switch (outcome)
        {
        case Outcome::completed:
            mSnapshot.phase = Phase::active;
            break;
        case Outcome::cancelled:
            mSnapshot.phase = Phase::configured;
            break;
        case Outcome::failed:
            mSnapshot.phase = Phase::faulted;
            mSnapshot.fault = status;
            break;
        }
    }
    entry = {};
    publish();
}

ModuleResult<SubscriptionId> SessionHost::subscribe(SubscriptionDelivery delivery) noexcept
{
    if (delivery > SubscriptionDelivery::required_completion)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    const auto slot = std::ranges::find_if(mSubscribers, [](const Subscriber& item) { return item.id.value == 0U; });
    if (slot == mSubscribers.end())
    {
        return std::unexpected(ModuleStatus::busy);
    }
    const SubscriptionId id{detail::issue_identity()};
    if (id.value == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    *slot = {id, delivery};
    return id;
}

std::size_t SessionHost::locate_subscription(SubscriptionId id) const noexcept
{
    if (id.value == 0U)
    {
        return mSubscribers.size();
    }
    const auto slot = std::ranges::find_if(mSubscribers, [id](const Subscriber& item) { return item.id == id; });
    return static_cast<std::size_t>(slot - mSubscribers.begin());
}

ModuleStatus SessionHost::detach(SubscriptionId subscription) noexcept
{
    const auto index = locate_subscription(subscription);
    if (index == mSubscribers.size())
    {
        return ModuleStatus::stale;
    }
    for (auto& delivery : mDeliveries)
    {
        delivery.recipients &= ~observer_bit(index);
    }
    mSubscribers[index] = {};
    return ModuleStatus::ok;
}

std::uint32_t SessionHost::completion_recipients() const noexcept
{
    std::uint32_t bits = owner_bit;
    for (std::size_t index = 0U; index < mSubscribers.size(); ++index)
    {
        if (mSubscribers[index].id.value != 0U && mSubscribers[index].delivery == SubscriptionDelivery::required_completion)
        {
            bits |= observer_bit(index);
        }
    }
    return bits;
}

ModuleResult<Completion> SessionHost::consume_completion(std::uint32_t recipient) noexcept
{
    Delivery* next = nullptr;
    for (auto& delivery : mDeliveries)
    {
        if (delivery.terminal && (delivery.recipients & recipient) != 0U && (next == nullptr || delivery.completion.sequence < next->completion.sequence))
        {
            next = &delivery;
        }
    }
    if (next == nullptr)
    {
        return std::unexpected(ModuleStatus::empty);
    }
    next->recipients &= ~recipient;
    return next->completion;
}

ModuleResult<Completion> SessionHost::poll_completion() noexcept
{
    return consume_completion(owner_bit);
}

ModuleResult<Completion> SessionHost::poll_completion(SubscriptionId subscription) noexcept
{
    const auto index = locate_subscription(subscription);
    if (index == mSubscribers.size())
    {
        return std::unexpected(ModuleStatus::stale);
    }
    if (mSubscribers[index].delivery != SubscriptionDelivery::required_completion)
    {
        return std::unexpected(ModuleStatus::unsupported);
    }
    return consume_completion(observer_bit(index));
}

std::uint64_t SessionHost::next_sequence() noexcept
{
    if (mSequence != std::numeric_limits<std::uint64_t>::max())
    {
        ++mSequence;
    }
    return mSequence;
}

void SessionHost::publish() noexcept
{
    mSnapshot.sequence = next_sequence();
    for (auto& subscriber : mSubscribers)
    {
        if (subscriber.id.value == 0U)
        {
            continue;
        }
        if (subscriber.count == observation_capacity)
        {
            // The old buffered view is invalid once a gap occurs.
            subscriber.lost = subscriber.count;
            subscriber.count = 0U;
            subscriber.head = 0U;
        }
        if (subscriber.lost != 0U)
        {
            if (subscriber.lost != std::numeric_limits<std::uint64_t>::max())
            {
                ++subscriber.lost;
            }
            continue;
        }
        subscriber.observations[(subscriber.head + subscriber.count) % observation_capacity] = mSnapshot;
        ++subscriber.count;
    }
}

ModuleResult<HostSnapshot> SessionHost::poll_observation(SubscriptionId subscription) noexcept
{
    const auto index = locate_subscription(subscription);
    if (index == mSubscribers.size())
    {
        return std::unexpected(ModuleStatus::stale);
    }
    auto& subscriber = mSubscribers[index];
    if (subscriber.lost != 0U)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    if (subscriber.count == 0U)
    {
        return std::unexpected(ModuleStatus::empty);
    }
    const auto snapshot = subscriber.observations[subscriber.head];
    subscriber.head = (subscriber.head + 1U) % observation_capacity;
    --subscriber.count;
    return snapshot;
}

ModuleResult<ObservationResync> SessionHost::resync(SubscriptionId subscription) noexcept
{
    const auto index = locate_subscription(subscription);
    if (index == mSubscribers.size())
    {
        return std::unexpected(ModuleStatus::stale);
    }
    auto& subscriber = mSubscribers[index];
    const ObservationResync result{mSnapshot, subscriber.lost};
    subscriber.count = 0U;
    subscriber.head = 0U;
    subscriber.lost = 0U;
    return result;
}

} // namespace modem_app::terminal
