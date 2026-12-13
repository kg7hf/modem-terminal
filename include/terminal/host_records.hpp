/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/status.hpp"

#include <cstdint>

namespace modem_app::terminal
{

struct SessionStamp
{
    std::uint64_t session{};
    std::uint64_t generation{};
    friend constexpr bool operator==(SessionStamp, SessionStamp) noexcept = default;
};

struct RequestToken
{
    SessionStamp session{};
    std::uint64_t request{};
    friend constexpr bool operator==(RequestToken, RequestToken) noexcept = default;
};

struct SubscriptionId
{
    std::uint64_t value{};
    friend constexpr bool operator==(SubscriptionId, SubscriptionId) noexcept = default;
};

enum class CommandKind : std::uint8_t
{
    start,
    tune,
    stop
};

struct Command
{
    CommandKind kind{};
    std::uint64_t frequency_hz{};
    std::uint32_t mode{};
};

struct Work
{
    RequestToken token{};
    Command command{};
};

enum class Outcome : std::uint8_t
{
    completed,
    cancelled,
    failed
};

struct Completion
{
    Work work{};
    Outcome outcome{};
    ModuleStatus status{};
    std::uint64_t sequence{};
};

enum class Phase : std::uint8_t
{
    idle,
    configured,
    starting,
    active,
    stopping,
    stopped,
    faulted
};

struct HostSnapshot
{
    SessionStamp session{};
    Phase phase{Phase::idle};
    ModuleStatus fault{ModuleStatus::ok};
    std::uint64_t sequence{};
    bool stop_retry_required{};
};

// Permission to submit this action at the sampled state. Admission can still
// return busy if queue credit is exhausted before the actual submission.
struct ActionAvailability
{
    CommandKind action{};
    ModuleStatus status{};
};

struct ObservationResync
{
    HostSnapshot snapshot{};
    std::uint64_t observations_lost{};
};

} // namespace modem_app::terminal
