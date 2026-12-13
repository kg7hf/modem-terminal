/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/host_records.hpp"
#include "terminal/status.hpp"

#include <array>
#include <cstdint>

namespace modem_app::terminal
{

// ============================================================================
// FW00 framework supervision: the PUBLIC VALUE contract between the framework
// supervisor and plugin role adapters. Records only - fixed-size fields, no
// methods, no device or registry types - and deliberately NOT part of the
// shipped v10 module ABI: registration and publication wiring reach plugins
// through the next reviewed factory version; until then the host registers
// activities on behalf of admitted modules, and anything unregistered is
// Unsupervised, never falsely Healthy.
//
// Two rules shape everything here. The supervisor NEVER calls into a plugin
// to ask how it feels (the plugin might hold the very lock that is stuck):
// it reads host-owned storage that publishers write with bounded,
// nonblocking operations. And progress means MEANINGFUL work - completed
// acquisition, consumption, writes - never a timer heartbeat: silent PCM
// advances frames and is healthy, an idle output has no deadline, and a
// repeated count renews nothing.
// ============================================================================

enum class ActivityKind : std::uint8_t
{
    continuous,     // expected to advance while active (live capture, ingress)
    request_driven  // has a deadline only while an admitted request is outstanding
};

// The framework-owned INTENT for an activity; health is judged against this,
// so a stopped or idle activity is a state, not a stall.
enum class ExpectedActivityState : std::uint8_t
{
    disabled,
    idle,     // enabled, no admitted work: silence is healthy here
    starting, // inside the startup grace
    active,   // admitted work: the progress deadline applies
    draining,
    stopped
};

enum class ActivityHealth : std::uint8_t
{
    unsupervised, // no registration: never guessed deadlines, never "healthy"
    healthy,
    idle,
    waiting_on_dependency,
    degraded,  // publishing, but with faults/loss reported
    stalled,   // expected work overdue with no advancing position
    recovering,
    unavailable,
    needs_attention // cleanup/retirement failed: ownership retained, human needed
};

// Framework-issued identity. Generation scoping is the dedup and staleness
// rule: a producer from an older generation is rejected at publish, and a
// delayed old-generation completion can never override newer intent.
struct ActivityIdentity
{
    std::uint64_t module_id{};
    SessionStamp session{};
    std::uint64_t generation{};
    std::uint32_t activity_index{};
    friend constexpr bool operator==(const ActivityIdentity&, const ActivityIdentity&) noexcept = default;
};

// What a role adapter declares when the activity is admitted. Deadlines are
// proposals in milliseconds of MONOTONIC time; zero picks the framework's
// per-kind default. No registration, no deadline: the framework never
// invents one for code that did not describe its work.
struct ActivityRegistration
{
    std::array<char, 32U> name{};          // "audio capture", "ale decode"...
    std::array<char, 16U> progress_unit{}; // "frames", "writes", "requests"
    ActivityKind kind{ActivityKind::continuous};
    std::uint32_t startup_grace_ms{};      // 0 = framework default
    std::uint32_t progress_deadline_ms{};  // 0 = framework default for the kind
    std::uint32_t recovery_scope{};        // role-adapter code, opaque here
};

// One bounded publication. position advances monotonically with MEANINGFUL
// completed work in the registered unit; completions counts finished
// operations for request-driven activities. The fault is a copied typed
// status, never a pointer to plugin state.
struct ProgressUpdate
{
    ActivityIdentity identity{};
    std::uint64_t position{};
    std::uint64_t completions{};
    std::int64_t acquired_monotonic_us{};
    bool time_valid{};
    ModuleStatus fault{ModuleStatus::ok};
    std::uint32_t queue_depth{};
    std::uint64_t dropped{};
};

// The framework's copied classification of one activity: the last COHERENT
// report (a publisher stopped mid-update never tears this) plus freshness.
struct HealthSnapshot
{
    ActivityIdentity identity{};
    std::array<char, 32U> name{};
    ActivityHealth health{ActivityHealth::unsupervised};
    ExpectedActivityState expected{ExpectedActivityState::disabled};
    bool ever_published{};
    std::uint64_t last_position{};
    std::uint64_t last_completions{};
    // When the POSITION last changed; a repeated count does not touch this,
    // so a stagnant counter ages exactly like silence.
    std::int64_t last_change_monotonic_us{};
    std::int64_t age_us{};            // age of meaningful WORK (last proven advance or activation)
    ModuleStatus last_fault{ModuleStatus::ok};
    std::uint64_t dropped{};
    std::uint32_t missed_deadlines{};
    bool retained_after_failed_retire{};
};

// One journal entry: state TRANSITIONS and their evidence, never per-poll
// records. The journal is a bounded ring of these, copied out on request.
struct SupervisionTransition
{
    // Monotonically assigned per EMITTED transition: a file-journal consumer
    // keys its cursor on this, never on timestamp+identity, so duplicates
    // are never re-emitted and ring overwrites are countable.
    std::uint64_t sequence{};
    std::int64_t monotonic_us{};
    ActivityIdentity identity{};
    // Copied at emission, so a RETIRED activity's incidents stay readable in
    // the thin local journal without any lookup.
    std::array<char, 32U> name{};
    ActivityHealth from{ActivityHealth::unsupervised};
    ActivityHealth to{ActivityHealth::unsupervised};
    ModuleStatus fault{ModuleStatus::ok};
};

// The borrowed publication handle a plugin receives through the next
// reviewed factory context: an opaque HOST-OWNED context plus a noexcept
// bounded publish callback, already bound host-side to the activity's
// identity and generation. No framework internals leak into plugin headers;
// a null handle is the uninstrumented case and publishes nothing. The
// callback never allocates, waits, or performs I/O - it copies fixed-size
// values into host-owned atomic storage - and a stale producer (an older
// generation, or a retired activity) is answered with false, never stored.
class SupervisionPublication
{
public:
    using PublishFn = bool (*)(void* host_context, const ProgressUpdate& update) noexcept;

    constexpr SupervisionPublication() noexcept = default;
    constexpr SupervisionPublication(void* host_context, PublishFn publish) noexcept : mContext(host_context), mPublish(publish) {}

    [[nodiscard]] bool publish(const ProgressUpdate& update) const noexcept
    {
        return mPublish != nullptr && mPublish(mContext, update);
    }

    [[nodiscard]] constexpr explicit operator bool() const noexcept { return mPublish != nullptr; }

private:
    void* mContext{};
    PublishFn mPublish{};
};

// Bounded capacities of the host-owned storage; fixed so publication never
// allocates and the watchdog's own memory cannot grow with a sick plugin.
inline constexpr std::size_t supervision_activity_capacity = 32U;
inline constexpr std::size_t supervision_journal_capacity = 128U;

// Framework defaults from the reviewed design's initial timing targets;
// registrations may propose their own, and qualification may tune these.
inline constexpr std::uint32_t supervision_default_startup_grace_ms = 2000U;
inline constexpr std::uint32_t supervision_default_continuous_deadline_ms = 1000U;
inline constexpr std::uint32_t supervision_default_request_deadline_ms = 2000U;

} // namespace modem_app::terminal
