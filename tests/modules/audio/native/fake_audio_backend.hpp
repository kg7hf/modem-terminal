/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "native_audio_backend.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

namespace modem_modules
{

// ST07B deterministic fake backend for provider and host tests: no threads,
// no devices, no timing. Tests pump blocks synchronously. It advertises a
// deliberately mixed capability set - including a non-48-kHz alternate-bit
// format - so the exact-format path is proven to carry such a configuration
// through unchanged, with no relabeling, narrowing, fallback or gain:
//
//   capture  "fake-input"   (index 0): 48000 float32/pcm16 1ch, 96000 pcm24-in-32 2ch
//   capture  "fake-input-b" (index 1): 8000 pcm16 1ch
//   playback "fake-output"  (index 0): 48000 float32 1ch, 48000 pcm16 1/2ch
//   playback "fake-output-b"(index 1): 48000 float32 1ch, 48000 pcm16 2ch
//
// The second playback device exists so the listening monitor is fixture-
// tested on BOTH a distinct endpoint (independent streams) and the modem's
// own endpoint (one shared stream, exclusive, never mixed). Capture blocks
// are a deterministic per-encoding ramp; the generator is public so tests
// compare delivered bytes to the exact source values. The playback level is
// a real (fake-)driver control with readback; capture and monitor levels are
// truthfully unavailable. lose_device() injects device loss;
// reject_next_close makes the first checked close fail with state retained.
class FakeAudioBackend final : public NativeAudioBackend
{
public:
    FakeAudioBackend() noexcept = default;

    using AudioFormat = modem_app::terminal::AudioFormat;
    using AudioEncoding = modem_app::terminal::AudioEncoding;

    struct Capability
    {
        AudioDirection direction{};
        std::uint32_t native_index{};
        AudioFormat format{};
    };

    [[nodiscard]] static const char* device_name(AudioDirection direction, std::uint32_t index) noexcept
    {
        if (direction == AudioDirection::capture)
        {
            return index == 0U ? "fake-input" : "fake-input-b";
        }

        return index == 0U ? "fake-output" : "fake-output-b";
    }

