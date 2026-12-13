/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/scan_coordinator.hpp"

#include "modem/m141/rx/frame_assembler.hpp"

#include <algorithm>

namespace modem_app
{

namespace
{
using ::modem::m141::Ale2GScanAction;
using ::modem::m141::Ale2GScanConfig;
using ::modem::m141::Ale2GScanEngine;

constexpr std::chrono::milliseconds signal_hold_duration{::modem::m141::ale_frame_gap_words * ::modem::m141::ale_redundant_word_ms};
constexpr Status capture_recovery_timeout{StatusCode::timeout, "No fresh capture data arrived after the ALE scan input discontinuity"};

[[nodiscard]] std::uint32_t core_milliseconds(std::chrono::steady_clock::time_point now) noexcept
{
    // The core operates with its documented 32-bit wrapping millisecond clock.
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
}

[[nodiscard]] bool valid_channel(const AleScanChannel& channel) noexcept
{
    return channel.frequency_hz > 0U && channel.identity.front() != '\0' && std::ranges::find(channel.identity, '\0') != channel.identity.end();
}
} // namespace

AleScanCoordinator::AleScanCoordinator(AleScanRadio& radio, AleScanCapture& capture, const AleReceiveClock& clock) noexcept : mRadio{radio}, mCapture{capture}, mClock{clock} {}

Status AleScanCoordinator::configure(std::string_view own_address, std::span<const AleScanChannel> channels, std::chrono::milliseconds dwell, std::chrono::milliseconds settle) noexcept
{
    if (mState.phase != AleScanPhase::stopped)
    {
        return {StatusCode::busy, "Stop the ALE scan before changing its configuration"};
    }

    if (channels.empty() || channels.size() > maximum_channels || dwell.count() <= 0 || dwell > maximum_dwell || settle.count() < 0 || settle > maximum_settle ||
        !std::ranges::all_of(channels, valid_channel))
    {
        return {StatusCode::invalid_configuration, "Invalid ALE scan channel list or timing"};
    }

    Ale2GScanEngine next{};
    const auto configured = next.configure(own_address, channels.size(), Ale2GScanConfig{.dwell_ms = static_cast<std::uint32_t>(dwell.count())});
    if (!configured.is_ok())
    {
        return configured;
    }

    const auto capture = mCapture.configure_channels(channels);
    if (!capture.is_ok())
    {
        return capture;
    }

    std::ranges::copy(channels, mChannels.begin());
    mChannelCount = channels.size();
    mEngine = next;
    mSettle = settle;
    return Status::success();
}

Status AleScanCoordinator::start(AleSourceKind source) noexcept
{
    if (mState.phase != AleScanPhase::stopped || mChannelCount == 0U || source != AleSourceKind::live || !mRadio.available())
    {
        return {StatusCode::unavailable, "ALE scan requires a stopped configured live receiver and radio"};
    }

    const auto first = mEngine.start(core_milliseconds(mClock.now().monotonic));
    return first.action == Ale2GScanAction::listen ? step(first.channel) : fail({StatusCode::internal_error, "ALE scan did not return a listen channel"});
}

// 50K view: Close sample admission before every tune.
// Detailed view: The core remains suspended until matching frequency and mode
// are confirmed and settle has elapsed. A failed readback cannot open the gate.
// 5th-grade view: Wait for the radio to finish changing channels before listening.
Status AleScanCoordinator::step(std::size_t channel) noexcept
{
    const auto suspended = mCapture.suspend_samples();
    mEngine.suspend();
    mState = {.phase = AleScanPhase::tuning, .requested = mChannels.at(channel)};
    if (!suspended.is_ok())
    {
        return fail(suspended);
    }
    mActiveChannel = channel;
    return finish_tune();
}

Status AleScanCoordinator::finish_tune() noexcept
{
    const auto tuned = mRadio.tune_usb(mState.requested->frequency_hz);
    if (!tuned)
    {
        if (tuned.error().code == StatusCode::busy && mRadio.tune_in_flight())
        {
            return Status::success();
        }
        return fail(tuned.error());
    }

    if (tuned.value().frequency_hz != mState.requested->frequency_hz || !tuned.value().upper_sideband)
    {
        return fail({StatusCode::io_error, "ALE radio tune or USB readback did not match"});
    }

    mState.confirmed = mState.requested;
    mState.phase = AleScanPhase::settling;
    mDeadline = mClock.now().monotonic + mSettle;
    mHaveVerdict = false;
    mLastActivitySample = 0U;
    return Status::success();
}

Status AleScanCoordinator::fail(Status error) noexcept
{
    mEngine.suspend();
    mState.phase = AleScanPhase::faulted;
    mState.confirmed.reset();
    mState.capture_tag = 0U;
    mState.error = error;
    return error;
}

Status AleScanCoordinator::suspend_and_fail(Status error) noexcept
{
    const auto suspended = mCapture.suspend_samples();
    return fail(suspended.is_ok() ? error : suspended);
}

void AleScanCoordinator::resume_dwell(TimePoint now) noexcept
{
    static_cast<void>(mEngine.resume(core_milliseconds(now)));
    mState.phase = AleScanPhase::scanning;
}

void AleScanCoordinator::check_activity(TimePoint now) noexcept
{
    const auto verdict = mCapture.activity();
    if (!verdict || verdict->capture_tag != mState.capture_tag || verdict->sample_index <= mLastActivitySample)
    {
        return;
    }

    mHaveVerdict = true;
    mLastActivitySample = verdict->sample_index;
    mRecoveryDeadline.reset();
    if (verdict->signal_present)
    {
        mEngine.suspend();
        mState.phase = AleScanPhase::signal_hold;
        mDeadline = now + signal_hold_duration;
    }
}

Status AleScanCoordinator::tick() noexcept
{
    const auto now = mClock.now().monotonic;
    if (mState.phase == AleScanPhase::stopped || mState.phase == AleScanPhase::faulted)
    {
        return Status::success();
    }

    if (mRecoveryDeadline && now >= *mRecoveryDeadline)
    {
        return suspend_and_fail(capture_recovery_timeout);
    }
    if (!mRadio.available())
    {
        return suspend_and_fail({StatusCode::io_error, "ALE scan lost its radio adapter"});
    }

    if (mState.phase == AleScanPhase::tuning)
    {
        return finish_tune();
    }
    const auto health = mCapture.capture_health();
    if (!health.is_ok())
    {
        return suspend_and_fail(health);
    }

    if (mState.phase == AleScanPhase::settling && now >= mDeadline)
    {
        const auto admitted = mCapture.admit_channel(mActiveChannel);
        if (!admitted)
        {
            if (admitted.error().code == StatusCode::busy && mCapture.admission_pending() && now - mDeadline < missing_verdict_timeout)
            {
                return Status::success();
            }
            return fail(admitted.error());
        }

        mState.capture_tag = admitted.value();
        mAdmittedAt = now;
        resume_dwell(now);
    }

    if (mState.phase != AleScanPhase::scanning && mState.phase != AleScanPhase::signal_hold)
    {
        return Status::success();
    }

    check_activity(now);
    if (!mHaveVerdict)
    {
        return now - mAdmittedAt >= missing_verdict_timeout ? suspend_and_fail({StatusCode::timeout, "No settled capture data for an ALE scan verdict"}) : Status::success();
    }

    if (mState.phase == AleScanPhase::signal_hold)
    {
        if (now >= mDeadline)
        {
            resume_dwell(now);
        }
        return Status::success();
    }

    const auto event = mEngine.on_tick(core_milliseconds(now));
    if (event.action != Ale2GScanAction::none && event.action != Ale2GScanAction::listen)
    {
        return suspend_and_fail({StatusCode::internal_error, "Receive-only ALE scan requested a non-listen action"});
    }
    return event.action == Ale2GScanAction::listen && event.channel != mActiveChannel ? step(event.channel) : Status::success();
}

Status AleScanCoordinator::recover_capture() noexcept
{
    if (mState.phase != AleScanPhase::scanning && mState.phase != AleScanPhase::signal_hold)
    {
        return {StatusCode::unavailable, "ALE input recovery requires an automatically scanned channel"};
    }
    const auto now = mClock.now().monotonic;
    if (mRecoveryDeadline && now >= *mRecoveryDeadline)
    {
        return suspend_and_fail(capture_recovery_timeout);
    }
    if (!mRecoveryDeadline)
    {
        mRecoveryDeadline = now + missing_verdict_timeout;
    }

    // Keep the current member and scan order. The normal tune and capture
    // fence prove the channel again; further gaps share this first deadline.
    return step(mActiveChannel);
}

Status AleScanCoordinator::hold() noexcept
{
    if (mState.phase != AleScanPhase::scanning && mState.phase != AleScanPhase::signal_hold && mState.phase != AleScanPhase::manual_hold)
    {
        return {StatusCode::unavailable, "ALE scan hold requires a settled channel"};
    }

    mEngine.suspend();
    mState.phase = AleScanPhase::manual_hold;
    return Status::success();
}

Status AleScanCoordinator::resume() noexcept
{
    if (mState.phase != AleScanPhase::manual_hold)
    {
        return {StatusCode::unavailable, "ALE scan is not manually held"};
    }

    // A hold can begin before the first verdict or last past its deadline.
    // Give the resumed dwell its own window to observe fresh capture.
    const auto now = mClock.now().monotonic;
    mAdmittedAt = now;
    mHaveVerdict = false;
    if (const auto cached = mCapture.activity(); cached && cached->capture_tag == mState.capture_tag)
    {
        mLastActivitySample = std::max(mLastActivitySample, cached->sample_index);
    }
    resume_dwell(now);
    return Status::success();
}

void AleScanCoordinator::observe(const AleReceiveObservation& observation) noexcept
{
    if (mState.phase == AleScanPhase::signal_hold && observation.source == AleSourceKind::live && observation.capture_tag == mState.capture_tag &&
        (observation.kind == AleObservationKind::call || observation.kind == AleObservationKind::sounding))
    {
        resume_dwell(mClock.now().monotonic);
    }
}

Status AleScanCoordinator::stop() noexcept
{
    const auto suspended = mCapture.suspend_samples();
    if (!suspended.is_ok())
    {
        return fail(suspended);
    }

    mEngine.suspend();
    mState = {};
    mRecoveryDeadline.reset();
    return Status::success();
}

} // namespace modem_app
