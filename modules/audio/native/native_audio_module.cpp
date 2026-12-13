/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "native_audio_module.hpp"

#include "os/clock.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>

namespace modem_modules
{
namespace
{

using ::modem::common::Status;
using ::modem::common::StatusCode;
namespace terminal = ::modem_app::terminal;

void publish_audio_progress(const terminal::ModuleActivityPublication& activity, std::uint64_t position) noexcept
{
    if (activity.publication)
    {
        const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        static_cast<void>(activity.publication.publish({.identity = activity.identity, .position = position,
            .acquired_monotonic_us = now, .time_valid = true}));
    }
}

[[nodiscard]] terminal::ModuleStatus map_status(const Status& status) noexcept
{
    switch (status.code)
    {
    case StatusCode::busy:
        return terminal::ModuleStatus::busy;
    case StatusCode::invalid_argument:
    case StatusCode::invalid_configuration:
        return terminal::ModuleStatus::invalid;
    case StatusCode::unavailable:
        return terminal::ModuleStatus::unavailable;
    default:
        return terminal::ModuleStatus::failed;
    }
}

[[nodiscard]] bool nonzero_stamp(const terminal::AudioSourceStamp& stamp) noexcept
{
    return stamp.session.session != 0U && stamp.session.generation != 0U && stamp.source != 0U;
}

[[nodiscard]] bool valid_device_id_shape(const terminal::AudioDeviceId& id) noexcept
{
    const auto terminator = std::find(id.value.begin(), id.value.end(), '\0');
    return terminator != id.value.begin() && terminator != id.value.end() && std::all_of(terminator, id.value.end(), [](char byte) { return byte == '\0'; });
}

[[nodiscard]] bool is_default_id(const terminal::AudioDeviceId& id) noexcept
{
    return std::strcmp(id.value.data(), "default") == 0;
}

[[nodiscard]] double to_dbfs(double full_scale) noexcept
{
    return full_scale > 0.0 ? 20.0 * std::log10(full_scale) : -std::numeric_limits<double>::infinity();
}

// The coordinated v3 RoleViews appends audio_input/native_audio. Built
// against that revision this fills both producer-owned views; against the v2
// header the members do not exist and the dependent branch is discarded.
template <typename Views, typename Root> [[nodiscard]] Views make_role_views(Root* self) noexcept
{
    Views views{};

    if constexpr (requires(Views v) {
                      v.audio_input;
                      v.native_audio;
                  })
    {
        views.audio_input = static_cast<terminal::AudioInput*>(self);
        views.native_audio = static_cast<terminal::NativeAudio*>(self);
    }

    return views;
}

} // namespace

NativeAudioModule::NativeAudioModule(NativeAudioBackend& backend, std::span<const terminal::ModuleActivityPublication> supervision) noexcept : mBackend{backend}
{
    for (const auto& activity : supervision)
    {
        switch (static_cast<terminal::AudioSupervisionActivity>(activity.activity_code))
        {
        case terminal::AudioSupervisionActivity::capture:
            mCaptureProgress = activity;
            break;
        case terminal::AudioSupervisionActivity::playback:
            mModemProgress = activity;
            break;
        case terminal::AudioSupervisionActivity::monitor:
            mMonitorProgress = activity;
            break;
        default:
            break;
        }
    }
    mPlaybackSource.bind(*this, NativeAudioEndpoint::playback);
    mMonitorSource.bind(*this, NativeAudioEndpoint::monitor);
}

terminal::RoleViews NativeAudioModule::roles() noexcept
{
    return make_role_views<terminal::RoleViews>(this);
}

terminal::ModuleDiagnostic NativeAudioModule::diagnostic() const noexcept
{
    return mDiagnostic;
}

void NativeAudioModule::note_diagnostic(const Status& status) noexcept
{
    mDiagnostic = {};
    static_cast<void>(std::snprintf(mDiagnostic.text.data(), mDiagnostic.text.size(), "%s", status.message == nullptr ? "" : status.message));
}

terminal::AudioSourceStamp NativeAudioModule::current_stamp() const noexcept
{
    terminal::AudioSourceStamp stamp = mConfiguration.source;
    stamp.epoch += mEpochIncrements.load();
    return stamp;
}

std::uint16_t NativeAudioModule::choose_frames_per_block(const terminal::AudioFormat& format) noexcept
{
    // About ten milliseconds, bounded, and never beyond the public block cap.
    const std::size_t by_rate = std::clamp<std::size_t>(format.sample_rate_hz / 100U, 64U, 1024U);
    const std::size_t by_bytes = terminal::audio_block_max_bytes / bytes_per_frame(format);
    return static_cast<std::uint16_t>(std::min(by_rate, by_bytes));
}

NativeAudioModule::OutputLane* NativeAudioModule::lane_for_stream(std::uint64_t stream) noexcept
{
    if (stream != 0U && mModem.configured && stream == mModem.stream_id)
    {
        return &mModem;
    }

    if (stream != 0U && mMonitor.configured && stream == mMonitor.stream_id)
    {
        return &mMonitor;
    }

    return nullptr;
}

const NativeAudioModule::OutputLane* NativeAudioModule::lane_for_stream(std::uint64_t stream) const noexcept
{
    if (stream != 0U && mModem.configured && stream == mModem.stream_id)
    {
        return &mModem;
    }

    if (stream != 0U && mMonitor.configured && stream == mMonitor.stream_id)
    {
        return &mMonitor;
    }

    return nullptr;
}

NativeAudioModule::OutputLane& NativeAudioModule::other_lane(const OutputLane& lane) noexcept
{
    return &lane == &mModem ? mMonitor : mModem;
}

NativeAudioModule::SlotTracking& NativeAudioModule::tracking_of(NativeAudioEndpoint slot) noexcept
{
    return slot == NativeAudioEndpoint::monitor ? mMonitorTracking : mPlaybackTracking;
}

const NativeAudioModule::SlotTracking& NativeAudioModule::tracking_of(NativeAudioEndpoint slot) const noexcept
{
    return slot == NativeAudioEndpoint::monitor ? mMonitorTracking : mPlaybackTracking;
}

void NativeAudioModule::reconcile_slot_locked(NativeAudioEndpoint slot) noexcept
{
    // The device returns buffers in strict FIFO order, so each completion
    // credits the oldest outstanding fill; silence fills credit nothing.
    SlotTracking& tracking = tracking_of(slot);
    const std::uint64_t completed = mBackend.counters(slot).completed_playback_blocks;

    while (tracking.seen_completed < completed && tracking.count != 0U)
    {
        const SlotFill& fill = tracking.in_flight[tracking.head];

        if (fill.lane != nullptr)
        {
            fill.lane->played_payload += fill.payload_frames;
            if (fill.payload_frames != 0U)
            {
                if (fill.lane == &mModem)
                {
                    publish_audio_progress(mModemProgress, ++mCompletedModemBuffers);
                }
                else
                {
                    publish_audio_progress(mMonitorProgress, ++mCompletedMonitorBuffers);
                }
            }
        }

        tracking.head = (tracking.head + 1U) % tracking.in_flight.size();
        --tracking.count;
        ++tracking.seen_completed;
    }

    tracking.seen_completed = completed;
}

void NativeAudioModule::resync_slot_locked(NativeAudioEndpoint slot) noexcept
{
    SlotTracking& tracking = tracking_of(slot);
    tracking.head = 0U;
    tracking.count = 0U;
    tracking.seen_completed = mBackend.counters(slot).completed_playback_blocks;
}

std::uint64_t NativeAudioModule::pending_credit_locked(NativeAudioEndpoint slot, const OutputLane& lane) const noexcept
{
    // Completions the worker has not reconciled yet, attributed in the same
    // FIFO order without consuming the tracking state.
    const SlotTracking& tracking = tracking_of(slot);
    std::uint64_t completions = mBackend.counters(slot).completed_playback_blocks - tracking.seen_completed;
    std::uint64_t credit = 0U;

    for (std::size_t index = 0U; index < tracking.count && completions != 0U; ++index, --completions)
    {
        const SlotFill& fill = tracking.in_flight[(tracking.head + index) % tracking.in_flight.size()];

        if (fill.lane == &lane)
        {
            credit += fill.payload_frames;
        }
    }

    return credit;
}

void NativeAudioModule::retire_if_played_locked(OutputLane& lane) noexcept
{
    if (!lane.active.has_value() || !lane.finish.has_value())
    {
        return;
    }

    // A device error since begin keeps the grant held for checked abort.
    if (mBackend.counters(lane.slot).device_errors > lane.base_device_errors)
    {
        return;
    }

    if (lane.fifo_count == 0U && lane.played_payload >= *lane.finish)
    {
        // Actual played completion observed: the terminal progress stays
        // readable and the output is free for the next grant.
        lane.progress.phase = terminal::AudioPlaybackPhase::played;
        lane.progress.played_frames = *lane.finish;
        lane.active.reset();
    }
}

terminal::ModuleStatus NativeAudioModule::configure(const terminal::NativeAudioConfiguration& configuration) noexcept
{
    // Created phase only; configure copies validated selections and opens
    // nothing.
    if (mStarted || mStopRequested || mDrained)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (!nonzero_stamp(configuration.source))
    {
        return terminal::ModuleStatus::invalid;
    }

    if (!configuration.capture.has_value() && !configuration.playback.has_value() && !configuration.monitor.has_value())
    {
        return terminal::ModuleStatus::invalid; // at least one direction
    }

    // Distinct selected outputs carry distinct nonzero opened-output IDs.
    if (configuration.playback.has_value() && configuration.playback_stream == 0U)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (configuration.monitor.has_value() && (configuration.monitor_stream == 0U || configuration.monitor_stream == configuration.playback_stream))
    {
        return terminal::ModuleStatus::invalid;
    }

    for (const auto& selection : {configuration.capture, configuration.playback, configuration.monitor})
    {
        if (!selection.has_value())
        {
            continue;
        }

        if (!valid_device_id_shape(selection->device) || !well_formed(selection->format))
        {
            return terminal::ModuleStatus::invalid;
        }

        NativeAudioDeviceSelector selector{};

        if (const Status parsed = mBackend.selector_from_id(selection->device, selector); !parsed.is_ok())
        {
            note_diagnostic(parsed);
            return map_status(parsed);
        }
    }

    if (configuration.monitor.has_value() && configuration.playback.has_value())
    {
        // The explicit default and an indexed identity can alias the same
        // physical device, which would open it twice and mix. Equal
        // identities share one stream; one default plus one named output is
        // ambiguous and refused rather than guessed.
        if (is_default_id(configuration.monitor->device) != is_default_id(configuration.playback->device))
        {
            note_diagnostic({StatusCode::invalid_configuration, "ambiguous default/named output selection could alias one physical endpoint"});
            return terminal::ModuleStatus::invalid;
        }

        // A monitor on the modem output's endpoint shares ONE underlying
        // stream: the configured formats must agree exactly.
        if (configuration.monitor->device == configuration.playback->device && !(configuration.monitor->format == configuration.playback->format))
        {
            note_diagnostic({StatusCode::invalid_configuration, "a monitor sharing the modem output endpoint must configure the same format"});
            return terminal::ModuleStatus::invalid;
        }
    }

    mConfiguration = configuration;
    mConfigured = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus NativeAudioModule::open_lane(OutputLane& lane, const terminal::AudioEndpointSelection& selection) noexcept
{
    lane.frames_per_block = choose_frames_per_block(selection.format);
    lane.frame_bytes = bytes_per_frame(selection.format);
    lane.fifo_capacity = lane.frame_bytes * lane.frames_per_block * ring_capacity;
    lane.fifo.reset(new (std::nothrow) std::byte[lane.fifo_capacity]{});

    if (lane.fifo == nullptr)
    {
        return terminal::ModuleStatus::failed;
    }

    if (lane.shares_playback)
    {
        return terminal::ModuleStatus::ok; // the physical slot is the modem's
    }

    NativeAudioDeviceSelector selector{};

    if (const Status parsed = mBackend.selector_from_id(selection.device, selector); !parsed.is_ok())
    {
        note_diagnostic(parsed);
        return map_status(parsed);
    }

    SlotSource& source = lane.slot == NativeAudioEndpoint::monitor ? mMonitorSource : mPlaybackSource;

    if (const Status opened = mBackend.open_output(lane.slot, selector, selection.format, lane.frames_per_block, source); !opened.is_ok())
    {
        note_diagnostic(opened);
        return map_status(opened);
    }

    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus NativeAudioModule::start() noexcept
{
    if (mStarted || mStopRequested || mDrained)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (!mConfigured)
    {
        return terminal::ModuleStatus::unavailable;
    }

    // Start opens exactly the configured identities and formats or fails; a
    // partial open stays for checked Stop/drain retirement, never a fallback.
    if (mConfiguration.capture.has_value())
    {
        NativeAudioDeviceSelector selector{};

        if (const Status parsed = mBackend.selector_from_id(mConfiguration.capture->device, selector); !parsed.is_ok())
        {
            note_diagnostic(parsed);
            return map_status(parsed);
        }

        mCaptureFramesPerBlock = choose_frames_per_block(mConfiguration.capture->format);
        mRingBlockBytes = bytes_per_frame(mConfiguration.capture->format) * mCaptureFramesPerBlock;
        mRingBytes.reset(new (std::nothrow) std::byte[mRingBlockBytes * ring_capacity]{});

        if (mRingBytes == nullptr)
        {
            return terminal::ModuleStatus::failed;
        }

        if (const Status opened = mBackend.open_capture(selector, mConfiguration.capture->format, mCaptureFramesPerBlock, *this); !opened.is_ok())
        {
            note_diagnostic(opened);
            return map_status(opened);
        }

        if (const Status running = mBackend.start(NativeAudioEndpoint::capture); !running.is_ok())
        {
            note_diagnostic(running);
            mCleanupPending = true; // the opened endpoint awaits checked drain
            return map_status(running);
        }
    }

    bool opened_any_output = false;

    if (mConfiguration.playback.has_value())
    {
        mModem = OutputLane{};
        mModem.configured = true;
        mModem.slot = NativeAudioEndpoint::playback;
        mModem.stream_id = mConfiguration.playback_stream;

        if (const auto opened = open_lane(mModem, *mConfiguration.playback); opened != terminal::ModuleStatus::ok)
        {
            mCleanupPending = mConfiguration.capture.has_value();
            return opened;
        }

        opened_any_output = true;
    }

    if (mConfiguration.monitor.has_value())
    {
        mMonitor = OutputLane{};
        mMonitor.configured = true;
        mMonitor.stream_id = mConfiguration.monitor_stream;
        mMonitor.shares_playback = mConfiguration.playback.has_value() && mConfiguration.monitor->device == mConfiguration.playback->device;
        mMonitor.slot = mMonitor.shares_playback ? NativeAudioEndpoint::playback : NativeAudioEndpoint::monitor;

        if (const auto opened = open_lane(mMonitor, *mConfiguration.monitor); opened != terminal::ModuleStatus::ok)
        {
            mCleanupPending = mConfiguration.capture.has_value() || opened_any_output;
            return opened;
        }
    }

    mStarted = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus NativeAudioModule::request_stop() noexcept
{
    // Closes command admission: capture delivery and playback admission
    // refuse from here on; the remaining retirement belongs to drain.
    mStopRequested = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus NativeAudioModule::drain() noexcept
{
    if (!mStopRequested)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (mDrained)
    {
        return terminal::ModuleStatus::ok;
    }

    // Active outputs retire first, then capture; each step checked, with
    // everything retained for the same owner's retry on failure.
    for (const auto endpoint : {NativeAudioEndpoint::playback, NativeAudioEndpoint::monitor, NativeAudioEndpoint::capture})
    {
        if (const Status stopped = mBackend.stop_checked(endpoint); !stopped.is_ok())
        {
            note_diagnostic(stopped);
            mCleanupPending = true;
            return terminal::ModuleStatus::failed;
        }

        if (const Status closed = mBackend.close_checked(endpoint); !closed.is_ok())
        {
            note_diagnostic(closed);
            mCleanupPending = true;
            return terminal::ModuleStatus::failed;
        }
    }

    {
        const std::lock_guard<std::mutex> lanes{mLaneMutex};

        for (OutputLane* lane : {&mModem, &mMonitor})
        {
            if (lane->configured)
            {
                reconcile_slot_locked(lane->slot);
                retire_if_played_locked(*lane);
            }

            if (lane->active.has_value())
            {
                // Root retirement cancels an operation that never played out.
                lane->progress.phase = terminal::AudioPlaybackPhase::cancelled;
                lane->active.reset();
            }
        }

        resync_slot_locked(NativeAudioEndpoint::playback);
        resync_slot_locked(NativeAudioEndpoint::monitor);
    }

    {
        const std::lock_guard<std::mutex> ring{mRingMutex};
        mRingCount = 0U;
        mRingHead = 0U;
        mPendingGap.reset();
    }

    mCleanupPending = false;
    mPlaybackSlotStarted = false;
    mMonitorSlotStarted = false;
    mDrained = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus NativeAudioModule::Release() noexcept
{
    if (!mDrained)
    {
        return terminal::ModuleStatus::busy;
    }

    delete this;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleResult<terminal::AudioListResult> NativeAudioModule::enumerate(terminal::AudioDirection direction, std::span<terminal::AudioDeviceDescriptor> output) noexcept
{
    const auto listed = mBackend.enumerate(direction, output);

    if (!listed)
    {
        note_diagnostic(listed.error());
        return std::unexpected{map_status(listed.error())};
    }

    return listed.value();
}

terminal::ModuleResult<terminal::AudioListResult> NativeAudioModule::formats(terminal::AudioDirection direction, const terminal::AudioDeviceId& device,
                                                                             std::span<terminal::AudioFormat> output) noexcept
{
    if (!valid_device_id_shape(device))
    {
        return std::unexpected{terminal::ModuleStatus::invalid};
    }

    NativeAudioDeviceSelector selector{};

    if (const Status parsed = mBackend.selector_from_id(device, selector); !parsed.is_ok())
    {
        note_diagnostic(parsed);
        return std::unexpected{map_status(parsed)};
    }

    const auto listed = mBackend.formats(direction, selector, output);

    if (!listed)
    {
        note_diagnostic(listed.error());
        return std::unexpected{map_status(listed.error())};
    }

    return listed.value();
}

terminal::ModuleStatus NativeAudioModule::supports(terminal::AudioDirection direction, const terminal::AudioEndpointSelection& selection) noexcept
{
    if (!valid_device_id_shape(selection.device) || !well_formed(selection.format))
    {
        return terminal::ModuleStatus::invalid;
    }

    NativeAudioDeviceSelector selector{};

    if (const Status parsed = mBackend.selector_from_id(selection.device, selector); !parsed.is_ok())
    {
        note_diagnostic(parsed);
        return map_status(parsed);
    }

    const Status supported = mBackend.test_format(direction, selector, selection.format);

    if (!supported.is_ok())
    {
        note_diagnostic(supported);
        return map_status(supported);
    }

    return terminal::ModuleStatus::ok;
}

terminal::AudioNativeSnapshot NativeAudioModule::native_snapshot() const noexcept
{
    terminal::AudioNativeSnapshot snapshot{};
    snapshot.playback_stream = mConfiguration.playback_stream;
    snapshot.monitor_stream = mConfiguration.monitor_stream;
    snapshot.cleanup_pending = mCleanupPending;

    // Actual selections appear only after a successful open, as observed
    // state: the configured identity plus the format the backend reports.
    if (mConfiguration.capture.has_value())
    {
        if (const auto actual = mBackend.actual_state(NativeAudioEndpoint::capture); actual)
        {
            snapshot.actual_capture = terminal::AudioEndpointSelection{mConfiguration.capture->device, actual.value().format};
        }
    }

    if (mConfiguration.playback.has_value())
    {
        if (const auto actual = mBackend.actual_state(NativeAudioEndpoint::playback); actual)
        {
            snapshot.actual_playback = terminal::AudioEndpointSelection{mConfiguration.playback->device, actual.value().format};
        }
    }

    if (mConfiguration.monitor.has_value() && mMonitor.configured)
    {
        if (const auto actual = mBackend.actual_state(mMonitor.slot); actual)
        {
            snapshot.actual_monitor = terminal::AudioEndpointSelection{mConfiguration.monitor->device, actual.value().format};
        }
    }

    return snapshot;
}

terminal::ModuleResult<terminal::AudioHardwareLevel> NativeAudioModule::hardware_level(terminal::AudioDirection direction) noexcept
{
    // The playback direction addresses the MODEM output, never the monitor.
    const auto endpoint = direction == terminal::AudioDirection::capture ? NativeAudioEndpoint::capture : NativeAudioEndpoint::playback;
    const auto percent = mBackend.level_percent(endpoint);

    if (!percent)
    {
        note_diagnostic(percent.error());
        return std::unexpected{map_status(percent.error())};
    }

    terminal::AudioHardwareLevel level{};
    level.unit = terminal::AudioLevelUnit::percent;
    level.minimum = 0.0;
    level.maximum = 100.0;
    level.step = 1.0;
    level.current = static_cast<double>(percent.value());
    return level;
}

terminal::ModuleResult<terminal::AudioHardwareLevel> NativeAudioModule::set_hardware_level(terminal::AudioDirection direction, terminal::AudioLevelUnit unit, double value) noexcept
{
    if (unit != terminal::AudioLevelUnit::percent || !(value >= 0.0) || !(value <= 100.0))
    {
        return std::unexpected{terminal::ModuleStatus::invalid};
    }

    const auto endpoint = direction == terminal::AudioDirection::capture ? NativeAudioEndpoint::capture : NativeAudioEndpoint::playback;
    const auto applied = mBackend.set_level_percent(endpoint, static_cast<std::uint8_t>(value + 0.5));

    if (!applied)
    {
        note_diagnostic(applied.error());
        return std::unexpected{map_status(applied.error())};
    }

    return hardware_level(direction);
}

terminal::ModuleStatus NativeAudioModule::begin_playback(terminal::AudioPlaybackToken token) noexcept
{
    if (!mStarted || mStopRequested)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (token.session == terminal::SessionStamp{} || token.stream == 0U || token.request == 0U)
    {
        return terminal::ModuleStatus::invalid;
    }

    // token.stream routes to the modem or monitor lane; any other identity is
    // refused. One operation owns a lane until played or checked abort.
    OutputLane* lane = lane_for_stream(token.stream);

    if (lane == nullptr)
    {
        return terminal::ModuleStatus::invalid;
    }

    {
        const std::lock_guard<std::mutex> lock{mLaneMutex};
        reconcile_slot_locked(lane->slot);
        retire_if_played_locked(*lane);
        OutputLane& other = other_lane(*lane);

        if (other.configured && other.slot == lane->slot)
        {
            retire_if_played_locked(other);
        }

        if (lane->active.has_value())
        {
            return terminal::ModuleStatus::busy;
        }

        // One physical endpoint admits one operation at a time: on a shared
        // endpoint the monitor yields busy to the modem grant and vice versa.
        if (other.configured && other.active.has_value() && other.slot == lane->slot)
        {
            return terminal::ModuleStatus::busy;
        }
    }

    bool& slot_started = lane->slot == NativeAudioEndpoint::monitor ? mMonitorSlotStarted : mPlaybackSlotStarted;

    if (!slot_started)
    {
        {
            // A fresh physical start gets fresh tracking BEFORE the backend
            // prefills, so the startup silence buffers are attributed (to
            // nothing) in order.
            const std::lock_guard<std::mutex> lock{mLaneMutex};
            resync_slot_locked(lane->slot);
        }

        if (const Status running = mBackend.start(lane->slot); !running.is_ok())
        {
            note_diagnostic(running);
            return map_status(running);
        }

        slot_started = true;
    }

    const std::lock_guard<std::mutex> lock{mLaneMutex};
    lane->fifo_head = 0U;
    lane->fifo_count = 0U;
    lane->active = token;
    lane->submitted = 0U;
    lane->finish.reset();
    lane->played_payload = 0U;
    lane->base_device_errors = mBackend.counters(lane->slot).device_errors;
    lane->progress = {};
    lane->filled_payload = false;
    lane->gap_after_payload = false;
    lane->progress.token = token;
    lane->progress.phase = terminal::AudioPlaybackPhase::accepting;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus NativeAudioModule::submit_playback(terminal::AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> samples) noexcept
{
    OutputLane* lane = lane_for_stream(token.stream);

    if (lane == nullptr || !lane->active.has_value() || !(token == *lane->active) || lane->finish.has_value())
    {
        return terminal::ModuleStatus::invalid;
    }

    // Whole contiguous interleaved frames in the exact configured format.
    if (samples.empty() || samples.size() % lane->frame_bytes != 0U || first_frame != lane->submitted)
    {
        return terminal::ModuleStatus::invalid;
    }

    {
        const std::lock_guard<std::mutex> lock{mLaneMutex};

        // Busy consumes ZERO bytes: either the whole submission fits or none.
        if (lane->fifo_capacity - lane->fifo_count < samples.size())
        {
            return terminal::ModuleStatus::busy;
        }

        for (std::size_t offset = 0U; offset < samples.size(); ++offset)
        {
            lane->fifo[(lane->fifo_head + lane->fifo_count + offset) % lane->fifo_capacity] = samples[offset];
        }

        lane->fifo_count += samples.size();
    }

    lane->submitted += samples.size() / lane->frame_bytes;
    lane->progress.submitted_frames = lane->submitted;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus NativeAudioModule::finish_playback(terminal::AudioPlaybackToken token, std::uint64_t end_frame) noexcept
{
    OutputLane* lane = lane_for_stream(token.stream);

    if (lane == nullptr || !lane->active.has_value() || !(token == *lane->active) || lane->finish.has_value())
    {
        return terminal::ModuleStatus::invalid;
    }

    // The exclusive end of submission, not completion: it must agree with
    // what was actually submitted.
    if (end_frame != lane->submitted)
    {
        return terminal::ModuleStatus::invalid;
    }

    lane->finish = end_frame;
    lane->progress.phase = terminal::AudioPlaybackPhase::draining;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleResult<terminal::AudioPlaybackProgress> NativeAudioModule::playback_progress(terminal::AudioPlaybackToken token) const noexcept
{
    // Terminal progress stays readable until a new operation on the lane.
    const OutputLane* lane = lane_for_stream(token.stream);

    if (lane == nullptr || !(token == lane->progress.token))
    {
        return std::unexpected{terminal::ModuleStatus::invalid};
    }

    const auto counters = mBackend.counters(lane->slot);
    terminal::AudioPlaybackProgress progress{};
    std::size_t fifo_count = 0U;
    {
        const std::lock_guard<std::mutex> lock{mLaneMutex};
        progress = lane->progress;
        // Played modem audio is PAYLOAD whose buffers the device returned;
        // startup and underrun silence is never counted.
        progress.played_frames = std::min<std::uint64_t>(lane->played_payload + pending_credit_locked(lane->slot, *lane), lane->progress.submitted_frames);
        fifo_count = lane->fifo_count;
    }

    progress.underrun_events = counters.output_underruns;
    progress.meter = read_meter(lane->slot);

    // A device error since begin folds into the operation's status: a write
    // failure or disconnect can never look accepting, draining or played.
    if (counters.device_errors > lane->base_device_errors && progress.phase != terminal::AudioPlaybackPhase::cancelled)
    {
        progress.phase = terminal::AudioPlaybackPhase::faulted;
        progress.fault = terminal::ModuleStatus::failed;
        return progress;
    }

    if (lane->active.has_value() && lane->finish.has_value() && fifo_count == 0U && progress.played_frames >= *lane->finish)
    {
        // Actual played completion, observed from device-returned buffers;
        // the grant itself retires on the next admission call.
        progress.phase = terminal::AudioPlaybackPhase::played;
    }

    return progress;
}

terminal::ModuleStatus NativeAudioModule::abort_playback(terminal::AudioPlaybackToken token) noexcept
{
    OutputLane* lane = lane_for_stream(token.stream);

    if (lane == nullptr || !lane->active.has_value() || !(token == *lane->active))
    {
        return terminal::ModuleStatus::invalid;
    }

    lane->progress.phase = terminal::AudioPlaybackPhase::cancelling;

    // Success only after output callbacks are quiescent: the backend's
    // checked stop retires its worker before reclaiming buffers. Failure
    // retains the same owner and token for retry. On a shared endpoint the
    // one physical stream stops; the next begin restarts it.
    if (const Status stopped = mBackend.stop_checked(lane->slot); !stopped.is_ok())
    {
        note_diagnostic(stopped);
        return terminal::ModuleStatus::failed;
    }

    {
        const std::lock_guard<std::mutex> lock{mLaneMutex};
        lane->fifo_head = 0U;
        lane->fifo_count = 0U;
        resync_slot_locked(lane->slot); // reset-returned buffers are not played
    }

    if (lane->slot == NativeAudioEndpoint::monitor)
    {
        mMonitorSlotStarted = false;
    }
    else
    {
        mPlaybackSlotStarted = false;
    }

    lane->progress.phase = terminal::AudioPlaybackPhase::cancelled;
    lane->active.reset();
    return terminal::ModuleStatus::ok;
}

terminal::ModuleResult<terminal::AudioCaptureResult> NativeAudioModule::capture(std::span<std::byte> output) noexcept
{
    if (!mStarted || mStopRequested || !mConfiguration.capture.has_value())
    {
        return std::unexpected{terminal::ModuleStatus::invalid};
    }

    // Device trouble observed from the backend is a checked failure, never
    // EOF; the loss is published as a discontinuity before anything else.
    const auto counters = mBackend.counters(NativeAudioEndpoint::capture);

    if (counters.device_errors != 0U && !mCaptureFault)
    {
        mCaptureFault = true;
        mFault = terminal::ModuleStatus::failed;
        const std::lock_guard<std::mutex> lock{mRingMutex};

        if (!mPendingGap.has_value())
        {
            // The loss changes the epoch; the gap itself carries the NEW
            // epoch and every subsequent block matches it.
            mEpochIncrements.fetch_add(1U);
            terminal::AudioDiscontinuity gap{};
            gap.source = current_stamp();
            gap.next_frame = mNextFrame;
            gap.lost_frames = std::nullopt; // not measurable
            gap.reason = terminal::AudioGapReason::capture_loss;
            mPendingGap = gap;
        }
    }

    const std::lock_guard<std::mutex> lock{mRingMutex};

    if (mPendingGap.has_value())
    {
        // The latched loss precedes any subsequent block.
        const terminal::AudioDiscontinuity gap = *mPendingGap;
        mPendingGap.reset();
        return terminal::AudioCaptureResult{gap};
    }

    if (mCaptureFault)
    {
        return std::unexpected{terminal::ModuleStatus::failed};
    }

    if (mRingCount == 0U)
    {
        return terminal::AudioCaptureResult{terminal::AudioPending{}}; // live lack of data
    }

    const RingBlock block = mRingInfo[mRingHead];

    if (output.size() < block.bytes)
    {
        return std::unexpected{terminal::ModuleStatus::invalid}; // nothing consumed
    }

    std::memcpy(output.data(), mRingBytes.get() + mRingHead * mRingBlockBytes, block.bytes);
    mRingHead = (mRingHead + 1U) % ring_capacity;
    --mRingCount;

    terminal::AudioBlockInfo info{};
    info.source = current_stamp();
    info.format = mConfiguration.capture->format;
    info.first_frame = block.first_frame;
    info.frames = block.frames;
    mDeliveredFrames += block.frames;
    mNextFrame = block.first_frame + block.frames;
    return terminal::AudioCaptureResult{info};
}

terminal::AudioInputSnapshot NativeAudioModule::input_snapshot() const noexcept
{
    terminal::AudioInputSnapshot snapshot{};
    snapshot.fault = mFault;

    if (mDrained)
    {
        snapshot.phase = terminal::AudioStreamPhase::stopped;
    }
    else if (mCleanupPending)
    {
        snapshot.phase = terminal::AudioStreamPhase::cleanup_pending;
    }
    else if (mCaptureFault)
    {
        snapshot.phase = terminal::AudioStreamPhase::faulted;
    }
    else if (mStopRequested)
    {
        snapshot.phase = terminal::AudioStreamPhase::stopping;
    }
    else if (mStarted)
    {
        snapshot.phase = terminal::AudioStreamPhase::running;
    }
    else
    {
        snapshot.phase = terminal::AudioStreamPhase::stopped;
    }

    if (mStarted && mConfiguration.capture.has_value())
    {
        if (const auto actual = mBackend.actual_state(NativeAudioEndpoint::capture); actual)
        {
            snapshot.actual_format = actual.value().format;
        }

        snapshot.meter = read_meter(NativeAudioEndpoint::capture);
    }

    {
        // These counters are written under the ring mutex by the backend
        // worker and the capture path: the snapshot reads them coherently.
        const std::lock_guard<std::mutex> lock{mRingMutex};
        snapshot.source = current_stamp();
        snapshot.next_frame = mNextFrame;
        snapshot.captured_through_frame = mNextFrame;
        if (mRingCount != 0U)
        {
            const auto& latest = mRingInfo[(mRingHead + mRingCount - 1U) % ring_capacity];
            snapshot.captured_through_frame = latest.first_frame + latest.frames;
        }
        snapshot.delivered_frames = mDeliveredFrames;
        snapshot.overrun_events = mOverrunEvents;
        snapshot.discarded_frames = mDiscardedFrames;
    }

    return snapshot;
}

std::optional<terminal::AudioMeter> NativeAudioModule::read_meter(NativeAudioEndpoint endpoint) const noexcept
{
    const auto measured = mBackend.meter(endpoint);

    if (!measured)
    {
        return std::nullopt; // missing measurements are not zero level
    }

    terminal::AudioMeter meter{};
    meter.source = current_stamp();
    meter.end_frame = measured.value().end_frame;
    meter.measured_at_monotonic_ns = static_cast<std::uint64_t>(modem_app::monotonic_milliseconds()) * 1000000U;
    meter.peak_dbfs = to_dbfs(static_cast<double>(measured.value().peak_full_scale));
    meter.rms_dbfs = to_dbfs(static_cast<double>(measured.value().rms_full_scale));
    meter.clipped_samples = measured.value().clipped_samples;
    return meter;
}

void NativeAudioModule::on_capture_completed(std::uint64_t completed_buffers) noexcept
{
    publish_audio_progress(mCaptureProgress, completed_buffers);
}

void NativeAudioModule::on_captured(std::span<const std::byte> interleaved, std::uint64_t first_frame, std::uint32_t frames) noexcept
{
    const std::lock_guard<std::mutex> lock{mRingMutex};
    const std::size_t bytes = std::min<std::size_t>(interleaved.size(), mRingBlockBytes);

    if (mRingCount == ring_capacity)
    {
        // The SOURCE ring is full: the oldest undelivered block is lost at
        // the source, counted, and latched so a discontinuity precedes the
        // next delivery. Capture itself never stalls. The loss changes the
        // epoch; the gap carries the NEW epoch, its lost frames accumulate
        // across coalesced drops and next_frame tracks the earliest RETAINED
        // block, where delivery actually continues.
        const RingBlock dropped = mRingInfo[mRingHead];
        mDiscardedFrames += dropped.frames;
        ++mOverrunEvents;
        mRingHead = (mRingHead + 1U) % ring_capacity;
        --mRingCount;

        const std::uint64_t earliest_retained = mRingCount != 0U ? mRingInfo[mRingHead].first_frame : first_frame;

        if (!mPendingGap.has_value())
        {
            mEpochIncrements.fetch_add(1U);
            terminal::AudioDiscontinuity gap{};
            gap.source = current_stamp();
            gap.next_frame = earliest_retained;
            gap.lost_frames = dropped.frames;
            gap.reason = terminal::AudioGapReason::capture_loss;
            mPendingGap = gap;
        }
        else
        {
            if (mPendingGap->lost_frames.has_value())
            {
                *mPendingGap->lost_frames += dropped.frames;
            }

            mPendingGap->next_frame = earliest_retained;
        }
    }

    const std::size_t slot = (mRingHead + mRingCount) % ring_capacity;
    std::memcpy(mRingBytes.get() + slot * mRingBlockBytes, interleaved.data(), bytes);
    mRingInfo[slot] = RingBlock{first_frame, frames, static_cast<std::uint32_t>(bytes)};
    ++mRingCount;
}

std::uint32_t NativeAudioModule::fill_slot(NativeAudioEndpoint slot, std::span<std::byte> interleaved, std::uint64_t, std::uint32_t frames) noexcept
{
    const std::lock_guard<std::mutex> lock{mLaneMutex};

    // One physical slot serves whichever lane currently owns an operation on
    // it; with none active it plays digital silence (a counted underrun).
    OutputLane* lane = nullptr;

    for (OutputLane* candidate : {&mModem, &mMonitor})
    {
        if (candidate->configured && candidate->slot == slot && candidate->active.has_value())
        {
            lane = candidate;
            break;
        }
    }

    std::uint32_t filled = 0U;

    if (lane != nullptr)
    {
        const std::size_t wanted = std::min<std::size_t>(interleaved.size(), static_cast<std::size_t>(frames) * lane->frame_bytes);
        const std::size_t available = std::min(wanted - wanted % lane->frame_bytes, lane->fifo_count - lane->fifo_count % lane->frame_bytes);

        for (std::size_t offset = 0U; offset < available; ++offset)
        {
            interleaved[offset] = lane->fifo[(lane->fifo_head + offset) % lane->fifo_capacity];
        }

        lane->fifo_head = (lane->fifo_head + available) % lane->fifo_capacity;
        lane->fifo_count -= available;
        filled = static_cast<std::uint32_t>(available / lane->frame_bytes);
        if (filled != 0U)
        {
            if (lane->gap_after_payload)
            {
                ++lane->progress.payload_underrun_events;
            }
            lane->filled_payload = true;
        }
        lane->gap_after_payload = lane->filled_payload && filled < frames;
    }

    SlotTracking& tracking = tracking_of(slot);

    if (tracking.count < tracking.in_flight.size())
    {
        tracking.in_flight[(tracking.head + tracking.count) % tracking.in_flight.size()] = SlotFill{filled != 0U ? lane : nullptr, filled};
        ++tracking.count;
    }

    return filled;
}

} // namespace modem_modules
