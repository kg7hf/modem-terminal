/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/replay_input.hpp"

#include <array>
#include <chrono>
#include <span>

namespace modem_app
{
namespace
{
using namespace std::chrono_literals;
constexpr auto replay_block_duration = 10ms;
constexpr std::size_t replay_block_samples = AleReceiveDecoder::sample_rate_hz / 100U; // 100 × 10 ms per second
static_assert(replay_block_samples <= AleReceiveDecoder::maximum_input_samples);
} // namespace

AleReplayInput::~AleReplayInput() noexcept
{
    if (const auto stopped = stop_and_drain(); !stopped.is_ok())
    {
        ::modem::common::critical_error(stopped);
    }
}

Status AleReplayInput::set_file(const std::filesystem::path& path, AleReplayPacing pacing) noexcept
{
    if (mWorker.joinable())
    {
        return {StatusCode::busy, "Stop ALE replay before selecting a file"};
    }

    if (path.empty())
    {
        return {StatusCode::invalid_argument, "ALE replay needs a WAV path"};
    }

    mPath = path;
    mPacing = pacing;
    const std::lock_guard lock{mStateMutex};
    mSnapshot = {.phase = AleReplayPhase::ready};
    return Status::success();
}

Status AleReplayInput::set_paused(bool paused) noexcept
{
    {
        const std::lock_guard lock{mStateMutex};
        if (mSnapshot.phase != AleReplayPhase::running && mSnapshot.phase != AleReplayPhase::paused)
        {
            return {StatusCode::unavailable, "No active ALE replay to pause or resume"};
        }

        mSnapshot.phase = paused ? AleReplayPhase::paused : AleReplayPhase::running;
    }

    mWake.notify_one();
    return Status::success();
}

AleReplaySnapshot AleReplayInput::replay_snapshot() const noexcept
{
    const std::lock_guard lock{mStateMutex};
    return mSnapshot;
}

Status AleReplayInput::start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept
{
    if (mWorker.joinable() || profile.source != AleSourceKind::replay || mPath.empty())
    {
        return {StatusCode::invalid_argument, "Select a WAV file and apply a replay profile before starting"};
    }

    const auto opened = mFile.open_mono_wav(mPath, AleReceiveDecoder::sample_rate_hz);
    if (!opened)
    {
        const std::lock_guard lock{mStateMutex};
        mSnapshot = {.phase = AleReplayPhase::faulted, .error = opened.error()};
        return opened.error();
    }

    const auto decoder = mDecoder.open(epoch, sink, epoch.session);
    if (!decoder.is_ok())
    {
        const std::lock_guard lock{mStateMutex};
        mSnapshot = {.phase = AleReplayPhase::faulted, .error = decoder};
        return decoder;
    }

    {
        const std::lock_guard lock{mStateMutex};
        mStopRequested = false;
        mSnapshot = {.phase = AleReplayPhase::running, .total_samples = opened.value().sample_count, .sample_rate_hz = opened.value().sample_rate_hz};
    }

    // Match the native host task's no-exception policy on thread resource exhaustion.
    mWorker = std::thread{[this]() noexcept { run(); }};
    return Status::success();
}

Status AleReplayInput::stop_and_drain() noexcept
{
    if (mWorker.joinable())
    {
        {
            const std::lock_guard lock{mStateMutex};
            mStopRequested = true;
        }
        mWake.notify_one();
        mWorker.join();
    }

    return mFile.close();
}

void AleReplayInput::finish(AleReplayPhase phase, Status status) noexcept
{
    const auto finished = mDecoder.finish();
    if (status.is_ok() && !finished.is_ok())
    {
        status = finished;
        phase = AleReplayPhase::faulted;
    }

    const std::lock_guard lock{mStateMutex};
    mSnapshot.phase = phase;
    mSnapshot.error = status;
}

// 50K view: Move bounded WAV blocks through the same decoder used by live input.
// Detailed view: The worker checks pause and Stop between reads and uses pacing
// only to delay the next block. The decoder's clock advances from consumed data.
// 5th-grade view: Read every sample once, even when the person pauses playback.
void AleReplayInput::run() noexcept
{
    std::array<float, replay_block_samples> samples{};
    for (;;)
    {
        {
            std::unique_lock lock{mStateMutex};
            mWake.wait(lock, [this]() noexcept { return mStopRequested || mSnapshot.phase != AleReplayPhase::paused; });
            if (mStopRequested)
            {
                break;
            }
        }

        const auto read = mFile.read(samples);
        if (!read)
        {
            finish(AleReplayPhase::faulted, read.error());
            return;
        }

        const auto consumed = mDecoder.process_audio(std::span{samples}.first(read.value()));
        if (!consumed.is_ok())
        {
            finish(AleReplayPhase::faulted, consumed);
            return;
        }

        bool eof = false;
        {
            std::unique_lock lock{mStateMutex};
            mSnapshot.processed_samples += read.value();
            eof = mSnapshot.processed_samples == mSnapshot.total_samples;
            if (!eof && mPacing == AleReplayPacing::realtime)
            {
                mWake.wait_for(lock, replay_block_duration, [this]() noexcept { return mStopRequested || mSnapshot.phase == AleReplayPhase::paused; });
            }
        }

        if (eof)
        {
            finish(AleReplayPhase::eof);
            return;
        }
    }

    finish(AleReplayPhase::cancelled);
}

} // namespace modem_app
