/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace modem_app::terminal
{

// ============================================================================
// Audio recovery policy (V1-01): WHEN the host may reopen the operator's
// selected Audio endpoints after a capture failure, and when it must stop
// trying. Pure decisions on a monotonic clock: no device call, no thread, no
// settings write. The host's control worker owns it and performs every
// action through its existing checked Stop and Start.
//
// - A failure enters a bounded retry wait (1, 2, 5, 10, then 30 s); after
//   maximum_attempts failed attempts the policy is exhausted and only an
//   explicit Reconnect (or a new Apply) starts again.
// - An attempt is a generation: an operator Stop, Apply, Close or a newer
//   Reconnect cancels it, and a late attempt of an older generation is
//   refused (accept()).
// - An opened stream is only verifying. It counts as recovered once its
//   capture frames advance past the count at the open; silence advances
//   frames and is healthy.
// - When the full configuration fails to open and outputs are configured,
//   the next attempt opens the same capture endpoint alone, so receive
//   resumes and the output stays unavailable until Reconnect or Apply.
//   Nothing here ever restores transmit authority.
// ============================================================================

enum class AudioRecoveryPhase : std::uint8_t
{
    idle,       // nothing to recover (stopped by the operator, or never started)
    running,    // capture is delivering
    retry_wait, // a failure happened; an attempt is scheduled
    opening,    // an attempt was handed to the host
    verifying,  // the attempt opened; waiting for fresh capture frames
    exhausted   // gave up: Reconnect or Apply needed
};

struct AudioRecoveryAttempt
{
    std::uint64_t generation{};
    bool capture_only{}; // open the selected capture endpoint without the outputs
};

struct AudioRecoverySnapshot
{
    AudioRecoveryPhase phase{AudioRecoveryPhase::idle};
    std::uint32_t attempts{};         // failed attempts since the last healthy stretch
    std::uint64_t recoveries{};       // completed recoveries since the terminal started
    bool output_unavailable{};        // receiving without the configured outputs
    std::optional<std::chrono::milliseconds> next_attempt_in{};
    std::string last_failure{};       // kept after recovery, for the operator
};

class AudioRecoveryPolicy
{
public:
    using Clock = std::chrono::steady_clock;

    static constexpr std::array<std::chrono::seconds, 5U> backoff{std::chrono::seconds{1}, std::chrono::seconds{2}, std::chrono::seconds{5},
                                                                  std::chrono::seconds{10}, std::chrono::seconds{30}};
    static constexpr std::uint32_t maximum_attempts = 8U; // about two and a half minutes of retries
    static constexpr std::chrono::seconds healthy_reset{30};
    // An opened attempt that delivers no fresh capture frame in this long has failed.
    static constexpr std::chrono::seconds verify_deadline{5};

    // Capture is admitted and delivering (an operator Start or Apply, not a recovery).
    void started(std::uint64_t delivered_frames, bool outputs_configured, Clock::time_point now) noexcept;
    // Capture failed (an error, or the supervisor's stalled verdict) and the
    // host's checked cleanup completed. Schedules the next attempt or gives up.
    void failed(std::string reason, Clock::time_point now);
    // The attempt due now, if any: the policy moves to opening and the host starts it.
    [[nodiscard]] std::optional<AudioRecoveryAttempt> due(Clock::time_point now) noexcept;
    // The host's result for an attempt it started. A stale generation is ignored.
    void opened(AudioRecoveryAttempt attempt, std::uint64_t delivered_frames, Clock::time_point now) noexcept;
    void open_failed(AudioRecoveryAttempt attempt, std::string reason, Clock::time_point now);
    // Fresh frames while running or verifying. True exactly when this call
    // completed a recovery.
    [[nodiscard]] bool progress(std::uint64_t delivered_frames, Clock::time_point now) noexcept;
    // An opened attempt that has not proven itself by its deadline: the host
    // stops it (checked) and reports the failure.
    [[nodiscard]] bool verification_overdue(Clock::time_point now) const noexcept
    {
        return mPhase == AudioRecoveryPhase::verifying && now >= mVerifyBy;
    }
    // Whether an attempt of this generation may still act.
    [[nodiscard]] bool accept(std::uint64_t generation) const noexcept { return generation != 0U && generation == mGeneration; }
    // The operator stopped, applied new settings or closed: no more attempts,
    // and any attempt in flight is stale.
    void cancel() noexcept;
    // The operator asked to reconnect: a fresh, full attempt now, inside the
    // same bounded policy (a failed reconnect is retried like any attempt).
    [[nodiscard]] AudioRecoveryAttempt reconnect(bool outputs_configured, Clock::time_point now) noexcept;

    [[nodiscard]] AudioRecoveryPhase phase() const noexcept { return mPhase; }
    [[nodiscard]] bool recovering() const noexcept
    {
        return mPhase == AudioRecoveryPhase::retry_wait || mPhase == AudioRecoveryPhase::opening || mPhase == AudioRecoveryPhase::verifying;
    }
    [[nodiscard]] std::optional<Clock::time_point> next_attempt_at() const noexcept
    {
        return mPhase == AudioRecoveryPhase::retry_wait ? std::optional{mNextAt} : std::nullopt;
    }
    [[nodiscard]] AudioRecoverySnapshot snapshot(Clock::time_point now) const;

private:
    void schedule(Clock::time_point now, bool capture_only) noexcept;

    AudioRecoveryPhase mPhase{AudioRecoveryPhase::idle};
    std::uint64_t mGeneration{};
    std::uint32_t mAttempts{};
    std::uint64_t mRecoveries{};
    bool mOutputsConfigured{};
    bool mNextCaptureOnly{};
    bool mOutputUnavailable{};
    bool mCounting{}; // since the last recovery attempt opened, until a sustained healthy stretch
    std::uint64_t mBaselineFrames{};
    Clock::time_point mNextAt{};
    Clock::time_point mVerifyBy{};
    std::optional<Clock::time_point> mHealthySince{};
    std::string mLastFailure{};
};

} // namespace modem_app::terminal
