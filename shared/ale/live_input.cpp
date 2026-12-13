/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/live_input.hpp"

#include <algorithm>
#include <limits>

namespace modem_app
{

static constexpr auto gate_closed = std::numeric_limits<std::uint64_t>::max();
static constexpr std::uint64_t gate_slot_radix = 256U;
static_assert(AleScanCoordinator::maximum_channels + 1U < gate_slot_radix);

AleLiveInput::AleLiveInput(AleCaptureDevice& device, const AleReceiveClock& clock) noexcept : mDevice{device}, mClock{clock} {}

AleLiveInput::~AleLiveInput() noexcept
{
    if (const auto stopped = stop_and_drain(); !stopped.is_ok())
    {
        ::modem::common::critical_error(stopped);
    }
}

// 50K view: Acquire one capture source and then start the DSP worker.
// Detailed view: Early device callbacks can only fill preallocated buffers.
// No observation can escape before device start succeeds. On failure leave the
// service's start rollback to retire partially acquired input and the decoder.
// 5th-grade view: Get the input running safely before listening to what it heard.
Status AleLiveInput::start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept
{
    const auto identity_end = std::ranges::find(profile.input_identity, '\0');
    const std::string_view identity{profile.input_identity.begin(), identity_end};
    if (profile.source != AleSourceKind::live || mDevice.is_open() || mWorker.joinable() || identity.empty() || identity_end == profile.input_identity.end())
    {
        return {StatusCode::invalid_argument, "Live ALE Start needs a live profile and a stopped device"};
    }

    if (mInputIdentity != profile.input_identity)
    {
        mReceiveLevel.reset();
        mInputIdentity = profile.input_identity;
    }
    mDeviceEpoch = {epoch.session, 0U};
    mNextPosition = {1U, 0U};
    mGapPending = false;
    mWritten.store(0U, std::memory_order_relaxed);
    mRead.store(0U, std::memory_order_relaxed);
    mCaptured.store(0U, std::memory_order_relaxed);
    mProcessed.store(0U, std::memory_order_relaxed);
    mDropped.store(0U, std::memory_order_relaxed);
    mGaps.store(0U, std::memory_order_relaxed);
    mWorkerFailed.store(false, std::memory_order_relaxed);
    mStopping.store(false, std::memory_order_relaxed);
    mActivityTag.store(0U, std::memory_order_relaxed);
    mActivityData.store(0U, std::memory_order_relaxed);
    mActivityMuteRevision.store(0U, std::memory_order_relaxed);
    mMuteRevision.store(0U, std::memory_order_relaxed);
    mWorkerMuteRevision = 0U;
    mProtocolAdmission.store(0U, std::memory_order_relaxed);
    mWorkerProtocolAdmission = 0U;
    mProtocolWritten.store(0U, std::memory_order_relaxed);
    mProtocolRead.store(0U, std::memory_order_relaxed);
    mProtocolDropped.store(0U, std::memory_order_relaxed);
    mGateTag.store(mScanChannelCount == 0U ? 0U : gate_closed, std::memory_order_relaxed);
    mPresenceFilled = 0U;
    mPresenceCount = 0U;
    mLastCapturedCount = 0U;
    mLastCapture = mClock.now().monotonic;

    mControlError = mDecoder.open(epoch, sink, 1U, this);
    if (!mControlError.is_ok())
    {
        return mControlError;
    }

    mDecoderOpened = true;
    if (mScanChannelCount == 0U)
    {
        const auto started = start_capture();
        if (!started.is_ok())
        {
            return started;
        }
    }

    mRunning = true;
    mWorker = std::thread{[this]() noexcept { run(); }};
    return Status::success();
}

Status AleLiveInput::stop_and_drain() noexcept
{
    set_protocol_observations(false);
    const auto retired = retire_capture();
    if (!retired.is_ok())
    {
        return retired;
    }

    mRunning = false;
    if (mWorker.joinable())
    {
        mStopping.store(true, std::memory_order_release);
        mWorker.join();
        mDecoderOpened = false;
    }

    if (mDecoderOpened)
    {
        report_decoder_status(mDecoder.finish());
        mDecoderOpened = false;
    }

    return Status::success();
}

// 50K view: Restart capture only from a proven closed stream.
// Detailed view: A new device binding and sample segment exclude driver
// buffers captured before the previous stream was retired. A late callback
// carries the previous binding even when the service session stays the same.
// 5th-grade view: Start with a clean sound stream when changing channels.
Status AleLiveInput::start_capture() noexcept
{
    if (mDevice.is_open() || mDeviceEpoch.generation == std::numeric_limits<AleConfigurationGeneration>::max())
    {
        return {StatusCode::busy, "Retire the previous ALE capture binding before opening a new one"};
    }

    if (mDeviceEpoch.generation != 0U)
    {
        ++mNextPosition.segment;
        mGapPending = true;
    }

    ++mDeviceEpoch.generation;
    mControlError = mDevice.open(mInputIdentity.data(), mDeviceEpoch, *this);
    if (!mControlError.is_ok())
    {
        return mControlError;
    }

    if (mReceiveLevel)
    {
        const auto level = mDevice.set_level(*mReceiveLevel);
        if (!level)
        {
            mControlError = level.error();
            return mControlError;
        }
        mReceiveLevel = level.value();
    }

    mAccepting.store(true, std::memory_order_release);
    mControlError = mDevice.start();
    mCaptureRunning = mControlError.is_ok();
    mLastCapturedCount = mCaptured.load(std::memory_order_relaxed);
    mLastCapture = mClock.now().monotonic;
    return mControlError;
}

Status AleLiveInput::retire_capture() noexcept
{
    if (mDevice.is_open())
    {
        const auto stopped = mDevice.stop();
        if (!stopped.is_ok())
        {
            mControlError = stopped;
            return stopped;
        }
    }

    mAccepting.store(false, std::memory_order_release);
    mCaptureRunning = false;
    if (mDevice.is_open())
    {
        const auto closed = mDevice.close();
        if (!closed.is_ok())
        {
            mControlError = closed;
            return closed;
        }
    }
    return Status::success();
}

AleLiveSnapshot AleLiveInput::live_snapshot() noexcept
{
    AleLiveSnapshot result{.captured_samples = mCaptured.load(std::memory_order_relaxed),
                           .processed_samples = mProcessed.load(std::memory_order_relaxed),
                           .dropped_blocks = mDropped.load(std::memory_order_relaxed),
                           .capture_gaps = mGaps.load(std::memory_order_relaxed)};
    if (!mControlError.is_ok() || mWorkerFailed.load(std::memory_order_relaxed) || (mDevice.is_open() && mDevice.stream_errors() != 0U))
    {
        result.phase = AleLivePhase::faulted;
        result.error = mControlError.is_ok() ? Status{StatusCode::io_error, "ALE capture or decoder reported a stream error"} : mControlError;
        return result;
    }

    if (!mRunning)
    {
        return result;
    }

    const auto now = mClock.now().monotonic;
    if (mLastCapturedCount != result.captured_samples)
    {
        mLastCapture = now;
        mLastCapturedCount = result.captured_samples;
    }

    if (mCaptureRunning && now - mLastCapture >= capture_stall_timeout)
    {
        result.phase = AleLivePhase::stalled;
        result.error = {StatusCode::timeout, "ALE input has stopped delivering samples"};
    }
    else
    {
        result.phase = AleLivePhase::running;
    }

    return result;
}

Result<std::uint8_t> AleLiveInput::set_receive_level(std::uint8_t percent) noexcept
{
    if (percent > 100U || !mCaptureRunning)
    {
        return Status{StatusCode::invalid_argument, "ALE receive level requires a live input and percent between 0 and 100"};
    }

    const auto level = mDevice.set_level(percent);
    if (level)
    {
        mReceiveLevel = level.value();
    }
    return level;
}

Status AleLiveInput::configure_channels(std::span<const AleScanChannel> channels) noexcept
{
    if (mDevice.is_open() || mWorker.joinable())
    {
        return {StatusCode::busy, "Stop ALE capture before configuring scan channels"};
    }
    if (channels.size() > mScanChannels.size())
    {
        return {StatusCode::invalid_configuration, "ALE scan list exceeds capture capacity"};
    }
    std::ranges::copy(channels, mScanChannels.begin());
    mScanChannelCount = channels.size();
    mGateTag.store(channels.empty() ? 0U : gate_closed, std::memory_order_release);
    return Status::success();
}

Status AleLiveInput::suspend_samples() noexcept
{
    close_channel_admission();
    return retire_capture();
}

void AleLiveInput::close_channel_admission() noexcept
{
    mGateTag.store(gate_closed, std::memory_order_release);
}

Result<std::uint64_t> AleLiveInput::admit_channel(std::size_t channel) noexcept
{
    if (!mRunning || channel >= mScanChannelCount || mGateTag.load(std::memory_order_acquire) != gate_closed)
    {
        return Status{StatusCode::unavailable, "Confirmed ALE channel requires running capture and a configured channel"};
    }
    if (mGateRevision >= gate_closed / gate_slot_radix - 1U)
    {
        return Status{StatusCode::unavailable, "ALE capture channel tags exhausted"};
    }
    const auto opened = start_capture();
    if (!opened.is_ok())
    {
        return opened;
    }

    const auto tag = ++mGateRevision * gate_slot_radix + channel + 1U;
    mGateTag.store(tag, std::memory_order_release);
    return tag;
}

std::optional<AleScanActivity> AleLiveInput::activity() const noexcept
{
    const auto tag = mActivityTag.load(std::memory_order_acquire);
    const auto mute_revision = mActivityMuteRevision.load(std::memory_order_acquire);
    if (tag == 0U || tag != mGateTag.load(std::memory_order_acquire) || mute_revision != mMuteRevision.load(std::memory_order_acquire))
    {
        return std::nullopt;
    }
    const auto data = mActivityData.load(std::memory_order_acquire);
    if (mActivityMuteRevision.load(std::memory_order_acquire) != mute_revision || mActivityTag.load(std::memory_order_acquire) != tag)
    {
        return std::nullopt;
    }
    return AleScanActivity{tag, data / 2U, data % 2U != 0U};
}

// 50K view: Separate microphone data before and after our own transmission.
// Detailed view: Preserve the confirmed tune identity while retiring the old
// capture binding. Keep publication retired on any failure. Only reopen the
// gate after checked startup of a fresh capture binding.
// 5th-grade view: Start listening again with clean sound after speaking.
Status AleLiveInput::set_transmit_muted(bool muted) noexcept
{
    const auto revision = mMuteRevision.load(std::memory_order_relaxed);
    const bool already_muted = revision % 2U != 0U;
    if (muted)
    {
        if (!already_muted)
        {
            const auto tag = mGateTag.load(std::memory_order_acquire);
            if (!mCaptureRunning || tag == 0U || tag == gate_closed)
            {
                return {StatusCode::unavailable, "ALE transmission requires an active confirmed capture stream"};
            }
            const auto healthy = capture_health();
            if (!healthy.is_ok())
            {
                return healthy;
            }
            mMuteRevision.store(revision + 1U, std::memory_order_release);
        }
        return retire_capture();
    }
    if (!already_muted)
    {
        return Status::success();
    }

    if (mRunning && mGateTag.load(std::memory_order_acquire) != gate_closed)
    {
        const auto retired = retire_capture();
        if (!retired.is_ok())
        {
            return retired;
        }
        const auto restarted = start_capture();
        if (!restarted.is_ok())
        {
            return restarted;
        }
    }
    mMuteRevision.store(revision + 1U, std::memory_order_release);
    return Status::success();
}

void AleLiveInput::set_protocol_observations(bool enabled) noexcept
{
    const auto revision = mProtocolAdmission.load(std::memory_order_relaxed);
    if ((revision % 2U != 0U) != enabled)
    {
        mProtocolAdmission.store(revision + 1U, std::memory_order_release);
    }
}

std::uint64_t AleLiveInput::dropped_protocol_observations() const noexcept
{
    return mProtocolDropped.load(std::memory_order_relaxed);
}

Result<AleProtocolObservation> AleLiveInput::poll_protocol_observation() noexcept
{
    for (std::size_t i = 0U; i < protocol_queue_capacity; ++i)
    {
        const auto read = mProtocolRead.load(std::memory_order_relaxed);
        if (read == mProtocolWritten.load(std::memory_order_acquire))
        {
            break;
        }
        const auto event = mProtocolEvents.at(read % protocol_queue_capacity);
        mProtocolRead.store(read + 1U, std::memory_order_release);
        if (event.admission_revision == mProtocolAdmission.load(std::memory_order_acquire) && event.mute_revision == mMuteRevision.load(std::memory_order_acquire) &&
            event.observation.channel_generation == mGateTag.load(std::memory_order_acquire))
        {
            return event.observation;
        }
    }
    return Status{StatusCode::unavailable, "No current ALE protocol observation"};
}

void AleLiveInput::on_protocol_frame(const ::modem::m141::Ale2GReceivedFrame& frame, AleReceiveEpoch epoch, AleSamplePosition end, std::uint64_t channel_generation,
                                     std::optional<AleLocalQuality> quality) noexcept
{
    const auto admission = mWorkerProtocolAdmission;
    if (admission % 2U == 0U || admission != mProtocolAdmission.load(std::memory_order_acquire) || channel_generation == 0U || channel_generation != mGateTag.load(std::memory_order_acquire) ||
        mWorkerMuteRevision != mMuteRevision.load(std::memory_order_acquire))
    {
        return;
    }
    const auto written = mProtocolWritten.load(std::memory_order_relaxed);
    if (written - mProtocolRead.load(std::memory_order_acquire) >= protocol_queue_capacity)
    {
        mProtocolDropped.fetch_add(1U, std::memory_order_relaxed);
        return;
    }
    mProtocolEvents.at(written % protocol_queue_capacity) = {{frame, epoch, end, channel_generation, quality, mClock.now().monotonic}, admission, mWorkerMuteRevision};
    mProtocolWritten.store(written + 1U, std::memory_order_release);
}

Status AleLiveInput::capture_health() noexcept
{
    return live_snapshot().error;
}

void AleLiveInput::advance_capture_position(std::uint64_t samples) noexcept
{
    if (samples > std::numeric_limits<std::uint64_t>::max() - mNextPosition.sample_index)
    {
        ++mNextPosition.segment;
        mNextPosition.sample_index = 0U;
        mGapPending = true;
    }
    else
    {
        mNextPosition.sample_index += samples;
    }
}

// 50K view: Copy a device block without invoking decoder or control code.
// Detailed view: Absolute sample positions include device gaps and ring drops.
// Publish the first surviving block after loss with an explicit reset marker.
// 5th-grade view: Move audio to the listening thread and mark missing pieces.
void AleLiveInput::on_capture_samples(AleReceiveEpoch epoch, std::span<const float> samples) noexcept
{
    if (!mAccepting.load(std::memory_order_acquire) || epoch != mDeviceEpoch || samples.empty())
    {
        return;
    }

    if (samples.size() > std::numeric_limits<std::uint64_t>::max() - mNextPosition.sample_index)
    {
        ++mNextPosition.segment;
        mNextPosition.sample_index = 0U;
        mGapPending = true;
    }

    const auto position = mNextPosition;
    mNextPosition.sample_index += samples.size();
    mCaptured.fetch_add(samples.size(), std::memory_order_relaxed);
    const auto tag = mGateTag.load(std::memory_order_acquire);
    const auto mute_revision = mMuteRevision.load(std::memory_order_acquire);
    if (tag == gate_closed || mute_revision % 2U != 0U)
    {
        mGapPending = true;
        return;
    }
    const auto written = mWritten.load(std::memory_order_relaxed);
    if (samples.size() > maximum_capture_samples || written - mRead.load(std::memory_order_acquire) >= capture_block_capacity)
    {
        mDropped.fetch_add(1U, std::memory_order_relaxed);
        mGapPending = true;
        return;
    }

    auto& block = mBlocks.at(written % capture_block_capacity);
    block.position = position;
    block.capture_tag = tag;
    block.mute_revision = mute_revision;
    block.protocol_admission = mProtocolAdmission.load(std::memory_order_acquire);
    block.gap_before = mGapPending;
    block.count = samples.size();
    std::ranges::copy(samples, block.samples.begin());
    mGapPending = false;
    mWritten.store(written + 1U, std::memory_order_release);
}

void AleLiveInput::on_capture_gap(AleReceiveEpoch epoch, const CaptureGapEstimate& gap) noexcept
{
    if (!mAccepting.load(std::memory_order_acquire) || epoch != mDeviceEpoch || !gap.detected)
    {
        return;
    }

    if (gap.position_reset)
    {
        ++mNextPosition.segment;
        mNextPosition.sample_index = 0U;
    }
    else
    {
        advance_capture_position(gap.coarse_frames());
    }

    mGapPending = true;
    mGaps.fetch_add(1U, std::memory_order_relaxed);
}

void AleLiveInput::report_decoder_status(Status status) noexcept
{
    if (!status.is_ok())
    {
        mWorkerFailed.store(true, std::memory_order_relaxed);
    }
}

// 50K view: Run the proven presence detector within one admitted channel.
// Detailed view: Fixed windows are accumulated by the decoder worker. Clear
// the report tag while replacing its payload so old-tag and new-tag values
// cannot combine into one owner snapshot. A tag is never reused.
// 5th-grade view: Tell the scan owner when enough audio has been heard to decide.
void AleLiveInput::process_presence(std::span<const float> samples, std::uint64_t tag) noexcept
{
    while (!samples.empty())
    {
        const auto count = std::min(samples.size(), mPresenceSamples.size() - mPresenceFilled);
        std::ranges::copy(samples.first(count), std::span{mPresenceSamples}.subspan(mPresenceFilled, count).begin());
        mPresenceFilled += count;
        samples = samples.subspan(count);
        if (mPresenceFilled == mPresenceSamples.size())
        {
            const auto result = ::modem::m141::ale_detect_signal_presence(mPresenceSamples);
            mPresenceCount += mPresenceFilled;
            mPresenceFilled = 0U;
            mActivityTag.store(0U, std::memory_order_release);
            mActivityData.store(mPresenceCount * 2U + (result.present ? 1U : 0U), std::memory_order_release);
            mActivityMuteRevision.store(mWorkerMuteRevision, std::memory_order_release);
            mActivityTag.store(tag, std::memory_order_release);
        }
    }
}

void AleLiveInput::process_block(const CaptureBlock& block, std::uint64_t& active_tag) noexcept
{
    if (block.capture_tag != mGateTag.load(std::memory_order_acquire) || block.mute_revision != mMuteRevision.load(std::memory_order_acquire))
    {
        return;
    }
    if (block.gap_before || block.capture_tag != active_tag || block.mute_revision != mWorkerMuteRevision || block.protocol_admission != mWorkerProtocolAdmission)
    {
        report_decoder_status(mDecoder.notify_gap(block.position));
        mPresenceFilled = 0U;
    }
    mWorkerMuteRevision = block.mute_revision;
    mWorkerProtocolAdmission = block.protocol_admission;
    if (block.capture_tag != active_tag)
    {
        active_tag = block.capture_tag;
        const auto channel = (active_tag % gate_slot_radix) - 1U;
        const auto& metadata = mScanChannels.at(channel);
        mDecoder.set_capture_channel(metadata.identity.data(), metadata.frequency_hz, active_tag);
        mPresenceCount = 0U;
    }

    const auto samples = std::span{block.samples}.first(block.count);
    report_decoder_status(mDecoder.process_audio(samples));
    mProcessed.fetch_add(block.count, std::memory_order_relaxed);
    if (active_tag != 0U)
    {
        process_presence(samples, active_tag);
    }
}

void AleLiveInput::run() noexcept
{
    // Polling keeps the device callback out of the OS wakeup path.
    constexpr std::chrono::milliseconds empty_poll_interval{2};
    auto read = mRead.load(std::memory_order_relaxed);
    std::uint64_t active_tag = 0U;
    for (;;)
    {
        const bool stopping = mStopping.load(std::memory_order_acquire);
        if (read == mWritten.load(std::memory_order_acquire))
        {
            if (stopping)
            {
                break;
            }

            std::this_thread::sleep_for(empty_poll_interval);
            continue;
        }

        const auto& block = mBlocks.at(read % capture_block_capacity);
        process_block(block, active_tag);
        mRead.store(++read, std::memory_order_release);
    }

    // Stop joins the device before publishing mStopping, so no callback can
    // modify the final unqueued discontinuity here.
    if (mGapPending && mGateTag.load(std::memory_order_acquire) != gate_closed)
    {
        report_decoder_status(mDecoder.notify_gap(mNextPosition));
    }

    report_decoder_status(mDecoder.finish());
}

} // namespace modem_app
