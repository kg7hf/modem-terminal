/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "framework/plugin_supervisor.hpp"

#include <algorithm>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] constexpr std::uint32_t effective_deadline_ms(const ActivityRegistration& registration) noexcept
{
    if (registration.progress_deadline_ms != 0U)
    {
        return registration.progress_deadline_ms;
    }
    return registration.kind == ActivityKind::continuous ? supervision_default_continuous_deadline_ms
                                                         : supervision_default_request_deadline_ms;
}

[[nodiscard]] constexpr std::uint32_t effective_grace_ms(const ActivityRegistration& registration) noexcept
{
    return registration.startup_grace_ms != 0U ? registration.startup_grace_ms : supervision_default_startup_grace_ms;
}

[[nodiscard]] constexpr std::int64_t to_us(std::uint32_t milliseconds) noexcept
{
    return static_cast<std::int64_t>(milliseconds) * 1000;
}

} // namespace

bool PluginSupervisor::publish_trampoline(void* binding, const ProgressUpdate& update) noexcept
{
    const auto* bound = static_cast<const Binding*>(binding);
    if (bound == nullptr || bound->record == nullptr || !(update.identity == bound->identity))
    {
        return false;
    }
    Record& record = *bound->record;
    // The ATOMIC admission gate, read directly on the bound slot: no scan of
    // mutable control metadata. Zero (free/retired/retained) or a different
    // admitted generation refuses the stale producer atomically.
    if (record.admitted_token.load() != bound->identity.activity_index)
    {
        return false;
    }
    PublicationSlot& slot = record.slot;
    // ONE bounded CAS claims the slot. A concurrent writer, or a writer that
    // died mid-update (sequence left odd), means refusal - never a second
    // writer making the count even while both are writing, never a spin.
    std::uint64_t expected = slot.sequence.load();
    if ((expected & 1U) != 0U || !slot.sequence.compare_exchange_strong(expected, expected + 1U))
    {
        return false;
    }
    slot.position.store(update.position);
    slot.completions.store(update.completions);
    slot.acquired_monotonic_us.store(update.acquired_monotonic_us);
    slot.time_valid.store(update.time_valid ? 1U : 0U);
    slot.fault.store(static_cast<std::uint8_t>(update.fault));
    slot.queue_depth.store(update.queue_depth);
    slot.dropped.store(update.dropped);
    slot.sequence.store(expected + 2U);
    return true;
}

ModuleResult<ActivityIdentity> PluginSupervisor::register_activity(std::uint64_t module_id, SessionStamp session, std::uint64_t generation,
                                                                   const ActivityRegistration& registration, std::int64_t now_monotonic_us)
{
    const auto free_slot = std::ranges::find_if(mRecords, [](const Record& record) { return !record.occupied; });
    if (free_slot == mRecords.end())
    {
        return std::unexpected(ModuleStatus::busy); // fixed capacity: exhaustion is visible, never a silent drop
    }
    Record& record = *free_slot;
    record.reset();
    record.occupied = true;
    record.identity = {module_id, session, generation, mNextActivityIndex++};
    record.binding = {&record, record.identity};
    record.registration = registration;
    record.expected = ExpectedActivityState::disabled;
    record.expected_since_us = now_monotonic_us;
    record.health = ActivityHealth::idle;
    // Open the atomic admission gate LAST: a handle can never publish into a
    // half-initialized record.
    record.admitted_token.store(record.identity.activity_index);
    return record.identity;
}

SupervisionPublication PluginSupervisor::endpoint(ActivityIdentity identity) noexcept
{
    Record* record = find(identity);
    return record != nullptr ? SupervisionPublication{&record->binding, &PluginSupervisor::publish_trampoline} : SupervisionPublication{};
}

