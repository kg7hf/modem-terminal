/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_monitor.hpp"

#include "pcm16.hpp"

#include <algorithm>
#include <limits>

namespace modem_app::terminal
{

bool AudioMonitor::compatible(const AudioFormat& input, const AudioFormat& output) noexcept
{
    return input == output && input.encoding == AudioEncoding::signed_pcm &&
           input.container_bits == 16U && input.valid_bits == 16U && input.channels != 0U;
}

ModuleStatus AudioMonitor::start(NativeAudioSession& session, const AudioFormat& format) noexcept
{
    const auto& endpoints = session.endpoints();
    if (mToken)
    {
        return ModuleStatus::busy;
    }
    if (!endpoints.actual_monitor || !compatible(format, endpoints.actual_monitor->format))
    {
        return ModuleStatus::unsupported;
    }
    const auto token = session.begin_playback(endpoints.monitor_stream);
    if (!token)
    {
        return token.error();
    }
    reset();
    mToken = *token;
    mFormat = format;
    mProgress = AudioPlaybackProgress{.token = *token};
    return ModuleStatus::ok;
}

ModuleStatus AudioMonitor::stop(NativeAudioSession& session) noexcept
{
    if (mToken)
    {
        if (const auto status = session.abort_playback(*mToken); status != ModuleStatus::ok)
        {
            return status;
        }
    }
    reset();
    return ModuleStatus::ok;
}

void AudioMonitor::reset() noexcept
{
    mToken.reset();
    mProgress.reset();
    mNextFrame = 0U;
    mPendingBytes = 0U;
    mPendingFrames = 0U;
    mEof = false;
    mDeclaredEnd = false;
}

void AudioMonitor::set_volume(std::uint8_t percent, bool muted) noexcept
{
    mVolume = std::min(percent, static_cast<std::uint8_t>(100U));
    mMuted = muted;
}

ModuleStatus AudioMonitor::accept(const AudioCaptureResult& result) noexcept
{
    if (!needs_input())
    {
        return ModuleStatus::busy;
    }
    const auto* block = std::get_if<AudioBlockInfo>(&result);
    if (block == nullptr)
    {
        mEof = std::holds_alternative<AudioEnd>(result);
        return ModuleStatus::ok;
    }
    const auto frame_bytes = static_cast<std::size_t>(mFormat.channels) * 2U;
    if (block->format != mFormat || block->frames == 0U || block->frames > mSamples.size() / frame_bytes ||
        block->frames > std::numeric_limits<std::uint64_t>::max() - mNextFrame)
    {
        return ModuleStatus::invalid;
    }

    mPendingFrames = block->frames;
    mPendingBytes = mPendingFrames * frame_bytes;
    if (mMuted)
    {
        std::ranges::fill(std::span{mSamples}.first(mPendingBytes), std::byte{});
    }
    else if (mVolume != 100U)
    {
        const auto low = mFormat.byte_order == AudioByteOrder::little_endian ? 0U : 1U;
        const auto high = 1U - low;
        for (std::size_t offset = 0U; offset < mPendingBytes; offset += 2U)
        {
            const auto signed_sample = pcm16_sample(mSamples[offset + low], mSamples[offset + high]);
            const auto scaled = static_cast<std::uint16_t>((signed_sample * mVolume) / 100);
            mSamples[offset + low] = static_cast<std::byte>(scaled & 0xffU);
            mSamples[offset + high] = static_cast<std::byte>(scaled >> 8U);
        }
    }
    return ModuleStatus::ok;
}

ModuleStatus AudioMonitor::step(NativeAudioSession& session) noexcept
{
    if (!mToken)
    {
        return ModuleStatus::unavailable;
    }
    if (mPendingBytes != 0U)
    {
        const auto submitted = session.submit_playback(*mToken, mNextFrame, std::span<const std::byte>{mSamples}.first(mPendingBytes));
        if (submitted != ModuleStatus::ok && submitted != ModuleStatus::busy)
        {
            return submitted;
        }
        if (submitted == ModuleStatus::ok)
        {
            mNextFrame += mPendingFrames;
            mPendingFrames = 0U;
            mPendingBytes = 0U;
        }
    }
    if (mEof && !mDeclaredEnd)
    {
        const auto ended = session.finish_playback(*mToken, mNextFrame);
        if (ended != ModuleStatus::ok && ended != ModuleStatus::busy)
        {
            return ended;
        }
        mDeclaredEnd = ended == ModuleStatus::ok;
    }
    const auto progress = session.playback_progress(*mToken);
    if (!progress)
    {
        return progress.error();
    }
    mProgress = *progress;
    if (progress->phase == AudioPlaybackPhase::faulted || progress->phase == AudioPlaybackPhase::cleanup_pending)
    {
        return progress->fault == ModuleStatus::ok ? ModuleStatus::failed : progress->fault;
    }
    if (progress->phase == AudioPlaybackPhase::played)
    {
        mToken.reset();
    }
    return ModuleStatus::ok;
}

} // namespace modem_app::terminal
