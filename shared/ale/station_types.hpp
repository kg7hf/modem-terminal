/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The small value types and the clock that every ALE station part shares.
//
// 50K view: the scan, link and playback parts of the station talk in these
// plain values. They live apart from the receive service so a build that has
// no host session, no threads and no files can still use the station parts.
//
// Detailed view: this header holds only standard-library types and the core's
// status types. It is included by shared/ale/receive_service.hpp, which keeps
// the host session and the receive service itself. Nothing here was changed
// when it moved: the names, layouts and the namespace are those the receive
// service always had.
//
// 5th-grade view: these are the labels and the wall clock that every helper in
// the station kit uses. The kit needs them even when the rest of the toolbox
// is left at home.

#include "modem/common/status.hpp"
#include "shared/ale/received_frame.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace modem_app
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

// The same alias shared/host/host_session.hpp declares; a repeated alias for
// one type is allowed.
using HostSessionId = std::uint64_t;

enum class AleSourceKind : std::uint8_t
{
    replay,
    live
};

using AleConfigurationGeneration = std::uint64_t;
inline constexpr std::size_t ale_max_address_characters = 15U; // 2G individual address
inline constexpr std::size_t ale_input_identity_capacity = 256U;
inline constexpr std::size_t ale_channel_identity_capacity = 64U;
using AleAddressText = std::array<char, ale_max_address_characters + 1U>;
using AleInputIdentity = std::array<char, ale_input_identity_capacity>;
using AleChannelIdentity = std::array<char, ale_channel_identity_capacity>;

struct AleReceiveEpoch
{
    HostSessionId session{};
    AleConfigurationGeneration generation{};
    friend constexpr bool operator==(AleReceiveEpoch, AleReceiveEpoch) noexcept = default;
};

struct AleSamplePosition
{
    std::uint64_t segment{};
    std::uint64_t sample_index{};
};

struct AleObservationTime
{
    std::chrono::steady_clock::time_point monotonic{};
    std::optional<std::chrono::system_clock::time_point> utc{};
};

enum class AleObservationKind : std::uint8_t
{
    sounding,
    call,
    partial_frame,
    discontinuity
};

enum class AleObservationOrigin : std::uint8_t
{
    injected,
    decoded
};

struct AleReceiveObservation
{
    AleReceiveEpoch epoch{};
    std::uint64_t sequence{};
    AleObservationKind kind{};
    AleObservationOrigin origin{};
    AleSourceKind source{};
    AleSamplePosition position{};
    AleObservationTime time{};
    AleAddressText own_address{};
    AleAddressText origin_address{};
    AleAddressText destination_address{};
    AleInputIdentity input_identity{};
    AleChannelIdentity channel_identity{};
    std::optional<std::uint64_t> declared_frequency_hz{};
    std::optional<std::uint64_t> confirmed_frequency_hz{};
    std::optional<AleReceivedFrameDetails> frame{};
    std::uint64_t capture_tag{};
};

class AleReceiveClock
{
public:
    AleReceiveClock(const AleReceiveClock&) = delete;
    AleReceiveClock& operator=(const AleReceiveClock&) = delete;
    AleReceiveClock(AleReceiveClock&&) = delete;
    AleReceiveClock& operator=(AleReceiveClock&&) = delete;

    // Called on the producer path. Must be bounded, nonblocking and allocation-free.
    [[nodiscard]] virtual AleObservationTime now() const noexcept = 0;

protected:
    AleReceiveClock() noexcept = default;
    ~AleReceiveClock() = default;
};

} // namespace modem_app