bool PluginSupervisor::refresh_coherent(Record& record, std::int64_t now_monotonic_us)
{
    // Bounded snapshot attempts; a publisher stopped mid-update (sequence
    // stuck odd) or racing writes simply leave the PREVIOUS coherent copy
    // and its age in force. The watchdog never hangs on a sick publisher.
    const PublicationSlot& slot = record.slot;
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const auto before = slot.sequence.load();
        if ((before & 1U) != 0U || before == record.evaluated_sequence)
        {
            if ((before & 1U) != 0U)
            {
                continue; // writer mid-update; try again, bounded
            }
            return false; // nothing new since the last evaluation
        }
        ProgressUpdate copy;
        copy.identity = record.identity;
        copy.position = slot.position.load();
        copy.completions = slot.completions.load();
        copy.acquired_monotonic_us = slot.acquired_monotonic_us.load();
        copy.time_valid = slot.time_valid.load() != 0U;
        copy.fault = static_cast<ModuleStatus>(slot.fault.load());
        copy.queue_depth = slot.queue_depth.load();
        copy.dropped = slot.dropped.load();
        const auto after = slot.sequence.load();
        if (before == after)
        {
            // Monotonic ADVANCE only: a regressed count within one identity
            // is rejected whole (the cached coherent copy stays), and an
            // alternating or repeated counter never renews the deadline.
            if (record.ever_published && (copy.position < record.coherent.position || copy.completions < record.coherent.completions))
            {
                record.evaluated_sequence = after;
                return false;
            }
            // A first publication of zeros is a status report, not work:
            // only a strictly advancing count is progress.
            const bool position_changed = copy.position > record.coherent.position || copy.completions > record.coherent.completions;
            record.coherent = copy;
            record.evaluated_sequence = after;
            record.last_publish_us = now_monotonic_us;
            if (position_changed && copy.time_valid)
            {
                // Only ADVANCING work with a PROVEN acquisition time renews
                // the deadline - a repeated count ages exactly like silence,
                // and a timestamp-less report may update counters and faults
                // but never advances last_change at all: nothing the reader
                // could infer (not even its own previous poll) bounds when a
                // slot stuck mid-update actually did that work. Real Audio
                // always supplies a valid time.
                record.last_change_us = std::min(copy.acquired_monotonic_us, now_monotonic_us);
            }
            record.ever_published = true;
            return true;
        }
    }
    return false;
}

ActivityHealth PluginSupervisor::classify(const Record& record, std::int64_t now_monotonic_us) const
{
    if (record.retained_after_failed_retire)
    {
        return ActivityHealth::needs_attention;
    }
    switch (record.expected)
    {
    case ExpectedActivityState::disabled:
    case ExpectedActivityState::stopped:
    case ExpectedActivityState::idle:
        // Enabled-without-admitted-work has no deadline: silence, empty
        // polls, paused input and an idle output are states, not faults.
        return ActivityHealth::idle;
    case ExpectedActivityState::starting:
    {
        // Before the first REAL advance, the startup grace applies; after
        // it, progress ages like active work. An initial zero status report
        // never keeps starting healthy forever.
        const bool advanced = record.last_change_us > record.expected_since_us;
        if (!advanced)
        {
            const auto grace_us = to_us(effective_grace_ms(record.registration));
            return (now_monotonic_us - record.expected_since_us) <= grace_us ? ActivityHealth::healthy : ActivityHealth::stalled;
        }
        break; // advanced: fall through to the active-style deadline
    }
    case ExpectedActivityState::draining:
        // A drain is an ADMITTED bounded operation, never unconditional
        // idleness: it ages under the request deadline below.
        break;
    case ExpectedActivityState::active:
        break;
    }
    // Active: the framework expects advancing work. The deadline is keyed to
    // the last CHANGE (or activation when nothing arrived yet).
    const auto deadline_ms = record.request_deadline_ms != 0U ? record.request_deadline_ms : effective_deadline_ms(record.registration);
    const auto reference = std::max(record.last_change_us, record.expected_since_us);
    if (now_monotonic_us - reference > to_us(deadline_ms))
    {
        return ActivityHealth::stalled;
    }
    if (record.ever_published && record.coherent.fault == ModuleStatus::unavailable)
    {
        // A reported wait is visible, but it cannot silently disable the
        // framework-owned deadline above.
        return ActivityHealth::waiting_on_dependency;
    }
    if (record.ever_published && (record.coherent.fault != ModuleStatus::ok || record.coherent.dropped != 0U))
    {
        return ActivityHealth::degraded;
    }
    return ActivityHealth::healthy;
}

void PluginSupervisor::note_transition(Record& record, ActivityHealth to, std::int64_t now_monotonic_us)
{
    if (record.health == to)
    {
        return; // transitions only, never per-poll records
    }
    SupervisionTransition transition;
    transition.sequence = ++mTransitionSequence;
    transition.monotonic_us = now_monotonic_us;
    transition.identity = record.identity;
    transition.name = record.registration.name;
    transition.from = record.health;
    transition.to = to;
    transition.fault = record.ever_published ? record.coherent.fault : ModuleStatus::ok;
    mJournal[mJournalNext] = transition;
    mJournalNext = (mJournalNext + 1U) % mJournal.size();
    mJournalCount = std::min(mJournalCount + 1U, mJournal.size());
    if (to == ActivityHealth::stalled)
    {
        ++record.missed_deadlines;
    }
    record.health = to;
}

