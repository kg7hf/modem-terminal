/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// FW00 framework supervision: the behavioral boundaries from the reviewed
// design, on a fake monotonic clock. No hardware, no threads needed to prove
// the deadline/cancellation rules; the torn-write case drives the atomic
// publication protocol directly. The supervisor never calls plugin code, so
// every scenario here works purely through host-owned storage.
#include "framework/plugin_supervisor.hpp"

#include "shared/audio/audio_supervision.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string_view>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

constexpr std::int64_t ms(std::int64_t milliseconds)
{
    return milliseconds * 1000;
}

ActivityRegistration continuous(const char* name)
{
    ActivityRegistration registration;
    for (std::size_t i = 0U; name[i] != '\0' && i + 1U < registration.name.size(); ++i)
    {
        registration.name[i] = name[i];
    }
    registration.kind = ActivityKind::continuous;
    return registration;
}

HealthSnapshot only(const std::vector<HealthSnapshot>& snapshots, ActivityIdentity identity)
{
    const auto found = std::ranges::find_if(snapshots, [&](const HealthSnapshot& snapshot) { return snapshot.identity == identity; });
    REQUIRE(found != snapshots.end());
    return *found;
}

TEST_CASE("quiet capture is healthy and a stagnant counter stalls", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    const auto identity = supervisor.register_activity(1U, {7U, 2U}, 3U, continuous("audio capture"), ms(0)).value();
    auto handle = supervisor.endpoint(identity);
    REQUIRE(static_cast<bool>(handle));
    REQUIRE(supervisor.set_expected(identity, ExpectedActivityState::active, ms(0)) == ModuleStatus::ok);

    // SILENT capture advances frames: healthy, forever, without amplitude.
    // (The decoder analogue: consuming undecodable noise is the same shape.)
    for (int tick = 1; tick <= 20; ++tick)
    {
        ProgressUpdate update;
        update.identity = identity;
        update.position = static_cast<std::uint64_t>(tick) * 480U;
        update.acquired_monotonic_us = ms(tick * 100);
        update.time_valid = true;
        REQUIRE(handle.publish(update));
        supervisor.evaluate(ms(tick * 100));
        CHECK(only(supervisor.snapshots(ms(tick * 100)), identity).health == ActivityHealth::healthy);
    }

    // A STAGNANT counter: the publisher keeps publishing the same position.
    // Publication freshness advances, the deadline does not; the supervisor
    // stays responsive and classifies exactly this activity as stalled.
    for (int tick = 21; tick <= 35; ++tick)
    {
        ProgressUpdate update;
        update.identity = identity;
        update.position = 20U * 480U; // unchanged
        update.acquired_monotonic_us = ms(tick * 100);
        update.time_valid = true;
        REQUIRE(handle.publish(update));
        // An adapter re-asserting the SAME expected state every tick must
        // not refresh the deadline reference and hide the stall.
        REQUIRE(supervisor.set_expected(identity, ExpectedActivityState::active, ms(tick * 100)) == ModuleStatus::ok);
        supervisor.evaluate(ms(tick * 100));
    }
    const auto stalled = only(supervisor.snapshots(ms(3500)), identity);
    CHECK(stalled.health == ActivityHealth::stalled);
    CHECK(stalled.missed_deadlines == 1U);
    CHECK(stalled.last_position == 20U * 480U);
    // The journal recorded the TRANSITION, not thirty-five polls.
    const auto journal = supervisor.journal();
    REQUIRE(!journal.empty());
    CHECK(journal.back().to == ActivityHealth::stalled);
    CHECK(journal.back().from == ActivityHealth::healthy);
    // Sequence numbers are the journal consumer's cursor, and the copied
    // name keeps a retired activity's incidents readable without lookup.
    CHECK(journal.back().sequence > 0U);
    CHECK(std::string_view{journal.back().name.data()} == "audio capture");

    // Advancing work recovers the classification without any reset call.
    ProgressUpdate advancing;
    advancing.identity = identity;
    advancing.position = 21U * 480U;
    advancing.acquired_monotonic_us = ms(3600);
    advancing.time_valid = true;
    REQUIRE(handle.publish(advancing));
    supervisor.evaluate(ms(3600));
    CHECK(only(supervisor.snapshots(ms(3600)), identity).health == ActivityHealth::healthy);
}

