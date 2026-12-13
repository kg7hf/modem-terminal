/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"

#include <array>
#include <memory>

namespace modem_app::terminal
{

struct AudioSubscriptionStats
{
    std::uint64_t delivered_frames{};
    std::uint64_t dropped_frames{};
    std::uint64_t gap_events{};
};

// Only the serialized host owner reads the source and accesses these queues.
// Consumers receive copied events and bytes. No consumer code runs in publish.
class AudioFanout final
{
public:
    AudioFanout() noexcept;
    ~AudioFanout() noexcept;
    AudioFanout(const AudioFanout&) = delete;
    AudioFanout& operator=(const AudioFanout&) = delete;

    void reset(AudioSourceStamp source = {}, bool source_restarted = false) noexcept;
    [[nodiscard]] ModuleResult<SubscriptionId> attach() noexcept;
    [[nodiscard]] ModuleStatus detach(SubscriptionId id) noexcept;
    // A receiver intentionally skipped an RF interval in its own subscription.
    [[nodiscard]] ModuleStatus skip_pending(SubscriptionId id) noexcept;
    [[nodiscard]] ModuleStatus publish(const AudioCaptureResult& capture, std::span<const std::byte> payload) noexcept;
    [[nodiscard]] ModuleResult<AudioCaptureResult> take(SubscriptionId id, std::span<std::byte> output) noexcept;
    [[nodiscard]] ModuleResult<AudioSubscriptionStats> stats(SubscriptionId id) const noexcept;

private:
    struct Subscriber;
    struct SubscriberDeleter
    {
        void operator()(Subscriber* subscriber) const noexcept;
    };
    using SubscriberPtr = std::unique_ptr<Subscriber, SubscriberDeleter>;
    [[nodiscard]] Subscriber* locate(SubscriptionId id) noexcept;
    [[nodiscard]] const Subscriber* locate(SubscriptionId id) const noexcept;

    std::array<SubscriberPtr, audio_max_subscribers> mSubscribers{};
    AudioSourceStamp mSource{};
    bool mSourceRestarted{};
    std::uint64_t mNextFrame{};
    std::optional<AudioEnd> mEnd{};
};

} // namespace modem_app::terminal
