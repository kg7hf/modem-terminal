/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "baseline_cache.hpp"

namespace modem_app
{

void AleBaselineCache::store(const AleBaselineKey& key, const AleBaselineMeasurement& measurement, Clock::time_point observed_at) noexcept
{
    if (key.frequency_hz == 0U || measurement.quiet_blocks == 0U || !(measurement.mean_block_power > 0.0))
    {
        return;
    }
    for (std::size_t index = 0U; index < mCount; ++index)
    {
        auto& entry = mEntries[index];
        if (entry.key == key)
        {
            if (observed_at > entry.observed_at)
            {
                entry.measurement = measurement;
                entry.observed_at = observed_at;
            }
            return;
        }
    }
    if (mCount == mEntries.size())
    {
        std::size_t oldest = 0U;
        for (std::size_t index = 1U; index < mCount; ++index)
        {
            if (mEntries[index].observed_at < mEntries[oldest].observed_at)
            {
                oldest = index;
            }
        }
        erase(oldest);
    }
    mEntries[mCount++] = {key, measurement, observed_at};
}

std::optional<AleBaselineCache::Seed> AleBaselineCache::lookup(const AleBaselineKey& key, Clock::time_point now) noexcept
{
    for (std::size_t index = 0U; index < mCount; ++index)
    {
        const auto& entry = mEntries[index];
        if (!(entry.key == key))
        {
            continue;
        }
        const auto age = now - entry.observed_at;
        if (age < Clock::duration::zero() || age > maximum_age)
        {
            erase(index);
            return std::nullopt;
        }
        return Seed{entry.measurement, age};
    }
    return std::nullopt;
}

void AleBaselineCache::erase(std::size_t index) noexcept
{
    mEntries[index] = mEntries[mCount - 1U];
    --mCount;
}

} // namespace modem_app
