/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// V1-01: the Audio recovery policy on a fake monotonic clock. Pure decisions,
// no device: when an attempt is due, what it opens, when it counts as
// recovered, and that the operator always wins.
#include "audio_recovery.hpp"

#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;
using namespace std::chrono_literals;
using Clock = AudioRecoveryPolicy::Clock;

const Clock::time_point t0{Clock::duration{1'000'000'000}};

TEST_CASE("A capture loss retries with backoff and recovers on fresh frames", "[standalone-terminal][v1-01]")
{
    AudioRecoveryPolicy policy;
    policy.started(0U, true, t0);
    REQUIRE(policy.phase() == AudioRecoveryPhase::running);

    policy.failed("capture stopped", t0 + 10s);
    CHECK(policy.phase() == AudioRecoveryPhase::retry_wait);
    CHECK_FALSE(policy.due(t0 + 10s + 999ms)); // 1 s backoff
    const auto attempt = policy.due(t0 + 11s);
    REQUIRE(attempt);
    CHECK_FALSE(attempt->capture_only); // the whole configuration first

    policy.opened(*attempt, 480U, t0 + 11s);
    CHECK(policy.phase() == AudioRecoveryPhase::verifying);
    CHECK_FALSE(policy.progress(480U, t0 + 12s)); // no fresh frame yet: still verifying
    CHECK_FALSE(policy.verification_overdue(t0 + 12s));
    CHECK(policy.verification_overdue(t0 + 11s + AudioRecoveryPolicy::verify_deadline)); // bounded
    CHECK(policy.progress(960U, t0 + 12s));       // silence advances frames: recovered
    CHECK(policy.phase() == AudioRecoveryPhase::running);
    const auto snapshot = policy.snapshot(t0 + 12s);
    CHECK(snapshot.recoveries == 1U);
    CHECK(snapshot.last_failure == "capture stopped"); // kept after recovery
    CHECK_FALSE(snapshot.output_unavailable);
}

TEST_CASE("Failed opens back off, fall back to capture alone, then exhaust", "[standalone-terminal][v1-01]")
{
    AudioRecoveryPolicy policy;
    policy.started(0U, true, t0);
    policy.failed("capture stopped", t0);

    auto now = t0;
    std::vector<bool> capture_only;
    std::vector<std::chrono::seconds> waits;
    while (policy.phase() == AudioRecoveryPhase::retry_wait)
    {
        const auto at = *policy.next_attempt_at();
        waits.push_back(std::chrono::duration_cast<std::chrono::seconds>(at - now));
        now = at;
        const auto attempt = policy.due(now);
        REQUIRE(attempt);
        capture_only.push_back(attempt->capture_only);
        policy.open_failed(*attempt, "device absent", now);
    }
    CHECK(policy.phase() == AudioRecoveryPhase::exhausted);
    CHECK(capture_only.size() == AudioRecoveryPolicy::maximum_attempts);
    CHECK(waits == std::vector<std::chrono::seconds>{1s, 2s, 5s, 10s, 30s, 30s, 30s, 30s});
    // A failed full open is followed by the capture endpoint alone, and back.
    CHECK(capture_only == std::vector<bool>{false, true, false, true, false, true, false, true});
    CHECK_FALSE(policy.due(now + 1h)); // exhausted: nothing more on its own

    // Only an explicit Reconnect starts again, fresh and whole.
    const auto again = policy.reconnect(true, now + 1h);
    CHECK_FALSE(again.capture_only);
    CHECK(policy.phase() == AudioRecoveryPhase::opening);
    CHECK(policy.snapshot(now + 1h).attempts == 0U);
}

TEST_CASE("A capture-only recovery reports the outputs unavailable", "[standalone-terminal][v1-01]")
{
    AudioRecoveryPolicy policy;
    policy.started(0U, true, t0);
    policy.failed("playback lost", t0);
    const auto full = policy.due(t0 + 1s);
    REQUIRE(full);
    policy.open_failed(*full, "playback absent", t0 + 1s);
    const auto alone = policy.due(t0 + 3s); // the second step, 2 s after the failed full open
    REQUIRE(alone);
    REQUIRE(alone->capture_only);
    policy.opened(*alone, 0U, t0 + 3s);
    CHECK(policy.progress(240U, t0 + 4s));
    CHECK(policy.snapshot(t0 + 4s).output_unavailable);
}

TEST_CASE("The operator wins: Stop cancels, and a stale attempt is refused", "[standalone-terminal][v1-01]")
{
    AudioRecoveryPolicy policy;
    policy.started(0U, false, t0);
    policy.failed("capture stopped", t0);
    const auto attempt = policy.due(t0 + 1s);
    REQUIRE(attempt);
    REQUIRE(policy.accept(attempt->generation));

    policy.cancel(); // the operator pressed Stop while the attempt was opening
    CHECK(policy.phase() == AudioRecoveryPhase::idle);
    CHECK_FALSE(policy.accept(attempt->generation));
    policy.opened(*attempt, 0U, t0 + 2s); // the late result changes nothing
    CHECK(policy.phase() == AudioRecoveryPhase::idle);
    policy.failed("late failure", t0 + 3s); // and a failure after Stop schedules nothing
    CHECK_FALSE(policy.due(t0 + 1h));

    // A newer Reconnect also makes the older attempt stale.
    policy.started(0U, false, t0 + 4s);
    policy.failed("capture stopped", t0 + 4s);
    const auto older = policy.due(t0 + 5s);
    REQUIRE(older);
    const auto newer = policy.reconnect(false, t0 + 5s);
    CHECK_FALSE(policy.accept(older->generation));
    CHECK(policy.accept(newer.generation));
}

TEST_CASE("A failure while verifying counts, and a healthy stretch forgives", "[standalone-terminal][v1-01]")
{
    AudioRecoveryPolicy policy;
    policy.started(0U, false, t0);
    policy.failed("capture stopped", t0);
    auto attempt = policy.due(t0 + 1s);
    REQUIRE(attempt);
    policy.opened(*attempt, 0U, t0 + 1s);
    policy.failed("capture stopped again", t0 + 1s); // before any fresh frame
    CHECK(policy.snapshot(t0 + 1s).attempts == 1U);

    attempt = policy.due(t0 + 3s); // the second backoff step, 2 s
    REQUIRE(attempt);
    policy.opened(*attempt, 0U, t0 + 3s);
    REQUIRE(policy.progress(1U, t0 + 4s));
    CHECK_FALSE(policy.progress(2U, t0 + 4s + AudioRecoveryPolicy::healthy_reset));
    CHECK(policy.snapshot(t0 + 40s).attempts == 0U);
}

TEST_CASE("A reopen that flaps after a frame still uses up the budget", "[standalone-terminal][v1-01]")
{
    AudioRecoveryPolicy policy;
    policy.started(0U, false, t0);
    policy.failed("capture stopped", t0);
    auto now = t0;
    std::uint64_t frames = 0U;
    while (policy.phase() == AudioRecoveryPhase::retry_wait)
    {
        now = *policy.next_attempt_at();
        const auto attempt = policy.due(now);
        REQUIRE(attempt);
        policy.opened(*attempt, frames, now);
        REQUIRE(policy.progress(++frames, now + 100ms)); // one frame: it looks recovered
        policy.failed("capture stopped again", now + 200ms); // and fails at once
    }
    CHECK(policy.phase() == AudioRecoveryPhase::exhausted);
    CHECK(policy.snapshot(now).attempts == AudioRecoveryPolicy::maximum_attempts);
}

} // namespace
} // namespace modem_test
