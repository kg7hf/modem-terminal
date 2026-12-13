/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace modem_app
{

// ============================================================================
// Per-channel noise baseline cache for the estimated tone S/N (one live
// receive session, never persisted). When the scan lands on a channel whose
// sounding is already in progress, the receiver has no quiet of its own to
// measure against; a fresh quiet baseline learned on an earlier visit to the
// same confirmed frequency, under the same known capture context, stands in.
//
// - An entry is the core's device-independent quiet measurement plus the
//   monotonic time its quiet was actually observed. That time is kept as it
//   was learned: a revisit that learns nothing new never makes it younger.
// - Lookup is exact: the same confirmed RX frequency and the same software RX
//   input level. Nothing else about the capture path is known here (Radio
//   mode, filter and AGC are not read back), so the figure stays an estimated
//   S/N, never a calibrated one.
// - An entry older than maximum_age is refused and dropped.
// - clear() on every known capture or configuration change.
// ============================================================================

struct AleBaselineMeasurement
{
    double mean_block_power{};    // the core's mean quiet 8 ms block power
    std::uint32_t quiet_blocks{}; // the quiet evidence behind it; 0 = none
};

struct AleBaselineKey
{
    std::uint64_t frequency_hz{};
    std::uint32_t input_level{};
    friend bool operator==(const AleBaselineKey&, const AleBaselineKey&) = default;
};

class AleBaselineCache
{
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds maximum_age{120};
    static constexpr std::size_t capacity = 32U;

    struct Seed
    {
        AleBaselineMeasurement measurement{};
        Clock::duration age{}; // since its quiet was observed, time away included
    };

    // Keeps a quiet measurement observed at observed_at. Refused without a
    // frequency or evidence, and never replaces a newer observation for the
    // same key. A full cache drops its oldest observation.
    void store(const AleBaselineKey& key, const AleBaselineMeasurement& measurement, Clock::time_point observed_at) noexcept;
    // The fresh entry for exactly this key, or nothing. An expired entry is dropped.
    [[nodiscard]] std::optional<Seed> lookup(const AleBaselineKey& key, Clock::time_point now) noexcept;
    void clear() noexcept { mCount = 0U; }
    [[nodiscard]] std::size_t size() const noexcept { return mCount; }

private:
    struct Entry
    {
        AleBaselineKey key{};
        AleBaselineMeasurement measurement{};
        Clock::time_point observed_at{};
    };
    void erase(std::size_t index) noexcept;

    std::array<Entry, capacity> mEntries{};
    std::size_t mCount{};
};

} // namespace modem_app
