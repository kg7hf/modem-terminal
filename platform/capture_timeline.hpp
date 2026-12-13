/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace modem_app
{

// Convert a WASAPI packet's QPC stamp to wall time using a nearby QPC/wall
// observation. Both QPC arguments and now_unix_100ns use 100 ns units.
[[nodiscard]] constexpr std::uint64_t capture_packet_unix_milliseconds(
    std::uint64_t packet_qpc_100ns, std::uint64_t now_qpc_100ns,
    std::uint64_t now_unix_100ns) noexcept
{
    if (packet_qpc_100ns == 0U || packet_qpc_100ns > now_qpc_100ns ||
        now_qpc_100ns - packet_qpc_100ns > now_unix_100ns)
    {
        return 0U;
    }
    return (now_unix_100ns - (now_qpc_100ns - packet_qpc_100ns)) / 10000U;
}

// WASAPI's packet position accounts for frames the audio engine skipped. It is
// evidence of a gap, not a measurement of the waveform's true time step. The
// receiver must verify the alignment against the transmitted probes.
struct CapturePacketTiming
{
    std::uint32_t frames{};
    std::uint64_t device_position{};
    std::uint64_t qpc_100ns{};
    bool position_valid{};
    bool timestamp_valid{};
    bool discontinuity{};
};

struct CaptureGapEstimate
{
    bool detected{};
    bool position_reset{};
    bool discontinuity_flag{};
    bool timing_inferred{};
    // Timestamps ran ahead of the frames delivered by more than the clock noise while the
    // packet carried a position: logged and counted, never a gap (kg7hf/modem-terminal#51).
    bool timing_jitter{};
    // The device position moved on by more than the frames delivered but by less than one
    // engine period, the smallest unit the engine can lose: counted, not a gap.
    bool position_jitter{};
    // The engine's DATA_DISCONTINUITY flag on a packet whose position shows no loss of a
    // period: counted and logged as the device's notice, not a gap. The IC-9100's USB codec
    // (PCM2901) raises it about once a second on every client, on engine-period boundaries,
    // with the position equal to the frames read and the audio intact (#51, 2026-10-30).
    bool discontinuity_notice{};
    std::uint64_t qpc_100ns{};
    std::uint64_t unix_milliseconds{};
    std::uint64_t position_lower_bound_frames{};
    std::uint64_t timing_estimate_frames{};

    [[nodiscard]] constexpr std::uint64_t coarse_frames() const noexcept { return std::max(position_lower_bound_frames, timing_estimate_frames); }
};

// A gap the capture source counted itself (the file source's mock cut, M110_MOCK_AUDIO_*):
// `frames` missing as both the position evidence and the timing evidence. The system
// tests report their cuts through the same function, so the two cannot drift apart.
[[nodiscard]] constexpr CaptureGapEstimate reported_capture_gap(std::uint64_t frames) noexcept
{
    CaptureGapEstimate gap{};
    gap.detected = true;
    gap.position_lower_bound_frames = frames;
    gap.timing_estimate_frames = frames;
    return gap;
}

class CaptureTimeline
{
public:
    explicit CaptureTimeline(std::uint32_t sample_rate_hz) noexcept : mSampleRateHz(sample_rate_hz) {}

    void reset() noexcept
    {
        mHavePosition = false;
        mHaveTimestamp = false;
        mSeenPacket = false;
        mLastPosition = 0U;
        mLastTimestamp = 0U;
        mLastFrames = 0U;
    }

    [[nodiscard]] CaptureGapEstimate observe(CapturePacketTiming packet) noexcept
    {
        CaptureGapEstimate gap{};
        gap.qpc_100ns = packet.qpc_100ns;
        // WASAPI may mark the first packet discontinuous when a stream starts.
        // There is no preceding in-stream packet to lose at that point.
        gap.discontinuity_flag = mSeenPacket && packet.discontinuity;

        if (packet.position_valid && mHavePosition)
        {
            if (mLastPosition <= std::numeric_limits<std::uint64_t>::max() - mLastFrames)
            {
                const auto expected = mLastPosition + mLastFrames;

                if (packet.device_position >= expected)
                {
                    gap.position_lower_bound_frames = packet.device_position - expected;
                }
                else
                {
                    // A device switch/reset or malformed position is not a
                    // negative gap. Rebase instead of fabricating audio.
                    gap.position_reset = true;
                }
            }
            else
            {
                gap.position_reset = true;
            }
        }

        if (packet.timestamp_valid && mHaveTimestamp && packet.qpc_100ns > mLastTimestamp && mSampleRateHz != 0U)
        {
            const auto elapsed = packet.qpc_100ns - mLastTimestamp;
            constexpr std::uint64_t ticks_per_second = 10000000U;
            const auto whole_seconds = elapsed / ticks_per_second;
            const auto remainder = elapsed % ticks_per_second;

            if (whole_seconds <= (std::numeric_limits<std::uint64_t>::max() - mSampleRateHz) / mSampleRateHz)
            {
                const auto elapsed_frames = whole_seconds * mSampleRateHz +
                    (remainder * mSampleRateHz + ticks_per_second / 2U) / ticks_per_second;

                if (elapsed_frames > mLastFrames)
                {
                    gap.timing_estimate_frames = elapsed_frames - mLastFrames;
                }
            }
        }

        // A gap is the device's own evidence (#51): the position moved on by at least one
        // engine period (the smallest unit the engine can lose), or it reset. A position jump
        // under a period is position jitter, and the DATA_DISCONTINUITY flag on a packet whose
        // position shows no such loss is the device's notice: both counted, neither a gap.
        // Arrival timing never declares a gap while packets carry a position; a timestamp
        // excess past the clock noise is timing jitter (on the bench, 2026-10-13, every such
        // excess, 97 to 305 frames, was recorded sample-exact; on the IC-9100's codec,
        // 2026-10-30, the flag came about once a second with the position equal to the frames
        // read and the audio intact, and declaring it ended clean bursts). Only a stream with
        // no position evidence at all keeps the flag's weight and the timing rule: a 3 ms
        // excess declares, with a 2 ms margin for timestamp rounding and clock noise.
        const bool have_position = packet.position_valid && mHavePosition;
        const auto period_frames = std::max<std::uint32_t>(1U, mSampleRateHz / 100U);
        const auto noise_threshold = std::max<std::uint32_t>(1U, mSampleRateHz / 500U);
        const bool position_gap = have_position && !gap.position_reset && gap.position_lower_bound_frames >= period_frames;
        gap.position_jitter = have_position && !gap.position_reset && gap.position_lower_bound_frames != 0U && gap.position_lower_bound_frames < period_frames;
        gap.timing_inferred = !have_position && gap.timing_estimate_frames >= noise_threshold;
        gap.timing_jitter = have_position && gap.timing_estimate_frames >= noise_threshold;
        gap.discontinuity_notice = gap.discontinuity_flag && have_position && !gap.position_reset && !position_gap;
        const bool flag_declares = gap.discontinuity_flag && !have_position;
        gap.detected = position_gap || gap.position_reset || gap.timing_inferred || flag_declares;

        mHavePosition = packet.position_valid;
        mHaveTimestamp = packet.timestamp_valid;
        mLastPosition = packet.device_position;
        mLastTimestamp = packet.qpc_100ns;
        mLastFrames = packet.frames;
        mSeenPacket = true;
        return gap;
    }

private:
    std::uint32_t mSampleRateHz{};
    std::uint64_t mLastPosition{};
    std::uint64_t mLastTimestamp{};
    std::uint32_t mLastFrames{};
    bool mHavePosition{};
    bool mHaveTimestamp{};
    bool mSeenPacket{};
};

} // namespace modem_app
