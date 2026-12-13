/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "native_audio_session.hpp"

#include "identity.hpp"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <utility>

namespace modem_app::terminal
{
namespace
{
std::uint64_t observation_time() noexcept
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

ModuleStatus NativeAudioSession::mount() noexcept
{
    if (mModule.value != 0U)
    {
        return mCreated ? ModuleStatus::ok : ModuleStatus::busy;
    }
    if (mPath.empty())
    {
        return ModuleStatus::unavailable;
    }
    const SessionStamp session{detail::issue_identity(), 1U};
    if (session.session == 0U)
    {
        return ModuleStatus::unavailable;
    }
    const auto loaded = mRegistry.load(mPath);
    if (!loaded)
    {
        return loaded.error();
    }
    mModule = *loaded;
    mSession = session;
    const auto status = mRegistry.create(mModule, mSession, ModuleRole::native_audio);
    mCreated = status == ModuleStatus::ok;
    if (mCreated)
    {
        return ModuleStatus::ok;
    }
    const auto cleanup = stop();
    return cleanup == ModuleStatus::ok ? status : cleanup;
}

ModuleResult<AudioListResult> NativeAudioSession::enumerate(AudioDirection direction, std::span<AudioDeviceDescriptor> output) noexcept
{
    const auto status = mount();
    return status == ModuleStatus::ok ? mRegistry.enumerate_audio(mModule, mSession, direction, output)
                                      : ModuleResult<AudioListResult>{std::unexpected(status)};
}

ModuleResult<AudioListResult> NativeAudioSession::formats(AudioDirection direction, const AudioDeviceId& device, std::span<AudioFormat> output) noexcept
{
    const auto status = mount();
    return status == ModuleStatus::ok ? mRegistry.audio_formats(mModule, mSession, direction, device, output)
                                      : ModuleResult<AudioListResult>{std::unexpected(status)};
}

ModuleStatus NativeAudioSession::validate(const NativeAudioConfiguration& configuration) noexcept
{
    if (configuration.playback && configuration.monitor)
    {
        const auto is_default = [](const AudioDeviceId& device)
        {
            const auto end = std::ranges::find(device.value, '\0');
            return std::string_view{device.value.begin(), end} == "default";
        };
        const auto& output = *configuration.playback;
        const auto& monitor = *configuration.monitor;
        if (is_default(output.device) != is_default(monitor.device) ||
            (output.device == monitor.device && output.format != monitor.format))
        {
            return ModuleStatus::invalid;
        }
    }
    const auto mounted = mount();
    if (mounted != ModuleStatus::ok)
    {
        return mounted;
    }
    const auto supports = [this](AudioDirection direction, const std::optional<AudioEndpointSelection>& endpoint)
    {
        return endpoint ? mRegistry.supports_audio(mModule, mSession, direction, *endpoint) : ModuleStatus::ok;
    };
    for (const auto& [direction, endpoint] : {
        std::pair{AudioDirection::capture, &configuration.capture}, std::pair{AudioDirection::playback, &configuration.playback},
        std::pair{AudioDirection::playback, &configuration.monitor}})
    {
        if (const auto status = supports(direction, *endpoint); status != ModuleStatus::ok)
        {
            return status;
        }
    }
    return ModuleStatus::ok;
}

ModuleStatus NativeAudioSession::start(NativeAudioConfiguration configuration, bool source_restarted) noexcept
{
    if (const auto status = validate(configuration); status != ModuleStatus::ok)
    {
        return status;
    }
    configuration.source = {mSession, detail::issue_identity(), 1U};
    if (configuration.source.source == 0U)
    {
        return ModuleStatus::unavailable;
    }
    if (configuration.playback)
    {
        configuration.playback_stream = detail::issue_identity();
    }
    if (configuration.monitor)
    {
        configuration.monitor_stream = detail::issue_identity();
    }
    if (const auto status = mRegistry.configure_native_audio(mModule, mSession, configuration); status != ModuleStatus::ok)
    {
        return status;
    }
    if (const auto status = mRegistry.start(mModule); status != ModuleStatus::ok)
    {
        return status;
    }
    const auto actual = mRegistry.native_audio_snapshot(mModule, mSession);
    if (!actual)
    {
        return actual.error();
    }
    mTxTap.end(true); // A new output configuration cannot extend an old observation.
    mModemPlayback.reset();
    mEndpoints = *actual;
    mInput = {};
    if (actual->actual_capture)
    {
        const auto format = actual->actual_capture->format;
        mInput.phase = AudioStreamPhase::running;
        mInput.source = configuration.source;
        mInput.actual_format = format;
        mFrameBytes = static_cast<std::size_t>(format.channels) * (format.container_bits / 8U);
        mFanout.reset(configuration.source, source_restarted);
    }
    return ModuleStatus::ok;
}

ModuleResult<NativeCaptureStep> NativeAudioSession::capture_step() noexcept
{
    if (mInput.phase != AudioStreamPhase::running || mFrameBytes == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    const auto output = std::span{mBytes}.first(mBytes.size() - (mBytes.size() % mFrameBytes));
    const auto captured = mRegistry.read_capture(mModule, mSession, output);
    if (!captured)
    {
        mInput.fault = captured.error();
        mInput.phase = AudioStreamPhase::faulted;
        return std::unexpected(captured.error());
    }
    const auto* block = std::get_if<AudioBlockInfo>(&*captured);
    const auto payload = block == nullptr ? std::span<const std::byte>{} : output.first(static_cast<std::size_t>(block->frames) * mFrameBytes);
    if (const auto status = mFanout.publish(*captured, payload); status != ModuleStatus::ok)
    {
        mInput.fault = status;
        mInput.phase = AudioStreamPhase::faulted;
        return std::unexpected(status);
    }
    if (block != nullptr)
    {
        mRegistry.note_audio_ingress(mModule, *block);
    }
    const auto observed = mRegistry.input_snapshot(mModule, mSession);
    if (!observed)
    {
        return std::unexpected(observed.error());
    }
    mInput = *observed;
    return std::holds_alternative<AudioPending>(*captured) ? NativeCaptureStep::pending : NativeCaptureStep::delivered;
}

ModuleStatus NativeAudioSession::stop() noexcept
{
    if (mModule.value == 0U)
    {
        return ModuleStatus::ok;
    }
    mTxTap.end(true); // Keep queued TX samples and metadata through checked cleanup.
    const auto status = mRegistry.close(mModule);
    mInput.fault = status;
    if (status != ModuleStatus::ok)
    {
        mInput.phase = AudioStreamPhase::cleanup_pending;
        mInput.meter.reset();
        mEndpoints.cleanup_pending = true;
        return status;
    }
    mModemPlayback.reset();
    mModule = {};
    mSession = {};
    mCreated = false;
    mFrameBytes = 0U;
    mInput.phase = AudioStreamPhase::stopped;
    mInput.actual_format.reset();
    mInput.meter.reset();
    mEndpoints = {};
    mFanout.reset();
    return ModuleStatus::ok;
}

ModuleResult<AudioInputSnapshot> NativeAudioSession::begin_tx_observation() noexcept
{
    if (mTxTap.held())
    {
        return std::unexpected(ModuleStatus::busy);
    }
    if (!mCreated || !mEndpoints.actual_playback || mEndpoints.playback_stream == 0U || mEndpoints.cleanup_pending)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    const auto epoch = detail::issue_identity();
    if (epoch == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    return mTxTap.begin({mSession, mEndpoints.playback_stream, epoch}, mEndpoints.actual_playback->format);
}

ModuleResult<AudioHardwareLevel> NativeAudioSession::level(AudioDirection direction) noexcept
{
    return mRegistry.hardware_audio_level(mModule, mSession, direction);
}

ModuleResult<AudioHardwareLevel> NativeAudioSession::set_level(AudioDirection direction, AudioLevelSetting value) noexcept
{
    return mRegistry.set_hardware_audio_level(mModule, mSession, direction, value);
}

ModuleResult<AudioPlaybackToken> NativeAudioSession::begin_playback(std::uint64_t stream) noexcept
{
    auto token = mRegistry.begin_audio_playback(mModule, mSession, stream);
    // Only the modem output stream takes the output level; the monitor has its
    // own stream identity and is never scaled.
    if (token && stream != 0U && stream == mEndpoints.playback_stream)
    {
        mModemPlayback = *token;
        mTxTap.began(*token, observation_time());
    }
    return token;
}

ModuleStatus NativeAudioSession::submit_playback(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes) noexcept
{
    const bool modem = mModemPlayback && token == *mModemPlayback;
    auto submitted = bytes;
    if (modem && !mOutputGain.unity())
    {
        // Rescale from the unchanged caller bytes on each attempt. A busy
        // attempt publishes nothing; acceptance publishes this exact copy.
        if (!mEndpoints.actual_playback)
        {
            return ModuleStatus::unavailable;
        }
        if (bytes.size() > mScaled.size())
        {
            return ModuleStatus::invalid;
        }
        const auto copy = std::span{mScaled}.first(bytes.size());
        std::ranges::copy(bytes, copy.begin());
        if (const auto applied = mOutputGain.apply(mEndpoints.actual_playback->format, copy); applied != ModuleStatus::ok)
        {
            return applied;
        }
        submitted = copy;
    }
    const auto status = mRegistry.submit_audio_playback(mModule, token, first_frame, submitted);
    if (status == ModuleStatus::ok && modem)
    {
        mTxTap.accepted(token, first_frame, submitted, observation_time());
    }
    return status;
}

ModuleStatus NativeAudioSession::finish_playback(AudioPlaybackToken token, std::uint64_t end_frame) noexcept
{
    const auto status = mRegistry.finish_audio_playback(mModule, token, end_frame);
    if (status == ModuleStatus::ok)
    {
        mTxTap.finished(token, end_frame, observation_time());
    }
    return status;
}

ModuleResult<AudioPlaybackProgress> NativeAudioSession::playback_progress(AudioPlaybackToken token) noexcept
{
    auto progress = mRegistry.audio_playback_progress(mModule, token);
    if (progress)
    {
        mTxTap.progressed(*progress, observation_time());
    }
    return progress;
}

ModuleStatus NativeAudioSession::abort_playback(AudioPlaybackToken token) noexcept
{
    const auto status = mRegistry.abort_audio_playback(mModule, token);
    if (status == ModuleStatus::ok)
    {
        // Terminal progress remains queryable until the next operation. Keep
        // the actual final played count when the provider can supply it.
        const auto progress = mTxTap.held() && mModemPlayback && token == *mModemPlayback
            ? mRegistry.audio_playback_progress(mModule, token)
            : ModuleResult<AudioPlaybackProgress>{std::unexpected(ModuleStatus::unavailable)};
        if (progress)
        {
            mTxTap.progressed(*progress, observation_time());
        }
        mTxTap.aborted(token, observation_time());
    }
    return status;
}

} // namespace modem_app::terminal