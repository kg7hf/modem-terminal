/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/host_records.hpp"

#include <array>
#include <cstddef>

namespace modem_app::terminal
{

enum class SubscriptionDelivery : std::uint8_t
{
    observation,
    required_completion
};

// All methods are serialized by the same host owner, including delivery and
// detach. Consumers own copies, and never execute inside admission/dispatch.
// Ordinary admission reserves a work slot and a final outcome slot. A
// dedicated Stop slot in each table remains available at ordinary saturation.
class SessionHost
{
public:
    static constexpr std::size_t command_capacity = 8U;
    static constexpr std::size_t completion_capacity = 16U;
    static constexpr std::size_t subscription_capacity = 4U;
    static constexpr std::size_t observation_capacity = 8U;

    SessionHost() noexcept = default;
    SessionHost(const SessionHost&) = delete;
    SessionHost& operator=(const SessionHost&) = delete;
    SessionHost(SessionHost&&) = delete;
    SessionHost& operator=(SessionHost&&) = delete;
    ~SessionHost() noexcept = default;

    [[nodiscard]] ModuleResult<SessionStamp> configure() noexcept;
    [[nodiscard]] ModuleResult<RequestToken> submit(SessionStamp session, std::uint64_t request, Command command) noexcept;
    [[nodiscard]] ModuleResult<Work> take_work() noexcept;
    [[nodiscard]] ModuleStatus cancel(RequestToken token) noexcept;
    [[nodiscard]] ModuleStatus commit(RequestToken token) noexcept;
    [[nodiscard]] bool cancellation_requested(RequestToken token) const noexcept;
    [[nodiscard]] ModuleStatus complete(RequestToken token, Outcome outcome, ModuleStatus status) noexcept;
    [[nodiscard]] ModuleStatus defer_stop(RequestToken token, ModuleStatus failure) noexcept;
    [[nodiscard]] ModuleStatus retry_stop(RequestToken token) noexcept;
    [[nodiscard]] ModuleStatus report_fault(SessionStamp session, ModuleStatus fault) noexcept;

    [[nodiscard]] ModuleResult<SubscriptionId> subscribe(SubscriptionDelivery delivery) noexcept;
    [[nodiscard]] ModuleStatus detach(SubscriptionId subscription) noexcept;
    [[nodiscard]] ModuleResult<HostSnapshot> poll_observation(SubscriptionId subscription) noexcept;
    [[nodiscard]] ModuleResult<ObservationResync> resync(SubscriptionId subscription) noexcept;
    [[nodiscard]] ModuleResult<Completion> poll_completion() noexcept; // Required owner channel.
    [[nodiscard]] ModuleResult<Completion> poll_completion(SubscriptionId subscription) noexcept;
    [[nodiscard]] HostSnapshot snapshot() const noexcept { return mSnapshot; }
    [[nodiscard]] ActionAvailability action(CommandKind action) const noexcept;

private:
    static constexpr std::size_t stop_slot = command_capacity;
    static constexpr std::size_t stop_completion = completion_capacity;
    static constexpr std::size_t no_work = command_capacity + 1U;
    static constexpr std::uint32_t owner_bit = 1U;

    struct Pending
    {
        Work work{};
        std::size_t completion_slot{};
        bool cancel_requested{};
        bool committed{};
    };

    struct Delivery
    {
        Completion completion{};
        std::uint32_t recipients{};
        bool terminal{};
    };

    struct Subscriber
    {
        SubscriptionId id{};
        SubscriptionDelivery delivery{};
        std::array<HostSnapshot, observation_capacity> observations{};
        std::size_t head{};
        std::size_t count{};
        std::uint64_t lost{};
    };

    [[nodiscard]] std::size_t locate_work(RequestToken token) const noexcept;
    [[nodiscard]] std::size_t locate_subscription(SubscriptionId id) const noexcept;
    [[nodiscard]] std::uint32_t completion_recipients() const noexcept;
    [[nodiscard]] ModuleResult<Completion> consume_completion(std::uint32_t recipient) noexcept;
    [[nodiscard]] std::uint64_t next_sequence() noexcept;
    void publish() noexcept;
    void finish(std::size_t index, Outcome outcome, ModuleStatus status) noexcept;
    void cancel_uncommitted() noexcept;

    std::array<Pending, command_capacity + 1U> mPending{};
    std::array<Delivery, completion_capacity + 1U> mDeliveries{};
    std::array<Subscriber, subscription_capacity> mSubscribers{};
    HostSnapshot mSnapshot{};
    std::uint64_t mLastRequest{};
    std::uint64_t mSequence{};
    std::size_t mExecuting{no_work};
};

} // namespace modem_app::terminal