    [[nodiscard]] static std::array<Capability, 9U> capabilities() noexcept
    {
        return {{{AudioDirection::capture, 0U, canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U)},
                 {AudioDirection::capture, 0U, canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 1U)},
                 {AudioDirection::capture, 0U, canonical_format(96000U, AudioEncoding::signed_pcm, 32U, 24U, 2U)},
                 {AudioDirection::capture, 1U, canonical_format(8000U, AudioEncoding::signed_pcm, 16U, 16U, 1U)},
                 {AudioDirection::playback, 0U, canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U)},
                 {AudioDirection::playback, 0U, canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 1U)},
                 {AudioDirection::playback, 0U, canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U)},
                 {AudioDirection::playback, 1U, canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U)},
                 {AudioDirection::playback, 1U, canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U)}}};
    }

    // The deterministic capture pattern: sample slot n is a ramp in the
    // encoding's own representation, so delivered bytes can be compared to
    // the exact source values.
    static void generate_pattern(std::span<std::byte> into, const AudioFormat& format, std::uint64_t first_frame) noexcept
    {
        const std::size_t stride = format.container_bits / 8U;
        const std::size_t slots = into.size() / stride;

        for (std::size_t slot = 0U; slot < slots; ++slot)
        {
            const auto n = first_frame * format.channels + slot;

            if (format.container_bits == 16U)
            {
                const auto value = static_cast<std::int16_t>((n % 200U) * 100U);
                std::memcpy(into.data() + slot * stride, &value, sizeof(value));
            }
            else if (format.encoding == AudioEncoding::ieee_float)
            {
                const auto value = static_cast<float>(n % 200U) / 400.0F;
                std::memcpy(into.data() + slot * stride, &value, sizeof(value));
            }
            else
            {
                const auto value = static_cast<std::int32_t>((n % 200U) * 8388608U);
                std::memcpy(into.data() + slot * stride, &value, sizeof(value));
            }
        }
    }

    [[nodiscard]] Result<modem_app::terminal::AudioListResult> enumerate(AudioDirection direction, std::span<modem_app::terminal::AudioDeviceDescriptor> output) noexcept override
    {
        constexpr std::uint32_t devices = 2U;
        modem_app::terminal::AudioListResult result{};

        for (std::uint32_t entry = 0U; entry < devices + 1U; ++entry)
        {
            if (result.count >= output.size())
            {
                result.truncated = true;
                break;
            }

            modem_app::terminal::AudioDeviceDescriptor descriptor{};
            descriptor.direction = direction;

            if (entry == 0U)
            {
                std::memcpy(descriptor.id.value.data(), "default", 7U);
                std::memcpy(descriptor.name.data(), "Fake default", 12U);
                descriptor.is_default = true;
            }
            else
            {
                const char* name = device_name(direction, entry - 1U);
                static_cast<void>(std::snprintf(descriptor.id.value.data(), descriptor.id.value.size(), "%u|%s", entry - 1U, name));
                static_cast<void>(std::snprintf(descriptor.name.data(), descriptor.name.size(), "%s", name));
            }

            output[result.count] = descriptor;
            ++result.count;
        }

        return result;
    }

    [[nodiscard]] Status selector_from_id(const modem_app::terminal::AudioDeviceId& id, NativeAudioDeviceSelector& selector) const noexcept override
    {
        const auto terminator = std::find(id.value.begin(), id.value.end(), '\0');

        if (terminator == id.value.begin() || terminator == id.value.end() || !std::all_of(terminator, id.value.end(), [](char byte) { return byte == '\0'; }))
        {
            return {::modem::common::StatusCode::invalid_argument, "malformed audio device identity"};
        }

        selector = {};

        if (std::strcmp(id.value.data(), "default") == 0)
        {
            selector.use_default = true;
            return Status::success();
        }

        const char* separator = std::strchr(id.value.data(), '|');

        if (separator == nullptr || separator == id.value.data() || std::strlen(separator + 1U) + 1U > selector.expected_name.size())
        {
            return {::modem::common::StatusCode::invalid_argument, "unknown audio device identity form"};
        }

        std::uint32_t index = 0U;

        for (const char* digit = id.value.data(); digit != separator; ++digit)
        {
            if (*digit < '0' || *digit > '9' || index > 0x0FFFFFFFU)
            {
                return {::modem::common::StatusCode::invalid_argument, "unknown audio device identity form"};
            }

            index = index * 10U + static_cast<std::uint32_t>(*digit - '0');
        }

        selector.use_default = false;
        selector.native_index = index;
        std::memcpy(selector.expected_name.data(), separator + 1U, std::strlen(separator + 1U));
        return Status::success();
    }

    [[nodiscard]] Result<modem_app::terminal::AudioListResult> formats(AudioDirection direction, const NativeAudioDeviceSelector& selector, std::span<AudioFormat> output) noexcept override
    {
        std::uint32_t index{};

        if (const Status resolved = resolve(direction, selector, index); !resolved.is_ok())
        {
            return resolved;
        }

        modem_app::terminal::AudioListResult result{};

        for (const auto& capability : capabilities())
        {
            if (capability.direction != direction || capability.native_index != index)
            {
                continue;
            }

            if (result.count < output.size())
            {
                output[result.count] = capability.format;
            }
            else
            {
                result.truncated = true;
            }

            ++result.count;
        }

        result.count = std::min(result.count, output.size());
        return result;
    }

    [[nodiscard]] Status test_format(AudioDirection direction, const NativeAudioDeviceSelector& selector, const AudioFormat& format) noexcept override
    {
        if (!well_formed(format))
        {
            return {::modem::common::StatusCode::invalid_argument, "malformed audio format request"};
        }

        std::uint32_t index{};

        if (const Status resolved = resolve(direction, selector, index); !resolved.is_ok())
        {
            return resolved;
        }

        for (const auto& capability : capabilities())
        {
            if (capability.direction == direction && capability.native_index == index && capability.format == format)
            {
                return Status::success();
            }
        }

        return {::modem::common::StatusCode::unavailable, "fake device does not support the exact requested format"};
    }

    [[nodiscard]] Status open_capture(const NativeAudioDeviceSelector& selector, const AudioFormat& format, std::uint16_t frames_per_block, NativeAudioRawSink& sink) noexcept override
    {
        if (const Status admitted = admit(mCapture, selector, AudioDirection::capture, format, frames_per_block); !admitted.is_ok())
        {
            return admitted;
        }

        mCapture.sink = &sink;
        return Status::success();
    }

    [[nodiscard]] Status open_output(NativeAudioEndpoint endpoint, const NativeAudioDeviceSelector& selector, const AudioFormat& format, std::uint16_t frames_per_block,
                                     NativeAudioRawSource& source) noexcept override
    {
        if (endpoint == NativeAudioEndpoint::capture)
        {
            return {::modem::common::StatusCode::invalid_argument, "capture is not an output endpoint"};
        }

        Stream& stream = stream_of(endpoint);

        if (const Status admitted = admit(stream, selector, AudioDirection::playback, format, frames_per_block); !admitted.is_ok())
        {
            return admitted;
        }

        stream.source = &source;
        return Status::success();
    }

    [[nodiscard]] Result<NativeAudioActualState> actual_state(NativeAudioEndpoint endpoint) const noexcept override
    {
        const Stream& stream = stream_of(endpoint);

        if (!stream.open)
        {
            return Status{::modem::common::StatusCode::unavailable, "fake stream is not open"};
        }

        NativeAudioActualState state{};
        state.format = stream.format; // the exact accepted format, observed
        state.frames_per_block = stream.frames_per_block;
        state.driver_level_control = endpoint == NativeAudioEndpoint::playback;
        return state;
    }

    [[nodiscard]] Status start(NativeAudioEndpoint endpoint) noexcept override
    {
        Stream& stream = stream_of(endpoint);

        if (stream.lost)
        {
            return {::modem::common::StatusCode::unavailable, "fake device was lost"};
        }

        if (!stream.open || stream.started)
        {
            return {::modem::common::StatusCode::invalid_argument, "fake stream is not startable"};
        }

        stream.started = true;
        return Status::success();
    }

    [[nodiscard]] Status stop_checked(NativeAudioEndpoint endpoint) noexcept override
    {
        stream_of(endpoint).started = false;
        return Status::success();
    }

    [[nodiscard]] Status close_checked(NativeAudioEndpoint endpoint) noexcept override
    {
        Stream& stream = stream_of(endpoint);

        if (!stream.open)
        {
            return Status::success();
        }

        if (stream.started)
        {
            return {::modem::common::StatusCode::busy, "stop the fake stream before closing it"};
        }

        if (stream.reject_next_close)
        {
            // The checked close failure retains every resource for retry.
            stream.reject_next_close = false;
            ++stream.rejected_closes;
            return {::modem::common::StatusCode::io_error, "fake close rejected; stream retained"};
        }

        const unsigned rejected = stream.rejected_closes;
        stream = Stream{};
        stream.rejected_closes = rejected;
        return Status::success();
    }

    [[nodiscard]] Result<NativeAudioMeter> meter(NativeAudioEndpoint endpoint) const noexcept override
    {
        const Stream& stream = stream_of(endpoint);

        if (!stream.open || stream.meter.measured_blocks == 0U)
        {
            return Status{::modem::common::StatusCode::unavailable, "no fake measurement available"};
        }

        return stream.meter;
    }

    [[nodiscard]] Result<std::uint8_t> set_level_percent(NativeAudioEndpoint endpoint, std::uint8_t percent) noexcept override
    {
        if (endpoint != NativeAudioEndpoint::playback)
        {
            return Status{::modem::common::StatusCode::unavailable, "this fake slot exposes no level control"};
        }

        if (!mPlayback.open)
        {
            return Status{::modem::common::StatusCode::unavailable, "fake playback is not open"};
        }

        mPlayback.level_percent = std::min<std::uint8_t>(percent, 100U);
        return mPlayback.level_percent;
    }

    [[nodiscard]] Result<std::uint8_t> level_percent(NativeAudioEndpoint endpoint) const noexcept override
    {
        if (endpoint != NativeAudioEndpoint::playback)
        {
            return Status{::modem::common::StatusCode::unavailable, "this fake slot exposes no level control"};
        }

        if (!mPlayback.open)
        {
            return Status{::modem::common::StatusCode::unavailable, "fake playback is not open"};
        }

        return mPlayback.level_percent;
    }

    [[nodiscard]] NativeAudioStreamCounters counters(NativeAudioEndpoint endpoint) const noexcept override { return stream_of(endpoint).counters; }

    // --- test controls -----------------------------------------------------

    // Delivers `blocks` deterministic pattern blocks to the capture sink,
    // bytes exactly as generate_pattern produces them: unchanged, unscaled.
    [[nodiscard]] Status pump_capture(std::uint32_t blocks, std::span<const std::byte> scripted = {}) noexcept
    {
        if (mCapture.lost)
        {
            ++mCapture.counters.device_errors;
            return {::modem::common::StatusCode::unavailable, "fake device was lost"};
        }

        if (!mCapture.open || !mCapture.started)
        {
            return {::modem::common::StatusCode::invalid_argument, "fake capture is not running"};
        }

        const std::size_t bytes = bytes_per_frame(mCapture.format) * mCapture.frames_per_block;
        if (!scripted.empty() && (blocks != 1U || scripted.size() != bytes))
        {
            return {::modem::common::StatusCode::invalid_argument, "scripted capture requires one complete native block"};
        }
        mScratch.resize(bytes);

        for (std::uint32_t block = 0U; block < blocks; ++block)
        {
            if (scripted.empty())
            {
                generate_pattern(mScratch, mCapture.format, mCapture.position);
            }
            else
            {
                std::ranges::copy(scripted, mScratch.begin());
            }
            mCapture.sink->on_capture_completed(++mCapture.counters.captured_blocks);
            note_measurement(mCapture, mScratch, mCapture.position + mCapture.frames_per_block);
            mCapture.sink->on_captured(mScratch, mCapture.position, mCapture.frames_per_block);
            mCapture.position += mCapture.frames_per_block;
        }

        return Status::success();
    }

    // Pulls one block from the selected output's source into
    // last_playback_block(endpoint); short fills are padded with digital
    // silence and counted truthfully.
    [[nodiscard]] Status pump_output(NativeAudioEndpoint endpoint) noexcept
    {
        Stream& stream = stream_of(endpoint);
        std::vector<std::byte>& last = endpoint == NativeAudioEndpoint::monitor ? mLastMonitor : mLastPlayback;

        if (stream.lost)
        {
            ++stream.counters.device_errors;
            return {::modem::common::StatusCode::unavailable, "fake device was lost"};
        }

        if (!stream.open || !stream.started)
        {
            return {::modem::common::StatusCode::invalid_argument, "fake output is not running"};
        }

        const std::size_t bytes = bytes_per_frame(stream.format) * stream.frames_per_block;
        last.assign(bytes, std::byte{});
        const std::uint32_t filled = stream.source->fill_playback(last, stream.position, stream.frames_per_block);

        if (filled < stream.frames_per_block)
        {
            std::fill(last.begin() + static_cast<std::ptrdiff_t>(filled * bytes_per_frame(stream.format)), last.end(), std::byte{});
            ++stream.counters.output_underruns;
        }

        stream.position += stream.frames_per_block;
        note_measurement(stream, last, stream.position);
        ++stream.counters.played_blocks;
        ++stream.counters.completed_playback_blocks;
        stream.source->on_playback_completed();
        return Status::success();
    }

    void lose_device(NativeAudioEndpoint endpoint) noexcept { stream_of(endpoint).lost = true; }
    void reject_next_close(NativeAudioEndpoint endpoint) noexcept { stream_of(endpoint).reject_next_close = true; }
    [[nodiscard]] std::span<const std::byte> last_playback_block(NativeAudioEndpoint endpoint = NativeAudioEndpoint::playback) const noexcept
    {
        return endpoint == NativeAudioEndpoint::monitor ? mLastMonitor : mLastPlayback;
    }
    [[nodiscard]] unsigned rejected_closes(NativeAudioEndpoint endpoint) const noexcept { return stream_of(endpoint).rejected_closes; }
    [[nodiscard]] bool output_open(NativeAudioEndpoint endpoint) const noexcept { return stream_of(endpoint).open; }

