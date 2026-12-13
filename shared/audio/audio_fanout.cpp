/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_fanout.hpp"

#include "identity.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace modem_app::terminal
{
namespace
{

constexpr std::size_t queue_slots = 2U;

void count(std::uint64_t& total, std::uint64_t amount) noexcept
{
    total += std::min(amount, std::numeric_limits<std::uint64_t>::max() - total);
}

} // namespace

struct AudioFanout::Subscriber
{
    struct Block
    {
        AudioBlockInfo info{};
        std::size_t bytes{};
        std::array<std::byte, audio_block_max_bytes> payload{};
    };

    SubscriptionId id{};
    std::array<Block, queue_slots> blocks{};
    std::size_t head{};
    std::size_t pending{};
    std::optional<AudioDiscontinuity> source_gap{};
    std::uint64_t overflow_frames{};
    bool end_seen{};
    AudioSubscriptionStats stats{};

    void discard_oldest() noexcept
    {
        const auto frames = blocks[head].info.frames;
        count(overflow_frames, frames);
        count(stats.dropped_frames, frames);
        head = (head + 1U) % blocks.size();
        --pending;
    }
};

void AudioFanout::SubscriberDeleter::operator()(Subscriber* subscriber) const noexcept
{
    delete subscriber;
}

AudioFanout::AudioFanout() noexcept = default;
AudioFanout::~AudioFanout() noexcept = default;

void AudioFanout::reset(AudioSourceStamp source, bool source_restarted) noexcept
{
    for (auto& subscriber : mSubscribers)
    {
        subscriber.reset();
    }
    mSource = source;
    mSourceRestarted = source_restarted;
    mNextFrame = 0U;
    mEnd.reset();
}

ModuleResult<SubscriptionId> AudioFanout::attach() noexcept
{
    if (mSource.source == 0U || mEnd)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    const auto slot = std::ranges::find_if(mSubscribers, [](const auto& subscriber) { return !subscriber; });
    if (slot == mSubscribers.end())
    {
        return std::unexpected(ModuleStatus::busy);
    }
    auto subscriber = SubscriberPtr{new (std::nothrow) Subscriber{}};
    if (subscriber == nullptr)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    const SubscriptionId id{detail::issue_identity()};
    if (id.value == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    subscriber->id = id;
    if (mSourceRestarted && mNextFrame == 0U)
    {
        subscriber->source_gap = AudioDiscontinuity{mSource, 0U, std::nullopt, AudioGapReason::source_restart};
    }
    *slot = std::move(subscriber);
    return id;
}

const AudioFanout::Subscriber* AudioFanout::locate(SubscriptionId id) const noexcept
{
    const auto slot = std::ranges::find_if(mSubscribers, [id](const auto& subscriber) { return subscriber && subscriber->id == id; });
    return slot == mSubscribers.end() ? nullptr : slot->get();
}

AudioFanout::Subscriber* AudioFanout::locate(SubscriptionId id) noexcept
{
    const auto slot = std::ranges::find_if(mSubscribers, [id](const auto& subscriber) { return subscriber && subscriber->id == id; });
    return slot == mSubscribers.end() ? nullptr : slot->get();
}

ModuleStatus AudioFanout::detach(SubscriptionId id) noexcept
{
    const auto slot = std::ranges::find_if(mSubscribers, [id](const auto& subscriber) { return subscriber && subscriber->id == id; });
    if (slot == mSubscribers.end())
    {
        return ModuleStatus::stale;
    }
    slot->reset();
    return ModuleStatus::ok;
}

ModuleStatus AudioFanout::skip_pending(SubscriptionId id) noexcept
{
    auto* subscriber = locate(id);
    if (subscriber == nullptr)
    {
        return ModuleStatus::stale;
    }
    subscriber->head = 0U;
    subscriber->pending = 0U;
    subscriber->source_gap.reset();
    subscriber->overflow_frames = 0U;
    return ModuleStatus::ok;
}

ModuleStatus AudioFanout::publish(const AudioCaptureResult& capture, std::span<const std::byte> payload) noexcept
{
    if (mSource.source == 0U || mEnd)
    {
        return ModuleStatus::unavailable;
    }
    if (const auto* block = std::get_if<AudioBlockInfo>(&capture))
    {
        const auto frame_bytes = static_cast<std::size_t>(block->format.channels) * (block->format.container_bits / 8U);
        if (block->source != mSource || block->first_frame != mNextFrame || block->frames == 0U ||
            frame_bytes == 0U || payload.size() > audio_block_max_bytes || payload.size() % frame_bytes != 0U ||
            payload.size() / frame_bytes != block->frames || block->frames > std::numeric_limits<std::uint64_t>::max() - mNextFrame)
        {
            return ModuleStatus::invalid;
        }
        for (auto& subscriber : mSubscribers)
        {
            if (!subscriber)
            {
                continue;
            }
            if (subscriber->pending == queue_slots)
            {
                subscriber->discard_oldest();
            }
            auto& next = subscriber->blocks[(subscriber->head + subscriber->pending) % queue_slots];
            next.info = *block;
            next.bytes = payload.size();
            std::ranges::copy(payload, next.payload.begin());
            ++subscriber->pending;
        }
        mNextFrame += block->frames;
        return ModuleStatus::ok;
    }

    if (!payload.empty())
    {
        return ModuleStatus::invalid;
    }
    if (const auto* gap = std::get_if<AudioDiscontinuity>(&capture))
    {
        if (gap->source.session != mSource.session || gap->source.source != mSource.source ||
            mSource.epoch == std::numeric_limits<std::uint64_t>::max() || gap->source.epoch != mSource.epoch + 1U)
        {
            return ModuleStatus::stale;
        }
        for (auto& subscriber : mSubscribers)
        {
            if (!subscriber)
            {
                continue;
            }
            while (subscriber->pending != 0U)
            {
                subscriber->discard_oldest();
            }
            const bool coalesced = subscriber->source_gap.has_value();
            subscriber->source_gap = *gap;
            if (coalesced)
            {
                subscriber->source_gap->lost_frames.reset();
            }
        }
        mSource = gap->source;
        mNextFrame = gap->next_frame;
    }
    else if (const auto* end = std::get_if<AudioEnd>(&capture))
    {
        if (end->source != mSource || end->end_frame != mNextFrame)
        {
            return ModuleStatus::stale;
        }
        mEnd = *end;
    }
    return ModuleStatus::ok;
}

ModuleResult<AudioCaptureResult> AudioFanout::take(SubscriptionId id, std::span<std::byte> output) noexcept
{
    auto* subscriber = locate(id);
    if (subscriber == nullptr)
    {
        return std::unexpected(ModuleStatus::stale);
    }
    if (subscriber->source_gap)
    {
        const auto gap = *subscriber->source_gap;
        subscriber->source_gap.reset();
        count(subscriber->stats.gap_events, 1U);
        return gap;
    }
    if (subscriber->overflow_frames != 0U)
    {
        const auto next_frame = subscriber->pending == 0U ? mNextFrame : subscriber->blocks[subscriber->head].info.first_frame;
        const AudioDiscontinuity gap{mSource, next_frame, subscriber->overflow_frames, AudioGapReason::subscriber_overflow};
        subscriber->overflow_frames = 0U;
        count(subscriber->stats.gap_events, 1U);
        return gap;
    }
    if (subscriber->pending != 0U)
    {
        const auto& block = subscriber->blocks[subscriber->head];
        if (output.size() < block.bytes)
        {
            return std::unexpected(ModuleStatus::invalid);
        }
        std::ranges::copy(std::span<const std::byte>{block.payload}.first(block.bytes), output.begin());
        const auto info = block.info;
        subscriber->head = (subscriber->head + 1U) % queue_slots;
        --subscriber->pending;
        count(subscriber->stats.delivered_frames, info.frames);
        return info;
    }
    if (mEnd && !subscriber->end_seen)
    {
        subscriber->end_seen = true;
        return *mEnd;
    }
    return AudioPending{};
}

ModuleResult<AudioSubscriptionStats> AudioFanout::stats(SubscriptionId id) const noexcept
{
    const auto* subscriber = locate(id);
    return subscriber == nullptr ? ModuleResult<AudioSubscriptionStats>{std::unexpected(ModuleStatus::stale)} : subscriber->stats;
}

} // namespace modem_app::terminal
