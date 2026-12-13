/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_tx_tap.hpp"

#include <algorithm>
#include <limits>

namespace modem_app::terminal
{

ModuleResult<AudioInputSnapshot> AudioTxTap::begin(AudioSourceStamp source, const AudioFormat& format) noexcept
{
    if (held())
    {
        return std::unexpected(ModuleStatus::busy);
    }
    if (source.session.session == 0U || source.session.generation == 0U || source.source == 0U || source.epoch == 0U ||
        format.channels == 0U || format.channels > audio_max_channels || format.sample_rate_hz == 0U ||
        format.container_bits == 0U || format.container_bits % 8U != 0U)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    mInput = {};
    mInput.source = source;
    mInput.actual_format = format;
    mInput.phase = AudioStreamPhase::running;
    mFanout.reset(source);
    mBurstCount = 0U;
    mBegunToken.reset();
    mPartial = false;
    mState = State::observing;
    return mInput;
}

AudioTxBurst* AudioTxTap::find(AudioPlaybackToken token) noexcept
{
    auto entries = std::span{mBursts}.first(mBurstCount);
    const auto found = std::ranges::find(entries, token, &AudioTxBurst::token);
    return found == entries.end() ? nullptr : &*found;
}

void AudioTxTap::began(AudioPlaybackToken token, std::uint64_t monotonic_ns) noexcept
{
    if (mState == State::observing && token.session == mInput.source.session && token.stream == mInput.source.source)
    {
        mBegunToken = token;
        mBeginMonotonicNs = monotonic_ns;
    }
}

void AudioTxTap::accepted(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes,
                          std::uint64_t monotonic_ns) noexcept
{
    if (mState != State::observing)
    {
        return;
    }
    const auto& format = *mInput.actual_format;
    const auto frame_bytes = static_cast<std::size_t>(format.channels) * (format.container_bits / 8U);
    const auto frames = bytes.size() / frame_bytes;
    auto* burst = find(token);
    if (token.session != mInput.source.session || token.stream != mInput.source.source || token.request == 0U ||
        bytes.empty() || bytes.size() > audio_block_max_bytes || bytes.size() % frame_bytes != 0U ||
        frames > std::numeric_limits<std::uint64_t>::max() - mInput.next_frame ||
        frames > std::numeric_limits<std::uint64_t>::max() - first_frame ||
        (burst != nullptr && (first_frame != burst->playback_first_frame + burst->accepted_frames ||
                              burst->observation_first_frame + burst->accepted_frames != mInput.next_frame)) ||
        (burst == nullptr && mBurstCount == mBursts.size()))
    {
        end(true);
        return;
    }
    const AudioBlockInfo block{mInput.source, format, mInput.next_frame, static_cast<std::uint32_t>(frames)};
    if (mFanout.publish(block, bytes) != ModuleStatus::ok)
    {
        end(true);
        return;
    }
    if (burst == nullptr)
    {
        burst = &mBursts[mBurstCount++];
        *burst = {};
        burst->token = token;
        burst->playback_first_frame = first_frame;
        burst->observation_first_frame = mInput.next_frame;
        burst->first_accepted_monotonic_ns = monotonic_ns;
        if (mBegunToken && *mBegunToken == token)
        {
            burst->begin_monotonic_ns = mBeginMonotonicNs;
        }
    }
    burst->accepted_frames += frames;
    burst->last_accepted_monotonic_ns = monotonic_ns;
    mInput.next_frame += frames;
    mInput.captured_through_frame = mInput.next_frame;
    mInput.delivered_frames = mInput.next_frame;
}

void AudioTxTap::finished(AudioPlaybackToken token, std::uint64_t end_frame, std::uint64_t monotonic_ns) noexcept
{
    if (mState == State::observing)
    {
        if (auto* burst = find(token); burst != nullptr && !burst->declared_end_frame)
        {
            burst->declared_end_frame = end_frame;
            burst->finish_monotonic_ns = monotonic_ns;
        }
    }
}

void AudioTxTap::progressed(const AudioPlaybackProgress& progress, std::uint64_t monotonic_ns) noexcept
{
    if (mState != State::observing)
    {
        return;
    }
    if (auto* burst = find(progress.token); burst != nullptr)
    {
        burst->progress = progress;
        burst->progress_monotonic_ns = monotonic_ns;
        auto outcome = AudioTxBurstOutcome::pending;
        if (progress.phase == AudioPlaybackPhase::played)
        {
            outcome = AudioTxBurstOutcome::played;
        }
        else if (progress.phase == AudioPlaybackPhase::cancelled)
        {
            outcome = AudioTxBurstOutcome::aborted;
        }
        else if (progress.phase == AudioPlaybackPhase::faulted)
        {
            outcome = AudioTxBurstOutcome::faulted;
        }
        if (outcome != AudioTxBurstOutcome::pending && burst->outcome == AudioTxBurstOutcome::pending)
        {
            burst->outcome = outcome;
            burst->outcome_monotonic_ns = monotonic_ns;
        }
    }
}

void AudioTxTap::aborted(AudioPlaybackToken token, std::uint64_t monotonic_ns) noexcept
{
    if (mState == State::observing)
    {
        if (auto* burst = find(token); burst != nullptr && burst->outcome == AudioTxBurstOutcome::pending)
        {
            burst->outcome = AudioTxBurstOutcome::aborted;
            burst->outcome_monotonic_ns = monotonic_ns;
        }
    }
}

void AudioTxTap::end(bool interrupted) noexcept
{
    if (mState != State::observing)
    {
        return;
    }
    mPartial = interrupted;
    const auto status = mFanout.publish(AudioEnd{mInput.source, mInput.next_frame}, {});
    mPartial = mPartial || status != ModuleStatus::ok;
    mInput.phase = AudioStreamPhase::eof;
    mState = State::frozen;
}

ModuleStatus AudioTxTap::release() noexcept
{
    if (mState == State::observing)
    {
        return ModuleStatus::busy;
    }
    mFanout.reset();
    mInput = {};
    mBurstCount = 0U;
    mBegunToken.reset();
    mPartial = false;
    mState = State::idle;
    return ModuleStatus::ok;
}

} // namespace modem_app::terminal
