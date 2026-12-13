/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07B Windows exact-format backend over WinMM. Unlike the legacy path this
// opens devices with WAVE_FORMAT_DIRECT, so an ACM driver may not convert the
// application stream: the stream is accepted exactly as requested or the open
// is refused. That claims nothing about the physical endpoint format; the
// Windows engine's device format is a separate matter. No software gain, no
// resampling, no fallback device. Three physical slots exist: capture, modem
// playback and the listening monitor, each output with its own clock.
#include "capability_filter.hpp"
#include "native_audio_backend.hpp"
#include "winmm_endpoint_probe.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mmreg.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <thread>

namespace modem_modules
{
namespace
{

using ::modem::common::StatusCode;
using modem_app::terminal::AudioDeviceDescriptor;
using modem_app::terminal::AudioDeviceId;
using modem_app::terminal::AudioEncoding;
using modem_app::terminal::AudioFormat;
using modem_app::terminal::AudioListResult;

constexpr unsigned buffer_count = 4U;

// KSDATAFORMAT_SUBTYPE_PCM / _IEEE_FLOAT, defined locally so this file does
// not pull the kernel-streaming headers.
constexpr GUID pcm_subformat{0x00000001UL, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID float_subformat{0x00000003UL, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

[[nodiscard]] WAVEFORMATEXTENSIBLE make_extensible(const AudioFormat& format) noexcept
{
    WAVEFORMATEXTENSIBLE extensible{};
    extensible.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    extensible.Format.nChannels = format.channels;
    extensible.Format.nSamplesPerSec = format.sample_rate_hz;
    extensible.Format.wBitsPerSample = format.container_bits;
    extensible.Format.nBlockAlign = static_cast<WORD>(bytes_per_frame(format));
    extensible.Format.nAvgBytesPerSec = format.sample_rate_hz * extensible.Format.nBlockAlign;
    extensible.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    extensible.Samples.wValidBitsPerSample = format.valid_bits;
    extensible.dwChannelMask = format.channels == 1U ? SPEAKER_FRONT_CENTER : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
    extensible.SubFormat = format.encoding == AudioEncoding::ieee_float ? float_subformat : pcm_subformat;
    return extensible;
}

struct BlockMeasurement
{
    float peak{};
    float rms{};
    std::uint64_t clipped{};
};

// Measured values of one raw block, normalized to the container's full
// scale. Measurement only: the bytes are never modified.
[[nodiscard]] BlockMeasurement measure_block(std::span<const std::byte> bytes, const AudioFormat& format) noexcept
{
    BlockMeasurement result{};
    double sum_squares = 0.0;
    std::size_t samples = 0U;

    if (format.container_bits == 16U)
    {
        for (std::size_t offset = 0U; offset + 2U <= bytes.size(); offset += 2U, ++samples)
        {
            std::int16_t sample{};
            std::memcpy(&sample, bytes.data() + offset, sizeof(sample));
            const double normalized = static_cast<double>(sample) / 32768.0;
            result.peak = std::max(result.peak, static_cast<float>(std::fabs(normalized)));
            sum_squares += normalized * normalized;
            result.clipped += sample == 32767 || sample == -32768 ? 1U : 0U;
        }
    }
    else if (format.encoding == AudioEncoding::ieee_float)
    {
        for (std::size_t offset = 0U; offset + 4U <= bytes.size(); offset += 4U, ++samples)
        {
            float sample{};
            std::memcpy(&sample, bytes.data() + offset, sizeof(sample));
            result.peak = std::max(result.peak, std::fabs(sample));
            sum_squares += static_cast<double>(sample) * sample;
            result.clipped += std::fabs(sample) >= 1.0F ? 1U : 0U;
        }
    }
    else
    {
        for (std::size_t offset = 0U; offset + 4U <= bytes.size(); offset += 4U, ++samples)
        {
            std::int32_t sample{};
            std::memcpy(&sample, bytes.data() + offset, sizeof(sample));
            const double normalized = static_cast<double>(sample) / 2147483648.0;
            result.peak = std::max(result.peak, static_cast<float>(std::fabs(normalized)));
            sum_squares += normalized * normalized;
            result.clipped += sample == INT32_MAX || sample == INT32_MIN ? 1U : 0U;
        }
    }

    result.rms = samples == 0U ? 0.0F : static_cast<float>(std::sqrt(sum_squares / static_cast<double>(samples)));
    return result;
}

[[nodiscard]] Status map_open_error(MMRESULT result, const char* refused) noexcept
{
    if (result == WAVERR_BADFORMAT)
    {
        return {StatusCode::unavailable, refused};
    }

    if (result == MMSYSERR_BADDEVICEID || result == MMSYSERR_NODRIVER)
    {
        return {StatusCode::unavailable, "WinMM device is not present"};
    }

    if (result == MMSYSERR_ALLOCATED)
    {
        return {StatusCode::busy, "WinMM device is already allocated"};
    }

    return {StatusCode::io_error, "WinMM open failed"};
}

void copy_text(char* into, std::size_t capacity, const char* from) noexcept
{
    const std::size_t length = std::min(capacity - 1U, std::strlen(from));
    std::memcpy(into, from, length);
    into[length] = '\0';
}

struct WinmmStream
{
    bool open{};
    bool started{};
    UINT device_id{WAVE_MAPPER};
    AudioFormat format{};
    std::uint16_t frames_per_block{};
    std::size_t bytes_per_block{};
    HWAVEIN input{};
    HWAVEOUT output{};
    HANDLE event{};
    std::thread worker{};
    std::atomic<bool> running{};
    std::array<WAVEHDR, buffer_count> headers{};
    std::unique_ptr<std::byte[]> storage{};
    NativeAudioRawSink* sink{};
    NativeAudioRawSource* source{};
    std::uint64_t position{};
    // Oldest-queued buffer cursor: devices complete buffers in queue order,
    // and publishing in any other order would fabricate contiguous positions.
    unsigned next_header{};
    std::atomic<float> peak{};
    std::atomic<float> rms{};
    std::atomic<std::uint64_t> clipped{};
    std::atomic<std::uint64_t> meter_end_frame{};
    std::atomic<std::uint64_t> measured_blocks{};
    std::atomic<std::uint64_t> captured_blocks{};
    std::atomic<std::uint64_t> played_blocks{};
    std::atomic<std::uint64_t> completed_playback_blocks{};
    std::atomic<std::uint32_t> capture_overruns{};
    std::atomic<std::uint32_t> output_underruns{};
    std::atomic<std::uint32_t> device_errors{};

    void note_measurement(std::span<const std::byte> block, std::uint64_t end_frame) noexcept
    {
        const auto measured = measure_block(block, format);
        peak.store(measured.peak);
        rms.store(measured.rms);
        clipped.fetch_add(measured.clipped);
        meter_end_frame.store(end_frame);
        measured_blocks.fetch_add(1U);
    }
};

[[nodiscard]] Status resolve_device(AudioDirection direction, const NativeAudioDeviceSelector& selector, UINT& device_id) noexcept
{
    if (selector.use_default)
    {
        // The system default is an explicit choice, never a fallback.
        device_id = WAVE_MAPPER;
        return Status::success();
    }

    const UINT device_count = direction == AudioDirection::capture ? waveInGetNumDevs() : waveOutGetNumDevs();

    if (selector.native_index >= device_count)
    {
        return {StatusCode::unavailable, "requested WinMM device index does not exist"};
    }

    if (selector.expected_name[0] != '\0')
    {
        // Stale-index guard: the device at this index must still report
        // exactly the expected name; a mismatch refuses, never remaps.
        if (direction == AudioDirection::capture)
        {
            WAVEINCAPSA capabilities{};

            if (waveInGetDevCapsA(selector.native_index, &capabilities, sizeof(capabilities)) != MMSYSERR_NOERROR ||
                std::strncmp(capabilities.szPname, selector.expected_name.data(), sizeof(capabilities.szPname)) != 0)
            {
                return {StatusCode::unavailable, "WinMM capture device at the index no longer matches the expected name"};
            }
        }
        else
        {
            WAVEOUTCAPSA capabilities{};

            if (waveOutGetDevCapsA(selector.native_index, &capabilities, sizeof(capabilities)) != MMSYSERR_NOERROR ||
                std::strncmp(capabilities.szPname, selector.expected_name.data(), sizeof(capabilities.szPname)) != 0)
            {
                return {StatusCode::unavailable, "WinMM playback device at the index no longer matches the expected name"};
            }
        }
    }

    device_id = selector.native_index;
    return Status::success();
}

class WinmmAudioBackend final : public NativeAudioBackend
{
public:
    WinmmAudioBackend() noexcept = default;

    ~WinmmAudioBackend() noexcept override
    {
        for (const auto endpoint : {NativeAudioEndpoint::capture, NativeAudioEndpoint::playback, NativeAudioEndpoint::monitor})
        {
            static_cast<void>(stop_checked(endpoint));
            static_cast<void>(close_checked(endpoint));
        }
    }

    [[nodiscard]] Result<AudioListResult> enumerate(AudioDirection direction, std::span<AudioDeviceDescriptor> output) noexcept override
    {
        const UINT device_count = direction == AudioDirection::capture ? waveInGetNumDevs() : waveOutGetNumDevs();
        AudioListResult result{};
        const std::size_t total = static_cast<std::size_t>(device_count) + 1U; // + the explicit default entry

        for (std::size_t entry = 0U; entry < total; ++entry)
        {
            if (result.count >= output.size())
            {
                result.truncated = true;
                break;
            }

            AudioDeviceDescriptor descriptor{};
            descriptor.direction = direction;

            if (entry == 0U)
            {
                copy_text(descriptor.id.value.data(), descriptor.id.value.size(), "default");
                copy_text(descriptor.name.data(), descriptor.name.size(), "System default (wave mapper)");
                descriptor.is_default = true;
            }
            else
            {
                const auto index = static_cast<UINT>(entry - 1U);
                char driver_name[32U] = {};

                if (direction == AudioDirection::capture)
                {
                    WAVEINCAPSA capabilities{};

                    if (waveInGetDevCapsA(index, &capabilities, sizeof(capabilities)) != MMSYSERR_NOERROR)
                    {
                        continue;
                    }

                    copy_text(driver_name, sizeof(driver_name), capabilities.szPname);
                }
                else
                {
                    WAVEOUTCAPSA capabilities{};

                    if (waveOutGetDevCapsA(index, &capabilities, sizeof(capabilities)) != MMSYSERR_NOERROR)
                    {
                        continue;
                    }

                    copy_text(driver_name, sizeof(driver_name), capabilities.szPname);
                }

                static_cast<void>(std::snprintf(descriptor.id.value.data(), descriptor.id.value.size(), "%u|%s", index, driver_name));
                copy_text(descriptor.name.data(), descriptor.name.size(), driver_name);
            }

            output[result.count] = descriptor;
            ++result.count;
        }

        if (output.size() < total && result.count == output.size())
        {
            result.truncated = true;
        }

        return result;
    }

    [[nodiscard]] Status selector_from_id(const AudioDeviceId& id, NativeAudioDeviceSelector& selector) const noexcept override { return parse_device_id(id, selector); }

    [[nodiscard]] Result<AudioListResult> formats(AudioDirection direction, const NativeAudioDeviceSelector& selector, std::span<AudioFormat> output) noexcept override
    {
        UINT device_id{};

        if (const Status resolved = resolve_device(direction, selector, device_id); !resolved.is_ok())
        {
            return resolved;
        }

        // Known supported choices - the generic candidate matrix filtered by
        // what the SELECTED DEVICE actually supports. The permissive WinMM
        // QUERY only gates the transport (the shared-mode engine would accept
        // and convert nearly anything); the ENDPOINT answer comes from the
        // exclusive-mode capability probe, and a broken probe answers
        // unavailable rather than the generic menu.
        constexpr std::array<std::uint32_t, 8U> rates{8000U, 11025U, 16000U, 22050U, 44100U, 48000U, 96000U, 192000U};
        std::array<AudioFormat, 64U> candidates{};
        std::size_t candidate_count = 0U;

        for (const auto rate : rates)
        {
            for (unsigned shape = 0U; shape < 4U; ++shape)
            {
                for (std::uint8_t channels = 1U; channels <= 2U; ++channels)
                {
                    candidates[candidate_count++] = shape == 0U   ? canonical_format(rate, AudioEncoding::signed_pcm, 16U, 16U, channels)
                                                    : shape == 1U ? canonical_format(rate, AudioEncoding::signed_pcm, 32U, 24U, channels)
                                                    : shape == 2U ? canonical_format(rate, AudioEncoding::signed_pcm, 32U, 32U, channels)
                                                                  : canonical_format(rate, AudioEncoding::ieee_float, 32U, 32U, channels);
                }
            }
        }

        AudioListResult result{};
        const bool probed = capability::filter_supported(
            std::span{candidates}.first(candidate_count), [&](const AudioFormat& candidate) noexcept { return mProbe.supports(direction, device_id == WAVE_MAPPER, device_id, candidate); },
            [&](const AudioFormat& candidate) noexcept { return query_format(direction, device_id, candidate); },
            [&](const AudioFormat& candidate) noexcept
            {
                if (result.count < output.size())
                {
                    output[result.count] = candidate;
                }
                else
                {
                    result.truncated = true;
                }

                ++result.count;
            });

        if (!probed)
        {
            return Status{StatusCode::unavailable, "the endpoint capability probe is unavailable for this device"};
        }

        result.count = std::min(result.count, output.size());
        return result;
    }

    [[nodiscard]] Status test_format(AudioDirection direction, const NativeAudioDeviceSelector& selector, const AudioFormat& format) noexcept override
    {
        if (!well_formed(format))
        {
            return {StatusCode::invalid_argument, "malformed audio format request"};
        }

        if (!backend_expressible(format))
        {
            return {StatusCode::unavailable, "this backend cannot express the requested format shape"};
        }

        UINT device_id{};

        if (const Status resolved = resolve_device(direction, selector, device_id); !resolved.is_ok())
        {
            return resolved;
        }

        // The endpoint's own answer first - software-converted acceptance is
        // never claimed as device support - then the transport gate.
        switch (mProbe.supports(direction, device_id == WAVE_MAPPER, device_id, format))
        {
        case capability::ProbeAnswer::failed:
            return {StatusCode::unavailable, "the endpoint capability probe is unavailable for this device"};
        case capability::ProbeAnswer::unsupported:
            return {StatusCode::unavailable, "the audio endpoint does not support the exact requested format"};
        case capability::ProbeAnswer::supported:
            break;
        }

        return query_format(direction, device_id, format) ? Status::success() : Status{StatusCode::unavailable, "WinMM device does not support the exact requested format"};
    }

    [[nodiscard]] Status open_capture(const NativeAudioDeviceSelector& selector, const AudioFormat& format, std::uint16_t frames_per_block, NativeAudioRawSink& sink) noexcept override
    {
        if (const Status admitted = admit_open(mCapture, selector, AudioDirection::capture, format, frames_per_block); !admitted.is_ok())
        {
            return admitted;
        }

        const auto extensible = make_extensible(format);
        const MMRESULT result = waveInOpen(&mCapture.input, mCapture.device_id, &extensible.Format, reinterpret_cast<DWORD_PTR>(mCapture.event), 0U, CALLBACK_EVENT | WAVE_FORMAT_DIRECT);

        if (result != MMSYSERR_NOERROR)
        {
            release_prepared(mCapture);
            return map_open_error(result, "WinMM capture device does not support the exact requested format");
        }

        for (auto& header : mCapture.headers)
        {
            if (waveInPrepareHeader(mCapture.input, &header, sizeof(header)) != MMSYSERR_NOERROR || waveInAddBuffer(mCapture.input, &header, sizeof(header)) != MMSYSERR_NOERROR)
            {
                return rollback_failed_open(mCapture, "WinMM capture buffer preparation failed");
            }
        }

        mCapture.sink = &sink;
        mCapture.open = true;
        return Status::success();
    }

    [[nodiscard]] Status open_output(NativeAudioEndpoint endpoint, const NativeAudioDeviceSelector& selector, const AudioFormat& format, std::uint16_t frames_per_block,
                                     NativeAudioRawSource& source) noexcept override
    {
        if (endpoint == NativeAudioEndpoint::capture)
        {
            return {StatusCode::invalid_argument, "capture is not an output endpoint"};
        }

        WinmmStream& stream = stream_of(endpoint);

        if (const Status admitted = admit_open(stream, selector, AudioDirection::playback, format, frames_per_block); !admitted.is_ok())
        {
            return admitted;
        }

        const auto extensible = make_extensible(format);
        const MMRESULT result = waveOutOpen(&stream.output, stream.device_id, &extensible.Format, reinterpret_cast<DWORD_PTR>(stream.event), 0U, CALLBACK_EVENT | WAVE_FORMAT_DIRECT);

        if (result != MMSYSERR_NOERROR)
        {
            release_prepared(stream);
            return map_open_error(result, "WinMM playback device does not support the exact requested format");
        }

        // Output buffers are prepared HERE, before any write ever sees them.
        for (auto& header : stream.headers)
        {
            if (waveOutPrepareHeader(stream.output, &header, sizeof(header)) != MMSYSERR_NOERROR)
            {
                return rollback_failed_open(stream, "WinMM playback buffer preparation failed");
            }
        }

        stream.source = &source;
        stream.open = true;
        return Status::success();
    }

    [[nodiscard]] Result<NativeAudioActualState> actual_state(NativeAudioEndpoint endpoint) const noexcept override
    {
        const WinmmStream& stream = stream_of(endpoint);

        if (!stream.open)
        {
            return Status{StatusCode::unavailable, "WinMM stream is not open"};
        }

        // This is the APPLICATION STREAM the backend delivers byte-unchanged.
        // WAVE_FORMAT_DIRECT forbids ACM conversion of it, but the Windows
        // audio engine's device format is a separate matter: nothing here
        // claims the physical endpoint runs this format natively.
        NativeAudioActualState state{};
        state.format = stream.format;
        state.frames_per_block = stream.frames_per_block;
        state.driver_level_control = false; // WinMM exposes no physical level control
        return state;
    }

    [[nodiscard]] Status start(NativeAudioEndpoint endpoint) noexcept override
    {
        WinmmStream& stream = stream_of(endpoint);

        if (!stream.open || stream.started)
        {
            return {StatusCode::invalid_argument, "WinMM stream is not startable"};
        }

        if (endpoint == NativeAudioEndpoint::capture)
        {
            if (waveInStart(stream.input) != MMSYSERR_NOERROR)
            {
                return {StatusCode::io_error, "waveInStart failed"};
            }

            stream.running.store(true);
            stream.worker = std::thread{[this] { capture_worker(); }};
        }
        else
        {
            // Pre-fill and submit every buffer; short fills are truthful
            // underruns padded with digital silence, never stretched. A
            // failed initial queue FAILS the start: reset reclaims whatever
            // was queued and the stream stays open and stopped for retry.
            for (auto& header : stream.headers)
            {
                if (!fill_and_write(stream, header))
                {
                    static_cast<void>(waveOutReset(stream.output));
                    stream.next_header = 0U;
                    return {StatusCode::io_error, "WinMM playback start could not queue its buffers"};
                }
            }

            stream.running.store(true);
            stream.worker = std::thread{[this, &stream] { output_worker(stream); }};
        }

        stream.started = true;
        return Status::success();
    }

    [[nodiscard]] Status stop_checked(NativeAudioEndpoint endpoint) noexcept override
    {
        WinmmStream& stream = stream_of(endpoint);

        if (!stream.open || !stream.started)
        {
            return Status::success();
        }

        // The worker retires FIRST, so a reset-returned buffer can never be
        // counted as played, refilled or requeued. Only then does reset
        // reclaim the queued buffers; its failure retains the stream and its
        // resources for the same owner's retry.
        stream.running.store(false);
        static_cast<void>(SetEvent(stream.event));

        if (stream.worker.joinable())
        {
            stream.worker.join();
        }

        const MMRESULT result = endpoint == NativeAudioEndpoint::capture ? waveInReset(stream.input) : waveOutReset(stream.output);

        if (result != MMSYSERR_NOERROR)
        {
            return {StatusCode::io_error, "WinMM reset failed; stream retained for retry"};
        }

        stream.next_header = 0U;
        stream.started = false;
        return Status::success();
    }

    [[nodiscard]] Status close_checked(NativeAudioEndpoint endpoint) noexcept override
    {
        WinmmStream& stream = stream_of(endpoint);

        if (!stream.open)
        {
            return Status::success();
        }

        if (stream.started)
        {
            return {StatusCode::busy, "stop the WinMM stream before closing it"};
        }

        // Buffers can be queued even though the stream never started (capture
        // queues them at open): reset returns them first, or unprepare would
        // be stuck STILLPLAYING. Queued ownership is independent of started.
        const MMRESULT reset = endpoint == NativeAudioEndpoint::capture ? waveInReset(stream.input) : waveOutReset(stream.output);

        if (reset != MMSYSERR_NOERROR)
        {
            return {StatusCode::io_error, "WinMM reset failed; stream retained for retry"};
        }

        for (auto& header : stream.headers)
        {
            if ((header.dwFlags & WHDR_PREPARED) == 0U)
            {
                continue;
            }

            const MMRESULT unprepared =
                endpoint == NativeAudioEndpoint::capture ? waveInUnprepareHeader(stream.input, &header, sizeof(header)) : waveOutUnprepareHeader(stream.output, &header, sizeof(header));

            if (unprepared != MMSYSERR_NOERROR)
            {
                return {StatusCode::io_error, "WinMM buffer retirement failed; stream retained for retry"};
            }
        }

        const MMRESULT closed = endpoint == NativeAudioEndpoint::capture ? waveInClose(stream.input) : waveOutClose(stream.output);

        if (closed != MMSYSERR_NOERROR)
        {
            return {StatusCode::io_error, "WinMM close failed; handle retained for retry"};
        }

        stream.input = nullptr;
        stream.output = nullptr;
        release_prepared(stream);
        stream.sink = nullptr;
        stream.source = nullptr;
        stream.position = 0U;
        stream.next_header = 0U;
        stream.open = false;
        return Status::success();
    }

    [[nodiscard]] Result<NativeAudioMeter> meter(NativeAudioEndpoint endpoint) const noexcept override
    {
        const WinmmStream& stream = stream_of(endpoint);

        if (!stream.open || stream.measured_blocks.load() == 0U)
        {
            return Status{StatusCode::unavailable, "no WinMM measurement available"};
        }

        NativeAudioMeter meter{};
        meter.peak_full_scale = stream.peak.load();
        meter.rms_full_scale = stream.rms.load();
        meter.clipped_samples = stream.clipped.load();
        meter.measured_blocks = stream.measured_blocks.load();
        meter.end_frame = stream.meter_end_frame.load();
        return meter;
    }

    // On modern Windows waveOutSetVolume adjusts the process/session volume,
    // not a physical device level, so offering it here would wrap software
    // gain as a hardware control. Physical level control is truthfully
    // unsupported through WinMM on every slot.
    [[nodiscard]] Result<std::uint8_t> set_level_percent(NativeAudioEndpoint, std::uint8_t) noexcept override
    {
        return Status{StatusCode::unavailable, "WinMM offers session volume, not a physical level control"};
    }

    [[nodiscard]] Result<std::uint8_t> level_percent(NativeAudioEndpoint) const noexcept override
    {
        return Status{StatusCode::unavailable, "WinMM offers session volume, not a physical level control"};
    }

    [[nodiscard]] NativeAudioStreamCounters counters(NativeAudioEndpoint endpoint) const noexcept override
    {
        const WinmmStream& stream = stream_of(endpoint);
        NativeAudioStreamCounters result{};
        result.captured_blocks = stream.captured_blocks.load();
        result.played_blocks = stream.played_blocks.load();
        result.completed_playback_blocks = stream.completed_playback_blocks.load();
        result.capture_overruns = stream.capture_overruns.load();
        result.output_underruns = stream.output_underruns.load();
        result.device_errors = stream.device_errors.load();
        return result;
    }

private:
    [[nodiscard]] WinmmStream& stream_of(NativeAudioEndpoint endpoint) noexcept
    {
        return endpoint == NativeAudioEndpoint::capture ? mCapture : endpoint == NativeAudioEndpoint::playback ? mPlayback : mMonitor;
    }

    [[nodiscard]] const WinmmStream& stream_of(NativeAudioEndpoint endpoint) const noexcept
    {
        return endpoint == NativeAudioEndpoint::capture ? mCapture : endpoint == NativeAudioEndpoint::playback ? mPlayback : mMonitor;
    }

    [[nodiscard]] static Status parse_device_id(const AudioDeviceId& id, NativeAudioDeviceSelector& selector) noexcept
    {
        // Owned, NUL-terminated with zero tail; reject rather than truncate.
        const auto terminator = std::find(id.value.begin(), id.value.end(), '\0');

        if (terminator == id.value.begin() || terminator == id.value.end() || !std::all_of(terminator, id.value.end(), [](char byte) { return byte == '\0'; }))
        {
            return {StatusCode::invalid_argument, "malformed audio device identity"};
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
            return {StatusCode::invalid_argument, "unknown audio device identity form"};
        }

        std::uint32_t index = 0U;

        for (const char* digit = id.value.data(); digit != separator; ++digit)
        {
            if (*digit < '0' || *digit > '9' || index > 0x0FFFFFFFU)
            {
                return {StatusCode::invalid_argument, "unknown audio device identity form"};
            }

            index = index * 10U + static_cast<std::uint32_t>(*digit - '0');
        }

        selector.use_default = false;
        selector.native_index = index;
        copy_text(selector.expected_name.data(), selector.expected_name.size(), separator + 1U);
        return Status::success();
    }

    [[nodiscard]] static bool query_format(AudioDirection direction, UINT device_id, const AudioFormat& format) noexcept
    {
        if (!backend_expressible(format))
        {
            return false;
        }

        const auto extensible = make_extensible(format);

        // WAVE_FORMAT_QUERY tests without opening; WAVE_FORMAT_DIRECT forbids
        // ACM conversion, so acceptance means the application stream is
        // carried exactly as given.
        const MMRESULT result = direction == AudioDirection::capture ? waveInOpen(nullptr, device_id, &extensible.Format, 0U, 0U, WAVE_FORMAT_QUERY | WAVE_FORMAT_DIRECT)
                                                                     : waveOutOpen(nullptr, device_id, &extensible.Format, 0U, 0U, WAVE_FORMAT_QUERY | WAVE_FORMAT_DIRECT);
        return result == MMSYSERR_NOERROR;
    }

    [[nodiscard]] Status admit_open(WinmmStream& stream, const NativeAudioDeviceSelector& selector, AudioDirection direction, const AudioFormat& format, std::uint16_t frames_per_block) noexcept
    {
        if (stream.open)
        {
            return {StatusCode::invalid_argument, "WinMM stream is already open"};
        }

        if (!well_formed(format) || frames_per_block == 0U)
        {
            return {StatusCode::invalid_argument, "malformed audio format request"};
        }

        if (!backend_expressible(format))
        {
            return {StatusCode::unavailable, "this backend cannot express the requested format shape"};
        }

        UINT device_id{};

        if (const Status resolved = resolve_device(direction, selector, device_id); !resolved.is_ok())
        {
            return resolved;
        }

        // Admission runs the same endpoint-truth probe as the capability
        // answers: no-silent-conversion holds end to end, and a format the
        // endpoint does not support is refused before anything opens.
        switch (mProbe.supports(direction, device_id == WAVE_MAPPER, device_id, format))
        {
        case capability::ProbeAnswer::failed:
            return {StatusCode::unavailable, "the endpoint capability probe is unavailable for this device"};
        case capability::ProbeAnswer::unsupported:
            return {StatusCode::unavailable, "the audio endpoint does not support the exact requested format"};
        case capability::ProbeAnswer::supported:
            break;
        }

        stream.device_id = device_id;
        stream.format = format;
        stream.frames_per_block = frames_per_block;
        stream.bytes_per_block = bytes_per_frame(format) * frames_per_block;
        stream.storage.reset(new (std::nothrow) std::byte[stream.bytes_per_block * buffer_count]{});
        stream.event = CreateEventA(nullptr, FALSE, FALSE, nullptr);

        if (stream.storage == nullptr || stream.event == nullptr)
        {
            release_prepared(stream);
            return {StatusCode::unavailable, "cannot allocate WinMM stream resources"};
        }

        for (unsigned index = 0U; index < buffer_count; ++index)
        {
            stream.headers[index] = {};
            stream.headers[index].lpData = reinterpret_cast<LPSTR>(stream.storage.get() + static_cast<std::size_t>(index) * stream.bytes_per_block);
            stream.headers[index].dwBufferLength = static_cast<DWORD>(stream.bytes_per_block);
        }

        stream.position = 0U;
        stream.next_header = 0U;
        stream.peak.store(0.0F);
        stream.rms.store(0.0F);
        stream.clipped.store(0U);
        stream.measured_blocks.store(0U);
        return Status::success();
    }

    // Orderly rollback of a partially initialized open: reset returns any
    // queued buffer to the application, prepared headers are unprepared, then
    // the handle closes. If ANY step fails, every resource and the live
    // handle are RETAINED (the stream stays open for checked retirement), so
    // the driver can never keep pointers into freed memory.
    [[nodiscard]] static Status rollback_failed_open(WinmmStream& stream, const char* original_failure) noexcept
    {
        const bool capture = stream.input != nullptr;
        bool clean = capture ? waveInReset(stream.input) == MMSYSERR_NOERROR : waveOutReset(stream.output) == MMSYSERR_NOERROR;

        for (auto& header : stream.headers)
        {
            if (!clean || (header.dwFlags & WHDR_PREPARED) == 0U)
            {
                continue;
            }

            clean = (capture ? waveInUnprepareHeader(stream.input, &header, sizeof(header)) : waveOutUnprepareHeader(stream.output, &header, sizeof(header))) == MMSYSERR_NOERROR;
        }

        if (clean)
        {
            clean = (capture ? waveInClose(stream.input) : waveOutClose(stream.output)) == MMSYSERR_NOERROR;
        }

        if (!clean)
        {
            stream.open = true; // resources retained; close_checked retires them
            return {StatusCode::io_error, "WinMM open rollback failed; stream retained for checked retirement"};
        }

        stream.input = nullptr;
        stream.output = nullptr;
        release_prepared(stream);
        return {StatusCode::io_error, original_failure};
    }

    static void release_prepared(WinmmStream& stream) noexcept
    {
        if (stream.event != nullptr)
        {
            static_cast<void>(CloseHandle(stream.event));
            stream.event = nullptr;
        }

        stream.storage.reset();
    }

    void capture_worker() noexcept
    {
        while (mCapture.running.load())
        {
            static_cast<void>(WaitForSingleObject(mCapture.event, 100U));

            // Oldest queued buffer first: the device completes buffers in
            // queue order, and any other publication order would fabricate
            // apparently contiguous positions out of reordered blocks.
            while (mCapture.running.load())
            {
                auto& header = mCapture.headers[mCapture.next_header];

                if ((header.dwFlags & WHDR_DONE) == 0U)
                {
                    break;
                }

                const auto frames = static_cast<std::uint32_t>(header.dwBytesRecorded / bytes_per_frame(mCapture.format));

                if (frames != 0U)
                {
                    const std::span<const std::byte> block{reinterpret_cast<const std::byte*>(header.lpData), static_cast<std::size_t>(header.dwBytesRecorded)};
                    const auto completed = mCapture.captured_blocks.fetch_add(1U) + 1U;
                    mCapture.sink->on_capture_completed(completed);
                    mCapture.note_measurement(block, mCapture.position + frames);
                    mCapture.sink->on_captured(block, mCapture.position, frames);
                    mCapture.position += frames;
                }

                header.dwFlags &= ~static_cast<DWORD>(WHDR_DONE);
                header.dwBytesRecorded = 0U;

                if (waveInAddBuffer(mCapture.input, &header, sizeof(header)) != MMSYSERR_NOERROR)
                {
                    mCapture.capture_overruns.fetch_add(1U);
                    mCapture.device_errors.fetch_add(1U);
                }

                mCapture.next_header = (mCapture.next_header + 1U) % buffer_count;
            }
        }
    }

    [[nodiscard]] static bool fill_and_write(WinmmStream& stream, WAVEHDR& header) noexcept
    {
        const std::span<std::byte> block{reinterpret_cast<std::byte*>(header.lpData), stream.bytes_per_block};
        const std::uint32_t filled = stream.source->fill_playback(block, stream.position, stream.frames_per_block);
        const std::uint32_t frames = std::min<std::uint32_t>(filled, stream.frames_per_block);

        if (frames < stream.frames_per_block)
        {
            // Digital silence for the shortfall, truthfully counted. Nothing
            // is stretched or rescaled.
            std::fill(block.begin() + static_cast<std::ptrdiff_t>(frames * bytes_per_frame(stream.format)), block.end(), std::byte{});
            stream.output_underruns.fetch_add(1U);
        }

        stream.position += stream.frames_per_block;
        stream.note_measurement(block, stream.position);
        header.dwFlags &= ~static_cast<DWORD>(WHDR_DONE);

        if (waveOutWrite(stream.output, &header, sizeof(header)) != MMSYSERR_NOERROR)
        {
            stream.device_errors.fetch_add(1U);
            return false;
        }

        stream.played_blocks.fetch_add(1U);
        return true;
    }

    static void output_worker(WinmmStream& stream) noexcept
    {
        while (stream.running.load())
        {
            static_cast<void>(WaitForSingleObject(stream.event, 100U));

            // Oldest queued buffer first, exactly as the device returns them.
            while (stream.running.load())
            {
                auto& header = stream.headers[stream.next_header];

                if ((header.dwFlags & WHDR_DONE) == 0U)
                {
                    break;
                }

                // The device returned this buffer after playing it: the
                // played-completion basis the host's output grant uses. Only
                // the retired-worker stop sequence resets buffers, so a
                // cancelled buffer can never be credited here.
                stream.completed_playback_blocks.fetch_add(1U);
                stream.source->on_playback_completed();
                static_cast<void>(fill_and_write(stream, header)); // failures are counted
                stream.next_header = (stream.next_header + 1U) % buffer_count;
            }
        }
    }

    WinmmStream mCapture{};
    WinmmStream mPlayback{};
    WinmmStream mMonitor{};
    WinmmEndpointProbe mProbe{};
};

} // namespace

NativeAudioBackend* create_platform_audio_backend() noexcept
{
    return new (std::nothrow) WinmmAudioBackend{};
}

} // namespace modem_modules
