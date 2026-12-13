/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/supervision.hpp"

#include <atomic>
#include <array>
#include <cstdint>
#include <vector>

namespace modem_app::terminal
{

// The framework supervisor: host-owned activity storage, deadline evaluation
// and the bounded transition journal. It NEVER calls a plugin virtual,
// diagnostic or lock - evaluation reads only this storage, so a plugin stuck
// on its own lock still gets classified. All time is caller-supplied
// MONOTONIC microseconds: wall clock, midnight and DST are inert here.
// Registration, expectation, evaluation and retirement belong to ONE
// serialized control owner; publish() alone is safe from producer threads.
class PluginSupervisor
{
public:
    // Admits one activity for a module/session/generation. Capacity is fixed
    // (supervision_activity_capacity); exhaustion is busy, never a silent
    // drop. Anything never registered stays Unsupervised - the framework
    // does not invent deadlines for code that did not describe its work.
    [[nodiscard]] ModuleResult<ActivityIdentity> register_activity(std::uint64_t module_id, SessionStamp session, std::uint64_t generation,
                                                                   const ActivityRegistration& registration, std::int64_t now_monotonic_us);

    // The borrowed public handle (include/terminal/supervision.hpp) bound
    // host-side to this activity's identity and generation: an opaque
    // context plus a noexcept trampoline into publish_update. The binding's
    // lifetime is the registered record's; retire() only clears it after
    // confirmed producer quiescence, so no live producer holds a dangling
    // handle, and a stale handle's mismatched identity is answered false.
    [[nodiscard]] SupervisionPublication endpoint(ActivityIdentity identity) noexcept;

    // Sets the framework-owned intent the health is judged against. For a
    // request-driven activity entering active, request_deadline_ms bounds
    // the admitted operation (0 = the registered/default deadline).
    [[nodiscard]] ModuleStatus set_expected(ActivityIdentity identity, ExpectedActivityState state, std::int64_t now_monotonic_us,
                                            std::uint32_t request_deadline_ms = 0U);

    // One classification pass. Reads host storage only; preserves the last
    // coherent report when a publisher stopped mid-update (bounded retries,
    // never a spin), and a repeated position does NOT renew any deadline.
    void evaluate(std::int64_t now_monotonic_us);

    // Copied views for UI/journal consumers; nothing references live state.
    [[nodiscard]] std::vector<HealthSnapshot> snapshots(std::int64_t now_monotonic_us) const;
    [[nodiscard]] std::vector<SupervisionTransition> journal() const;

    // Retirement requires confirmed producer quiescence: storage is retained
    // while any producer may still publish, and a failed cleanup keeps the
    // record visible as needs_attention instead of freeing live memory.
    [[nodiscard]] ModuleStatus retire(ActivityIdentity identity, bool producer_quiescent, std::int64_t now_monotonic_us);

private:
    // The publication slot every producer thread writes: EVERY concurrently
    // accessed field is an atomic (no plain-struct seqlock), and the odd/even
    // sequence makes a snapshot coherent. A publisher that dies mid-update
    // leaves the sequence odd; the reader then keeps its previous coherent
    // copy instead of ever accepting torn fields or spinning.
    struct PublicationSlot
    {
        // seq_cst throughout for simple, reviewable correctness; the writer
        // claims the slot with ONE bounded CAS (contention and a dead
        // mid-update writer both leave it odd, and later writers are simply
        // refused - nobody "fixes" an odd slot, the cached coherent copy
        // stays in force and ages into a visible stall).
        std::atomic<std::uint64_t> sequence{0U};
        std::atomic<std::uint64_t> position{0U};
        std::atomic<std::uint64_t> completions{0U};
        std::atomic<std::int64_t> acquired_monotonic_us{0};
        std::atomic<std::uint8_t> time_valid{0U};
        std::atomic<std::uint8_t> fault{0U}; // ModuleStatus underlying value
        std::atomic<std::uint32_t> queue_depth{0U};
        std::atomic<std::uint64_t> dropped{0U};
    };

    struct Record;

    // The stable per-record binding behind a handed-out publication handle:
    // it addresses its slot DIRECTLY, so a publish never scans control
    // metadata that register/retire of unrelated slots may be mutating.
    struct Binding
    {
        Record* record{};
        ActivityIdentity identity{};
    };

    struct Record
    {
        // The ATOMIC admission gate a publish checks: zero means closed
        // (free, retired or retained); otherwise it equals the admitted
        // identity's activity_index. Control metadata below stays on the
        // serialized control thread only.
        std::atomic<std::uint32_t> admitted_token{0U};
        bool occupied{};
        bool retained_after_failed_retire{};
        Binding binding{};
        ActivityIdentity identity{};
        ActivityRegistration registration{};
        ExpectedActivityState expected{ExpectedActivityState::disabled};
        std::int64_t expected_since_us{};
        std::uint32_t request_deadline_ms{};
        PublicationSlot slot{};
        // The evaluator's last coherent copy and derived truth (control-
        // thread only, never touched by publishers).
        ProgressUpdate coherent{};
        bool ever_published{};
        std::int64_t last_publish_us{};
        std::int64_t last_change_us{};
        std::uint64_t evaluated_sequence{};
        ActivityHealth health{ActivityHealth::unsupervised};
        std::uint32_t missed_deadlines{};

        // Records hold atomics, so they are reset in place, never assigned.
        void reset() noexcept;
    };

    [[nodiscard]] Record* find(ActivityIdentity identity) noexcept;
    [[nodiscard]] const Record* find(ActivityIdentity identity) const noexcept;
    [[nodiscard]] bool refresh_coherent(Record& record, std::int64_t now_monotonic_us);
    [[nodiscard]] ActivityHealth classify(const Record& record, std::int64_t now_monotonic_us) const;
    void note_transition(Record& record, ActivityHealth to, std::int64_t now_monotonic_us);

    [[nodiscard]] static bool publish_trampoline(void* binding, const ProgressUpdate& update) noexcept;
    [[nodiscard]] bool publish_update(ActivityIdentity identity, const ProgressUpdate& update) noexcept;

    std::array<Record, supervision_activity_capacity> mRecords{};
    std::array<SupervisionTransition, supervision_journal_capacity> mJournal{};
    std::size_t mJournalNext{};
    std::size_t mJournalCount{};
    std::uint64_t mTransitionSequence{};
    std::uint32_t mNextActivityIndex{1U};
};

} // namespace modem_app::terminal
