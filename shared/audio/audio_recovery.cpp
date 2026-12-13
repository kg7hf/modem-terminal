/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_recovery.hpp"

#include <algorithm>
#include <utility>

namespace modem_app::terminal
{

void AudioRecoveryPolicy::started(std::uint64_t delivered_frames, bool outputs_configured, Clock::time_point now) noexcept
{
    // An operator start supersedes anything the policy had in flight.
    ++mGeneration;
    mPhase = AudioRecoveryPhase::running;
    mAttempts = 0U;
    mOutputsConfigured = outputs_configured;
    mNextCaptureOnly = false;
    mOutputUnavailable = false;
    mBaselineFrames = delivered_frames;
    mHealthySince = now;
}

void AudioRecoveryPolicy::failed(std::string reason, Clock::time_point now)
{
    if (mPhase == AudioRecoveryPhase::idle || mPhase == AudioRecoveryPhase::exhausted)
    {
        return; // the operator stopped it, or the policy already gave up
    }
    mLastFailure = std::move(reason);
    // A stream that failed before it proved itself, or before a sustained
    // healthy stretch since it (re)opened, counts against the budget: a reopen
    // that flaps after a frame or two cannot retry for ever.
    const bool unstable = mPhase == AudioRecoveryPhase::verifying ||
                          (mPhase == AudioRecoveryPhase::running && mCounting && mHealthySince && now - *mHealthySince < healthy_reset);
    mHealthySince.reset();
    if (unstable)
    {
        ++mAttempts;
    }
    if (mAttempts >= maximum_attempts)
    {
        ++mGeneration;
        mPhase = AudioRecoveryPhase::exhausted;
        return;
    }
    // After a stream that was running, try the whole configuration again first.
    schedule(now, mPhase == AudioRecoveryPhase::verifying && mOutputUnavailable);
}

std::optional<AudioRecoveryAttempt> AudioRecoveryPolicy::due(Clock::time_point now) noexcept
{
    if (mPhase != AudioRecoveryPhase::retry_wait || now < mNextAt)
    {
        return std::nullopt;
    }
    mPhase = AudioRecoveryPhase::opening;
    return AudioRecoveryAttempt{mGeneration, mNextCaptureOnly};
}

void AudioRecoveryPolicy::opened(AudioRecoveryAttempt attempt, std::uint64_t delivered_frames, Clock::time_point now) noexcept
{
    if (!accept(attempt.generation) || mPhase != AudioRecoveryPhase::opening)
    {
        return;
    }
    mPhase = AudioRecoveryPhase::verifying;
    mVerifyBy = now + verify_deadline;
    mCounting = true;
    mBaselineFrames = delivered_frames;
    mOutputUnavailable = attempt.capture_only && mOutputsConfigured;
}

void AudioRecoveryPolicy::open_failed(AudioRecoveryAttempt attempt, std::string reason, Clock::time_point now)
{
    if (!accept(attempt.generation) || mPhase != AudioRecoveryPhase::opening)
    {
        return;
    }
    mLastFailure = std::move(reason);
    ++mAttempts;
    if (mAttempts >= maximum_attempts)
    {
        ++mGeneration;
        mPhase = AudioRecoveryPhase::exhausted;
        return;
    }
    // A full open that failed with outputs configured is tried next as the
    // same capture endpoint alone; a capture-only failure tries the whole
    // configuration again (the device may have come back entirely).
    schedule(now, mOutputsConfigured && !attempt.capture_only);
}

bool AudioRecoveryPolicy::progress(std::uint64_t delivered_frames, Clock::time_point now) noexcept
{
    if (mPhase == AudioRecoveryPhase::verifying && delivered_frames > mBaselineFrames)
    {
        mPhase = AudioRecoveryPhase::running;
        ++mRecoveries;
        mHealthySince = now;
        return true;
    }
    if (mPhase == AudioRecoveryPhase::running && mHealthySince && now - *mHealthySince >= healthy_reset)
    {
        mAttempts = 0U; // a sustained healthy stretch forgives earlier failures
        mCounting = false;
    }
    return false;
}

void AudioRecoveryPolicy::cancel() noexcept
{
    ++mGeneration;
    mPhase = AudioRecoveryPhase::idle;
    mAttempts = 0U;
    mNextCaptureOnly = false;
    mOutputUnavailable = false;
    mHealthySince.reset();
}

AudioRecoveryAttempt AudioRecoveryPolicy::reconnect(bool outputs_configured, Clock::time_point now) noexcept
{
    static_cast<void>(now);
    mOutputsConfigured = outputs_configured;
    mCounting = false;
    ++mGeneration;
    mPhase = AudioRecoveryPhase::opening;
    mAttempts = 0U;
    mNextCaptureOnly = false;
    mOutputUnavailable = false;
    mHealthySince.reset();
    return AudioRecoveryAttempt{mGeneration, false};
}

AudioRecoverySnapshot AudioRecoveryPolicy::snapshot(Clock::time_point now) const
{
    AudioRecoverySnapshot out{};
    out.phase = mPhase;
    out.attempts = mAttempts;
    out.recoveries = mRecoveries;
    out.output_unavailable = mOutputUnavailable;
    out.last_failure = mLastFailure;
    if (mPhase == AudioRecoveryPhase::retry_wait)
    {
        out.next_attempt_in = std::max(std::chrono::milliseconds{0}, std::chrono::duration_cast<std::chrono::milliseconds>(mNextAt - now));
    }
    return out;
}

void AudioRecoveryPolicy::schedule(Clock::time_point now, bool capture_only) noexcept
{
    ++mGeneration;
    mNextCaptureOnly = capture_only;
    mPhase = AudioRecoveryPhase::retry_wait;
    mNextAt = now + backoff[std::min<std::size_t>(mAttempts, backoff.size() - 1U)];
}

} // namespace modem_app::terminal
