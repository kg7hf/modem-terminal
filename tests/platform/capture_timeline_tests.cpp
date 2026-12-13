/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// =============================================================================
// capture_timeline_tests - what a WASAPI packet's position, flags and timestamps
// say about a capture gap (platform/capture_timeline.hpp).
// -----------------------------------------------------------------------------
// A gap is the device's own evidence (kg7hf/modem-terminal#51): the position moved on by at
// least one 10 ms engine period, or it reset. A position jump under a period is position
// jitter, and the DATA_DISCONTINUITY flag with no period lost is the device's notice (the
// IC-9100's USB codec raises it about once a second with the position equal to the frames
// read and the audio intact); neither is a gap. Arrival timing is jitter while packets carry
// a position, and declares a gap only without position evidence (3 ms). Moved to Catch2
// (2026-10-13) with the earlier jitter rule; the #51 rule replaced it on 2026-10-30.
// =============================================================================

#include "platform/capture_timeline.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

using modem_app::CaptureTimeline;

TEST_CASE("The position is a lower bound and the timestamps can show a longer cut", "[capture_timeline]")
{
    CaptureTimeline timeline{48000U};
    CHECK(!timeline.observe({480U, 10000U, 10000000U, true, true, false}).detected);
    CHECK(!timeline.observe({480U, 10480U, 10100000U, true, true, false}).detected);

    // The engine skips one 10 ms period, while the capture timestamps show
    // three periods missing. Do not report 480 frames as the true cut length.
    const auto gap = timeline.observe({480U, 11440U, 10500000U, true, true, true});
    CHECK(gap.detected);
    CHECK(gap.position_lower_bound_frames == 480U);
    CHECK(gap.timing_estimate_frames == 1440U);
    CHECK(gap.coarse_frames() == 1440U);
    CHECK(gap.qpc_100ns == 10500000U);
    CHECK(gap.discontinuity_flag);
    CHECK(!gap.discontinuity_notice);
    CHECK(!gap.timing_inferred); // the position is the evidence; the timing only sizes the cut
}

TEST_CASE("The codec's flag with the position equal to the frames read is a notice, not a gap", "[capture_timeline]")
{
    // The IC-9100 USB codec, 2026-10-30: DATA_DISCONTINUITY about once a second on engine-period
    // boundaries, the device position exactly the frames read, 2 to 18 frames of timestamp
    // excess, the audio intact. Declaring these ended a burst that decodes exactly.
    CaptureTimeline timeline{48000U};
    CHECK(!timeline.observe({480U, 0U, 10000000U, true, true, false}).detected);
    const auto notice = timeline.observe({480U, 480U, 10100000U + 3750U, true, true, true}); // 18 frames of excess
    CHECK(!notice.detected);
    CHECK(notice.discontinuity_flag);
    CHECK(notice.discontinuity_notice);
    CHECK(!notice.position_jitter);
    CHECK(!notice.timing_inferred);
    CHECK(notice.position_lower_bound_frames == 0U);
    CHECK(notice.timing_estimate_frames == 18U);
    const auto next = timeline.observe({480U, 960U, 10200000U, true, true, true});
    CHECK(!next.detected);
    CHECK(next.discontinuity_notice);
}

TEST_CASE("A position jump under one engine period is position jitter; a whole period is a gap", "[capture_timeline]")
{
    CaptureTimeline timeline{48000U};
    CHECK(!timeline.observe({480U, 0U, 10000000U, true, true, false}).detected);
    const auto jitter = timeline.observe({480U, 497U, 10100000U, true, true, false}); // 17 frames past the frames delivered
    CHECK(!jitter.detected);
    CHECK(jitter.position_jitter);
    CHECK(jitter.position_lower_bound_frames == 17U);
    CHECK(!jitter.discontinuity_notice);
    // The flag with the same sub-period jump: a notice and jitter, still no gap.
    const auto flagged = timeline.observe({480U, 977U + 17U, 10200000U, true, true, true});
    CHECK(!flagged.detected);
    CHECK(flagged.discontinuity_notice);
    CHECK(flagged.position_jitter);
    // A whole period: the engine lost a packet.
    const auto gap = timeline.observe({480U, 977U + 17U + 480U + 480U, 10300000U, true, true, false});
    CHECK(gap.detected);
    CHECK(!gap.position_jitter);
    CHECK(gap.position_lower_bound_frames == 480U);
}

TEST_CASE("Without a position the flag and the timestamps declare a gap", "[capture_timeline]")
{
    CaptureTimeline timeline{48000U};
    const auto startup = timeline.observe({480U, 0U, 10000000U, false, true, true});
    CHECK(!startup.detected);
    const auto short_flagged = timeline.observe({480U, 0U, 10130000U, false, true, true});
    CHECK(short_flagged.detected);
    CHECK(short_flagged.position_lower_bound_frames == 0U);
    CHECK(short_flagged.timing_estimate_frames == 144U);
    CHECK(short_flagged.timing_inferred);

    const auto inferred = timeline.observe({480U, 0U, 10330000U, false, true, false});
    CHECK(inferred.detected);
    CHECK(inferred.timing_estimate_frames == 480U);
    CHECK(inferred.timing_inferred);

    // Timestamp-error packets must not invent a timing gap; a later valid
    // timestamp starts a fresh baseline.
    const auto invalid = timeline.observe({480U, 0U, 0U, false, false, false});
    CHECK(!invalid.detected);
    CHECK(!timeline.observe({480U, 0U, 20000000U, false, true, false}).detected);
}