ModuleStatus PluginSupervisor::set_expected(ActivityIdentity identity, ExpectedActivityState state, std::int64_t now_monotonic_us,
                                            std::uint32_t request_deadline_ms)
{
    Record* record = find(identity);
    if (record == nullptr)
    {
        return ModuleStatus::stale; // an old generation cannot steer newer intent
    }
    if (record->expected != state)
    {
        // Only a real state CHANGE moves the reference time: an adapter
        // re-asserting the same state every tick cannot hide a stall. The
        // request deadline is LATCHED verbatim on the transition - zero
        // restores the registered/default deadline, so a previous long
        // override never leaks into a later operation.
        record->expected = state;
        record->expected_since_us = now_monotonic_us;
        record->request_deadline_ms = request_deadline_ms;
    }
    else if (request_deadline_ms != 0U)
    {
        record->request_deadline_ms = request_deadline_ms;
    }
    return ModuleStatus::ok;
}

void PluginSupervisor::evaluate(std::int64_t now_monotonic_us)
{
    for (Record& record : mRecords)
    {
        if (!record.occupied)
        {
            continue;
        }
        static_cast<void>(refresh_coherent(record, now_monotonic_us));
        note_transition(record, classify(record, now_monotonic_us), now_monotonic_us);
    }
}

std::vector<HealthSnapshot> PluginSupervisor::snapshots(std::int64_t now_monotonic_us) const
{
    std::vector<HealthSnapshot> out;
    for (const Record& record : mRecords)
    {
        if (!record.occupied)
        {
            continue;
        }
        HealthSnapshot snapshot;
        snapshot.identity = record.identity;
        snapshot.name = record.registration.name;
        snapshot.health = record.health;
        snapshot.expected = record.expected;
        snapshot.ever_published = record.ever_published;
        snapshot.last_position = record.coherent.position;
        snapshot.last_completions = record.coherent.completions;
        snapshot.last_change_monotonic_us = record.last_change_us;
        // The age of meaningful WORK (since the last advance, or activation
        // when none arrived) - never the age of a healthy heartbeat that
        // keeps republishing an unchanged counter.
        snapshot.age_us = now_monotonic_us - std::max(record.last_change_us, record.expected_since_us);
        snapshot.last_fault = record.ever_published ? record.coherent.fault : ModuleStatus::ok;
        snapshot.dropped = record.coherent.dropped;
        snapshot.missed_deadlines = record.missed_deadlines;
        snapshot.retained_after_failed_retire = record.retained_after_failed_retire;
        out.push_back(snapshot);
    }
    return out;
}

std::vector<SupervisionTransition> PluginSupervisor::journal() const
{
    std::vector<SupervisionTransition> out;
    out.reserve(mJournalCount);
    const std::size_t start = (mJournalNext + mJournal.size() - mJournalCount) % mJournal.size();
    for (std::size_t offset = 0U; offset < mJournalCount; ++offset)
    {
        out.push_back(mJournal[(start + offset) % mJournal.size()]);
    }
    return out;
}

ModuleStatus PluginSupervisor::retire(ActivityIdentity identity, bool producer_quiescent, std::int64_t now_monotonic_us)
{
    Record* record = find(identity);
    if (record == nullptr)
    {
        return ModuleStatus::stale;
    }
    if (!producer_quiescent)
    {
        // Close the atomic gate first (publishes refuse from here on), then
        // retain the storage: failed cleanup never frees live memory, it
        // becomes a visible condition.
        record->admitted_token.store(0U);
        record->retained_after_failed_retire = true;
        note_transition(*record, ActivityHealth::needs_attention, now_monotonic_us);
        return ModuleStatus::busy;
    }
    note_transition(*record, ActivityHealth::idle, now_monotonic_us);
    record->reset();
    return ModuleStatus::ok;
}

void PluginSupervisor::Record::reset() noexcept
{
    admitted_token.store(0U); // the gate closes before anything else changes
    occupied = false;
    retained_after_failed_retire = false;
    binding = {};
    identity = {};
    registration = {};
    expected = ExpectedActivityState::disabled;
    expected_since_us = 0;
    request_deadline_ms = 0U;
    slot.sequence.store(0U);
    slot.position.store(0U);
    slot.completions.store(0U);
    slot.acquired_monotonic_us.store(0);
    slot.time_valid.store(0U);
    slot.fault.store(0U);
    slot.queue_depth.store(0U);
    slot.dropped.store(0U);
    coherent = {};
    ever_published = false;
    last_publish_us = 0;
    last_change_us = 0;
    evaluated_sequence = 0U;
    health = ActivityHealth::unsupervised;
    missed_deadlines = 0U;
}

PluginSupervisor::Record* PluginSupervisor::find(ActivityIdentity identity) noexcept
{
    const auto found = std::ranges::find_if(mRecords, [&](const Record& record) { return record.occupied && record.identity == identity; });
    return found == mRecords.end() ? nullptr : &*found;
}

const PluginSupervisor::Record* PluginSupervisor::find(ActivityIdentity identity) const noexcept
{
    const auto found = std::ranges::find_if(mRecords, [&](const Record& record) { return record.occupied && record.identity == identity; });
    return found == mRecords.end() ? nullptr : &*found;
}

} // namespace modem_app::terminal