private:
    struct Stream
    {
        bool open{};
        bool started{};
        bool lost{};
        bool reject_next_close{};
        unsigned rejected_closes{};
        AudioFormat format{};
        std::uint16_t frames_per_block{};
        std::uint64_t position{};
        std::uint8_t level_percent{75U};
        NativeAudioRawSink* sink{};
        NativeAudioRawSource* source{};
        NativeAudioMeter meter{};
        NativeAudioStreamCounters counters{};
    };

    [[nodiscard]] Stream& stream_of(NativeAudioEndpoint endpoint) noexcept
    {
        return endpoint == NativeAudioEndpoint::capture ? mCapture : endpoint == NativeAudioEndpoint::playback ? mPlayback : mMonitor;
    }

    [[nodiscard]] const Stream& stream_of(NativeAudioEndpoint endpoint) const noexcept
    {
        return endpoint == NativeAudioEndpoint::capture ? mCapture : endpoint == NativeAudioEndpoint::playback ? mPlayback : mMonitor;
    }

    static void note_measurement(Stream& stream, std::span<const std::byte> block, std::uint64_t end_frame) noexcept
    {
        float peak = 0.0F;
        double sum_squares = 0.0;
        std::size_t samples = 0U;
        std::uint64_t clipped = 0U;
        const std::size_t stride = stream.format.container_bits / 8U;

        for (std::size_t offset = 0U; offset + stride <= block.size(); offset += stride, ++samples)
        {
            double normalized = 0.0;

            if (stream.format.container_bits == 16U)
            {
                std::int16_t sample{};
                std::memcpy(&sample, block.data() + offset, sizeof(sample));
                normalized = static_cast<double>(sample) / 32768.0;
                clipped += sample == 32767 || sample == -32768 ? 1U : 0U;
            }
            else if (stream.format.encoding == AudioEncoding::ieee_float)
            {
                float sample{};
                std::memcpy(&sample, block.data() + offset, sizeof(sample));
                normalized = static_cast<double>(sample);
                clipped += normalized <= -1.0 || normalized >= 1.0 ? 1U : 0U;
            }
            else
            {
                std::int32_t sample{};
                std::memcpy(&sample, block.data() + offset, sizeof(sample));
                normalized = static_cast<double>(sample) / 2147483648.0;
                clipped += sample == INT32_MAX || sample == INT32_MIN ? 1U : 0U;
            }

            const double magnitude = normalized < 0.0 ? -normalized : normalized;
            peak = std::max(peak, static_cast<float>(magnitude));
            sum_squares += normalized * normalized;
        }

        stream.meter.peak_full_scale = peak;
        stream.meter.rms_full_scale = samples == 0U ? 0.0F : static_cast<float>(std::sqrt(sum_squares / static_cast<double>(samples)));
        stream.meter.clipped_samples += clipped;
        stream.meter.end_frame = end_frame;
        ++stream.meter.measured_blocks;
    }

    [[nodiscard]] Status resolve(AudioDirection direction, const NativeAudioDeviceSelector& selector, std::uint32_t& index) const noexcept
    {
        constexpr std::uint32_t count = 2U;

        if (selector.use_default)
        {
            index = 0U;
            return Status::success();
        }

        if (selector.native_index >= count)
        {
            return {::modem::common::StatusCode::unavailable, "requested fake device index does not exist"};
        }

        if (selector.expected_name[0] != '\0' && std::strcmp(selector.expected_name.data(), device_name(direction, selector.native_index)) != 0)
        {
            return {::modem::common::StatusCode::unavailable, "fake device at the index no longer matches the expected name"};
        }

        index = selector.native_index;
        return Status::success();
    }

    [[nodiscard]] Status admit(Stream& stream, const NativeAudioDeviceSelector& selector, AudioDirection direction, const AudioFormat& format, std::uint16_t frames_per_block) noexcept
    {
        if (stream.open)
        {
            return {::modem::common::StatusCode::invalid_argument, "fake stream is already open"};
        }

        if (frames_per_block == 0U)
        {
            return {::modem::common::StatusCode::invalid_argument, "malformed audio format request"};
        }

        // The exact capability test IS the admission: no fallback exists.
        if (const Status supported = test_format(direction, selector, format); !supported.is_ok())
        {
            return supported;
        }

        stream.format = format;
        stream.frames_per_block = frames_per_block;
        stream.position = 0U;
        stream.open = true;
        return Status::success();
    }

    Stream mCapture{};
    Stream mPlayback{};
    Stream mMonitor{};
    std::vector<std::byte> mScratch{};
    std::vector<std::byte> mLastPlayback{};
    std::vector<std::byte> mLastMonitor{};
};

} // namespace modem_modules