TEST_CASE("Without a position an unflagged 3 ms timestamp excess is a gap and 1 ms is not", "[capture_timeline]")
{
    CaptureTimeline timeline{48000U};
    CHECK(!timeline.observe({480U, 0U, 10000000U, false, true, false}).detected);
    // A 1 ms excess does not, by itself, establish lost audio.
    CHECK(!timeline.observe({480U, 0U, 10110000U, false, true, false}).detected);
    const auto gap = timeline.observe({480U, 0U, 10240000U, false, true, false});
    CHECK(gap.detected);
    CHECK(gap.timing_inferred);
    CHECK(gap.timing_estimate_frames == 144U);
    CHECK(gap.coarse_frames() == 144U);
}

TEST_CASE("With a continuous position a timestamp excess under one engine period is jitter, not a gap", "[capture_timeline]")
{
    CaptureTimeline timeline{48000U};
    CHECK(!timeline.observe({480U, 0U, 10000000U, true, true, false}).detected);

    // 305 frames ahead (6.4 ms), the largest excess the bench recorded sample-exact.
    const auto jitter = timeline.observe({480U, 480U, 10100000U + 63542U, true, true, false});
    CHECK(!jitter.detected);
    CHECK(!jitter.timing_inferred);
    CHECK(jitter.timing_jitter);
    CHECK(jitter.timing_estimate_frames == 305U);
    CHECK(jitter.position_lower_bound_frames == 0U);

    // A 1 ms excess is clock noise: neither a gap nor jitter worth logging.
    const auto noise = timeline.observe({480U, 960U, 10100000U + 63542U + 100000U + 10417U, true, true, false});
    CHECK(!noise.detected);
    CHECK(!noise.timing_jitter);
}

TEST_CASE("With a continuous position a timestamp excess of a whole engine period is timing jitter, not a gap", "[capture_timeline]")
{
    // Arrival timing never declares a gap while the packets carry a position (#51): the
    // position is the device's account of the frames, the timestamps are when they arrived.
    CaptureTimeline timeline{48000U};
    CHECK(!timeline.observe({480U, 0U, 10000000U, true, true, false}).detected);
    const auto excess = timeline.observe({480U, 480U, 10200000U, true, true, false});
    CHECK(!excess.detected);
    CHECK(!excess.timing_inferred);
    CHECK(excess.timing_jitter);
    CHECK(excess.timing_estimate_frames == 480U);
    CHECK(excess.position_lower_bound_frames == 0U);
}

TEST_CASE("A position reset is reported, and a reset timeline rearms", "[capture_timeline]")
{
    CaptureTimeline timeline{48000U};
    static_cast<void>(timeline.observe({480U, 50000U, 10000000U, true, true, false}));
    const auto reset = timeline.observe({480U, 0U, 10100000U, true, true, false});
    CHECK(reset.detected);
    CHECK(reset.position_reset);
    CHECK(reset.position_lower_bound_frames == 0U);
    CHECK(reset.coarse_frames() == 0U);
    CHECK(!timeline.observe({480U, 480U, 10200000U, true, true, false}).detected);
    timeline.reset();
    CHECK(!timeline.observe({480U, 90000U, 30000000U, true, true, false}).detected);
}

TEST_CASE("A packet's QPC stamp converts to wall time, and an unusable stamp to zero", "[capture_timeline]")
{
    constexpr std::uint64_t now_qpc = 1000000000U;
    constexpr std::uint64_t now_unix_100ns = 18000000000000000U;
    CHECK(modem_app::capture_packet_unix_milliseconds(now_qpc - 300000U, now_qpc, now_unix_100ns) == now_unix_100ns / 10000U - 30U);
    CHECK(modem_app::capture_packet_unix_milliseconds(0U, now_qpc, now_unix_100ns) == 0U);
    CHECK(modem_app::capture_packet_unix_milliseconds(now_qpc + 1U, now_qpc, now_unix_100ns) == 0U);
    CHECK(modem_app::capture_packet_unix_milliseconds(1U, now_qpc, 100U) == 0U);
}

TEST_CASE("A gap the source counted itself is reported as both position and timing evidence", "[capture_timeline]")
{
    // The file source's mock cut and the system tests' harness both report through this.
    constexpr auto gap = modem_app::reported_capture_gap(192U);
    STATIC_REQUIRE(gap.detected);
    STATIC_REQUIRE(gap.position_lower_bound_frames == 192U);
    STATIC_REQUIRE(gap.timing_estimate_frames == 192U);
    STATIC_REQUIRE(gap.coarse_frames() == 192U);
    STATIC_REQUIRE(!gap.position_reset && !gap.discontinuity_flag && !gap.timing_inferred && !gap.timing_jitter);
}