TEST_CASE("idle output is unmonitored and wall time is inert", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    AudioSupervisionAdapter adapter;
    REQUIRE(adapter.attach(supervisor, 1U, {7U, 2U}, 3U, ms(0)) == ModuleStatus::ok);

    // The host says render is IDLE: no playback outstanding, no deadline, no
    // publications - silence here is a state, not a fault, across any span
    // (a midnight or DST shift is merely a bigger monotonic number).
    REQUIRE(adapter.set_render_expected(supervisor, ExpectedActivityState::idle, ms(0)) == ModuleStatus::ok);
    supervisor.evaluate(ms(0));
    supervisor.evaluate(ms(100'000'000)); // ~28 hours of monotonic silence
    CHECK(only(supervisor.snapshots(ms(100'000'000)), adapter.render_identity()).health == ActivityHealth::idle);

    // Playback admitted: NOW the request deadline applies, and only returned
    // buffers (never write acceptance) renew it.
    REQUIRE(adapter.set_render_expected(supervisor, ExpectedActivityState::active, ms(100'000'000), 2000U) == ModuleStatus::ok);
    supervisor.evaluate(ms(100'003'000));
    CHECK(only(supervisor.snapshots(ms(100'003'000)), adapter.render_identity()).health == ActivityHealth::stalled);
    AudioActivityReport returned;
    returned.position = 4U; // physically returned output buffers
    returned.acquired_monotonic_us = ms(100'003'100);
    returned.time_valid = true;
    REQUIRE(adapter.report_render(returned));
    supervisor.evaluate(ms(100'003'200));
    CHECK(only(supervisor.snapshots(ms(100'003'200)), adapter.render_identity()).health == ActivityHealth::healthy);
}

TEST_CASE("a stalled producer is distinct from blocked ingress", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    AudioSupervisionAdapter adapter;
    REQUIRE(adapter.attach(supervisor, 1U, {7U, 2U}, 3U, ms(0)) == ModuleStatus::ok);
    REQUIRE(adapter.set_capture_expected(supervisor, ExpectedActivityState::active, ms(0)) == ModuleStatus::ok);
    REQUIRE(adapter.set_ingress_expected(supervisor, ExpectedActivityState::active, ms(0)) == ModuleStatus::ok);

    // The backend keeps completing buffers while host ingress stops
    // accepting blocks: capture healthy, ingress stalled - host congestion,
    // never a reason to reset the sound card.
    for (int tick = 1; tick <= 30; ++tick)
    {
        AudioActivityReport capture;
        capture.position = static_cast<std::uint64_t>(tick);
        capture.acquired_monotonic_us = ms(tick * 100);
        capture.time_valid = true;
        REQUIRE(adapter.report_capture(capture));
        if (tick <= 5)
        {
            AudioActivityReport ingress = capture;
            REQUIRE(adapter.report_ingress(ingress));
        }
        supervisor.evaluate(ms(tick * 100));
    }
    CHECK(only(supervisor.snapshots(ms(3000)), adapter.capture_identity()).health == ActivityHealth::healthy);
    CHECK(only(supervisor.snapshots(ms(3000)), adapter.ingress_identity()).health == ActivityHealth::stalled);
}

TEST_CASE("stale generations are rejected and cannot steer newer intent", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    const auto old_identity = supervisor.register_activity(1U, {7U, 2U}, 3U, continuous("audio capture"), ms(0)).value();
    auto old_handle = supervisor.endpoint(old_identity);
    REQUIRE(supervisor.set_expected(old_identity, ExpectedActivityState::active, ms(0)) == ModuleStatus::ok);

    // The producer is confirmed quiescent and the generation is replaced.
    REQUIRE(supervisor.retire(old_identity, true, ms(100)) == ModuleStatus::ok);
    const auto new_identity = supervisor.register_activity(1U, {7U, 2U}, 4U, continuous("audio capture"), ms(200)).value();
    REQUIRE(supervisor.set_expected(new_identity, ExpectedActivityState::active, ms(200)) == ModuleStatus::ok);

    // The OLD handle and the OLD identity are both refused everywhere: the
    // delayed old producer can neither publish into the new record nor
    // change the newer expected state or deadline.
    ProgressUpdate stale;
    stale.identity = old_identity;
    stale.position = 999U;
    CHECK_FALSE(old_handle.publish(stale));
    CHECK(supervisor.set_expected(old_identity, ExpectedActivityState::stopped, ms(300)) == ModuleStatus::stale);
    CHECK(supervisor.retire(old_identity, true, ms(300)) == ModuleStatus::stale);
    auto fresh = supervisor.snapshots(ms(300));
    CHECK(only(fresh, new_identity).last_position == 0U); // nothing leaked in
}

