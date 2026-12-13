/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Per-channel noise baseline cache, pure (monotonic time points only).
#include "shared/ale/baseline_cache.hpp"

#include <catch2/catch_test_macros.hpp>

namespace modem_test
{
namespace
{

using namespace modem_app;
using namespace std::chrono_literals;
using Clock = AleBaselineCache::Clock;

const auto t0 = Clock::time_point{} + 10h;
constexpr AleBaselineKey channel_a{7102000U, 10000U};
constexpr AleBaselineKey channel_b{14109000U, 10000U};

TEST_CASE("A scan round keeps each channel's own quiet baseline and its true age", "[ale-baseline-cache]")
{
    AleBaselineCache cache;
    // Quiet on A observed at t0, then B, then back on A 20 s later.
    cache.store(channel_a, {2.0e-6, 64U}, t0);
    cache.store(channel_b, {9.0e-6, 48U}, t0 + 10s);
    const auto back_on_a = cache.lookup(channel_a, t0 + 20s);
    REQUIRE(back_on_a.has_value());
    CHECK(back_on_a->measurement.mean_block_power == 2.0e-6); // A's own, never B's
    CHECK(back_on_a->measurement.quiet_blocks == 64U);
    CHECK(back_on_a->age == 20s);

    // A revisit that learned nothing new keeps the original observation: an
    // older store never makes the entry younger or replaces newer evidence.
    cache.store(channel_a, {3.0e-6, 32U}, t0 - 5s);
    const auto later = cache.lookup(channel_a, t0 + 60s);
    REQUIRE(later.has_value());
    CHECK(later->measurement.mean_block_power == 2.0e-6);
    CHECK(later->age == 60s);
    // Fresh quiet on a later visit replaces it.
    cache.store(channel_a, {2.5e-6, 64U}, t0 + 70s);
    CHECK(cache.lookup(channel_a, t0 + 75s)->age == 5s);

    // The receive worker can store a departing visit late after a pause.
    // The quiet still carries its sample-time anchor from the last PCM.
    const auto last_pcm_at = t0 + 80s;
    const auto departed_at = last_pcm_at + 121s;
    cache.store(channel_b, {8.0e-6, 48U}, last_pcm_at - 1s);
    CHECK_FALSE(cache.lookup(channel_b, departed_at));
}

TEST_CASE("A baseline is refused for another frequency, another input level, without evidence or past its age", "[ale-baseline-cache]")
{
    AleBaselineCache cache;
    cache.store(channel_a, {2.0e-6, 64U}, t0);
    CHECK_FALSE(cache.lookup({7102500U, 10000U}, t0 + 1s));  // a different confirmed frequency
    CHECK_FALSE(cache.lookup({7102000U, 9000U}, t0 + 1s));   // learned at another software RX level
    cache.store({0U, 10000U}, {2.0e-6, 64U}, t0);            // no confirmed frequency
    cache.store(channel_b, {2.0e-6, 0U}, t0);                // no quiet evidence
    CHECK(cache.size() == 1U);

    CHECK(cache.lookup(channel_a, t0 + 120s).has_value()); // the hard cap is inclusive
    CHECK_FALSE(cache.lookup(channel_a, t0 + 121s));        // expired, and dropped
    CHECK(cache.size() == 0U);

    cache.store(channel_a, {2.0e-6, 64U}, t0);
    cache.clear(); // a known capture or configuration change
    CHECK_FALSE(cache.lookup(channel_a, t0 + 1s));
}

TEST_CASE("A full cache drops its oldest observation", "[ale-baseline-cache]")
{
    AleBaselineCache cache;
    for (std::uint64_t channel = 0U; channel < AleBaselineCache::capacity; ++channel)
    {
        cache.store({3000000U + channel * 1000U, 10000U}, {1.0e-6, 32U}, t0 + std::chrono::seconds{channel});
    }
    cache.store(channel_a, {2.0e-6, 64U}, t0 + 100s);
    CHECK(cache.size() == AleBaselineCache::capacity);
    CHECK_FALSE(cache.lookup({3000000U, 10000U}, t0 + 101s)); // the oldest went
    CHECK(cache.lookup({3001000U, 10000U}, t0 + 101s).has_value());
    CHECK(cache.lookup(channel_a, t0 + 101s).has_value());
}

} // namespace
} // namespace modem_test