TEST_CASE("failed cleanup retains the record as needs_attention", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    const auto identity = supervisor.register_activity(1U, {7U, 2U}, 3U, continuous("audio capture"), ms(0)).value();
    auto handle = supervisor.endpoint(identity);
    REQUIRE(supervisor.set_expected(identity, ExpectedActivityState::active, ms(0)) == ModuleStatus::ok);

    // The producer may still be on a worker stack: retirement is refused,
    // storage retained, the condition visible - never freed live memory,
    // never interpreted as completed cleanup.
    REQUIRE(supervisor.retire(identity, false, ms(100)) == ModuleStatus::busy);
    const auto retained = only(supervisor.snapshots(ms(100)), identity);
    CHECK(retained.health == ActivityHealth::needs_attention);
    CHECK(retained.retained_after_failed_retire);
    // A retained record accepts no further publications.
    ProgressUpdate update;
    update.identity = identity;
    update.position = 1U;
    CHECK_FALSE(handle.publish(update));
    // Health stays needs_attention through later evaluation.
    supervisor.evaluate(ms(10'000));
    CHECK(only(supervisor.snapshots(ms(10'000)), identity).health == ActivityHealth::needs_attention);
    // Once quiescence is finally confirmed, the slot is reclaimable.
    REQUIRE(supervisor.retire(identity, true, ms(11'000)) == ModuleStatus::ok);
    CHECK(supervisor.snapshots(ms(11'000)).empty());
}

TEST_CASE("a silent publisher keeps its last coherent report and ages into a stall", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    const auto identity = supervisor.register_activity(1U, {7U, 2U}, 3U, continuous("audio capture"), ms(0)).value();
    auto handle = supervisor.endpoint(identity);
    REQUIRE(supervisor.set_expected(identity, ExpectedActivityState::active, ms(0)) == ModuleStatus::ok);
    ProgressUpdate good;
    good.identity = identity;
    good.position = 480U;
    good.acquired_monotonic_us = ms(100);
    good.time_valid = true;
    REQUIRE(handle.publish(good));
    supervisor.evaluate(ms(100));
    CHECK(only(supervisor.snapshots(ms(100)), identity).last_position == 480U);

    // The publisher goes silent (the public path cannot half-publish, so
    // this exercises the aging and the reader's bounded path, not an
    // executed mid-write interleaving - that narrow seam stays with the
    // integration's concurrency harness). The last coherent report and its
    // age stay in force; visible loss, never a watchdog hang.
    supervisor.evaluate(ms(5000));
    const auto aged = only(supervisor.snapshots(ms(5000)), identity);
    CHECK(aged.health == ActivityHealth::stalled);
    CHECK(aged.last_position == 480U); // the last coherent report survives
    CHECK(aged.age_us == ms(5000) - ms(100));
}

TEST_CASE("starting and draining age honestly", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    const auto identity = supervisor.register_activity(1U, {7U, 2U}, 3U, continuous("audio capture"), ms(0)).value();
    auto handle = supervisor.endpoint(identity);

    // STARTING: an initial zero status report is not work; the startup grace
    // (default 2 s) expires into a stall instead of staying healthy forever.
    REQUIRE(supervisor.set_expected(identity, ExpectedActivityState::starting, ms(0)) == ModuleStatus::ok);
    ProgressUpdate status;
    status.identity = identity;
    status.position = 0U;
    REQUIRE(handle.publish(status));
    supervisor.evaluate(ms(1000));
    CHECK(only(supervisor.snapshots(ms(1000)), identity).health == ActivityHealth::healthy);
    supervisor.evaluate(ms(2500));
    CHECK(only(supervisor.snapshots(ms(2500)), identity).health == ActivityHealth::stalled);
    // UNKNOWN-TIME progress after the grace cannot renew health: counters
    // update, the deadline does not - nothing bounds when a stuck slot
    // actually did that work.
    ProgressUpdate unstamped;
    unstamped.identity = identity;
    unstamped.position = 240U;
    REQUIRE(handle.publish(unstamped));
    supervisor.evaluate(ms(2550));
    const auto unproven = only(supervisor.snapshots(ms(2550)), identity);
    CHECK(unproven.health == ActivityHealth::stalled);
    CHECK(unproven.last_position == 240U); // the counter itself is kept
    // Real advance WITH a proven acquisition time recovers it, and from then
    // on starting ages like work.
    ProgressUpdate first;
    first.identity = identity;
    first.position = 480U;
    first.acquired_monotonic_us = ms(2600);
    first.time_valid = true;
    REQUIRE(handle.publish(first));
    supervisor.evaluate(ms(2600));
    CHECK(only(supervisor.snapshots(ms(2600)), identity).health == ActivityHealth::healthy);
    supervisor.evaluate(ms(4000));
    CHECK(only(supervisor.snapshots(ms(4000)), identity).health == ActivityHealth::stalled);

    // DRAINING is an admitted bounded operation, never unconditional idle.
    REQUIRE(supervisor.set_expected(identity, ExpectedActivityState::draining, ms(4100), 500U) == ModuleStatus::ok);
    supervisor.evaluate(ms(4200));
    CHECK(only(supervisor.snapshots(ms(4200)), identity).health != ActivityHealth::idle);
    supervisor.evaluate(ms(4700));
    CHECK(only(supervisor.snapshots(ms(4700)), identity).health == ActivityHealth::stalled);
    ProgressUpdate drained;
    drained.identity = identity;
    drained.position = 480U;
    drained.completions = 1U; // the drain completed real work
    drained.acquired_monotonic_us = ms(4750);
    drained.time_valid = true;
    REQUIRE(handle.publish(drained));
    supervisor.evaluate(ms(4800));
    CHECK(only(supervisor.snapshots(ms(4800)), identity).health == ActivityHealth::healthy);

    // Returning to ACTIVE with a zero deadline restores the registered
    // default: the drain's 500 ms override never leaks into the next
    // operation.
    REQUIRE(supervisor.set_expected(identity, ExpectedActivityState::active, ms(4800), 0U) == ModuleStatus::ok);
    ProgressUpdate resumed;
    resumed.identity = identity;
    resumed.position = 960U;
    resumed.completions = 1U; // counters carry forward; a drop would be a regression
    resumed.acquired_monotonic_us = ms(4850);
    resumed.time_valid = true;
    REQUIRE(handle.publish(resumed));
    supervisor.evaluate(ms(4850));
    supervisor.evaluate(ms(5550)); // 700 ms: over the stale 500, under the 1000 default
    CHECK(only(supervisor.snapshots(ms(5550)), identity).health == ActivityHealth::healthy);
    supervisor.evaluate(ms(5900)); // and the default still enforces
    CHECK(only(supervisor.snapshots(ms(5900)), identity).health == ActivityHealth::stalled);

    // A regressed counter within one identity is rejected whole: the cached
    // coherent copy stays and the deadline is never renewed by it.
    ProgressUpdate regressed;
    regressed.identity = identity;
    regressed.position = 100U; // below the accepted 480
    REQUIRE(handle.publish(regressed));
    supervisor.evaluate(ms(5950));
    CHECK(only(supervisor.snapshots(ms(5950)), identity).last_position == 960U);
}

TEST_CASE("adapter attach rolls back its own slots on capacity failure", "[standalone-terminal][fw00]")
{
    PluginSupervisor supervisor;
    // Fill all but two slots, so the adapter's four registrations fail
    // partway through.
    for (std::size_t index = 0U; index < supervision_activity_capacity - 2U; ++index)
    {
        REQUIRE(supervisor.register_activity(9U, {1U, 1U}, 1U, continuous("filler"), ms(0)).has_value());
    }
    AudioSupervisionAdapter adapter;
    CHECK(adapter.attach(supervisor, 1U, {7U, 2U}, 3U, ms(0)) == ModuleStatus::busy);
    // The attempt's own partial registrations were rolled back; nothing of
    // this adapter leaks, and the fillers are untouched.
    CHECK(supervisor.snapshots(ms(0)).size() == supervision_activity_capacity - 2U);
    // With room, the same adapter attaches cleanly.
    PluginSupervisor fresh;
    CHECK(adapter.attach(fresh, 1U, {7U, 2U}, 3U, ms(0)) == ModuleStatus::ok);
    CHECK(fresh.snapshots(ms(0)).size() == 4U);
}

} // namespace
} // namespace modem_test
