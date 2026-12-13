/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "live_audio_route.hpp"

namespace modem_app::terminal
{

static_assert(ale_unadjusted_input_level == software_level_unity);

ModuleStatus LiveAleRoute::start(NativeAudioSession& audio, const std::filesystem::path& library, AleRxProfile profile) noexcept
{
    if (mModule.value != 0U)
    {
        return ModuleStatus::busy;
    }
    if (audio.input().phase != AudioStreamPhase::running || profile.own_address.empty() || library.empty())
    {
        return ModuleStatus::unavailable;
    }
    if (audio.input().actual_format != replay_pcm16_format)
    {
        return ModuleStatus::unsupported;
    }
    const auto loaded = mRegistry.load(library);
    if (!loaded)
    {
        return loaded.error();
    }
    mModule = *loaded;
    profile.source_kind = AudioSourceKind::device;
    profile.source = audio.input().source;
    mSession = profile.source.session;
    auto status = mRegistry.create(mModule, mSession, ModuleRole::ale_receive);
    if (status == ModuleStatus::ok)
    {
        status = mRegistry.configure_ale(mModule, mSession, profile);
    }
    if (status == ModuleStatus::ok)
    {
        status = mRegistry.start(mModule);
    }
    if (status == ModuleStatus::ok)
    {
        const auto subscribed = audio.subscriptions().attach();
        if (subscribed)
        {
            mSubscription = *subscribed;
            mCaptureSource = profile.source;
            return ModuleStatus::ok;
        }
        status = subscribed.error();
    }
    const auto cleanup = stop(audio);
    return cleanup == ModuleStatus::ok ? status : cleanup;
}

ModuleStatus LiveAleRoute::step(NativeAudioSession& audio) noexcept
{
    if (mSubscription.value == 0U)
    {
        return ModuleStatus::unavailable;
    }
    if (mStationSuspended)
    {
        return audio.subscriptions().skip_pending(mSubscription);
    }
    if (!mPending)
    {
        auto event = audio.subscriptions().take(mSubscription, mBytes);
        if (!event)
        {
            return event.error();
        }
        // The level scales this private copy once, as it is taken. A busy
        // submit below keeps mPending and retries these same scaled bytes.
        if (const auto* taken = std::get_if<AudioBlockInfo>(&*event))
        {
            const auto adjusted = mInputGain.adjust(*taken, std::span{mBytes}.first(static_cast<std::size_t>(taken->frames) * 2U));
            if (adjusted != ModuleStatus::ok)
            {
                return adjusted;
            }
            mPendingInputLevel = mInputGain.level();
        }
        mPending = *event;
    }
    ModuleStatus status{ModuleStatus::ok};
    if (const auto* block = std::get_if<AudioBlockInfo>(&*mPending))
    {
        status = mRegistry.submit_ale(mModule, *block, std::span{mBytes}.first(static_cast<std::size_t>(block->frames) * 2U), mPendingInputLevel);
        if (status == ModuleStatus::ok)
        {
            mAcceptedInputMeter = mInputGain.meter();
        }
    }
    else if (const auto* gap = std::get_if<AudioDiscontinuity>(&*mPending))
    {
        status = mRegistry.gap_ale(mModule, *gap);
        if (status == ModuleStatus::ok)
        {
            mCaptureSource = gap->source;
            mAcceptedInputMeter.reset();
            ++mSourceGaps;
        }
    }
    else if (std::holds_alternative<AudioEnd>(*mPending))
    {
        status = ModuleStatus::failed;
    }
    if (status != ModuleStatus::busy)
    {
        mPending.reset();
    }
    return status;
}

ModuleResult<std::optional<AleRxObservation>> LiveAleRoute::poll() noexcept
{
    return mRegistry.poll_ale_observation(mModule, mSession);
}

ModuleResult<AleRxProgress> LiveAleRoute::progress() noexcept
{
    return mRegistry.ale_progress(mModule, mSession);
}

ModuleResult<AudioSubscriptionStats> LiveAleRoute::stats(NativeAudioSession& audio) const noexcept
{
    return audio.subscriptions().stats(mSubscription);
}

ModuleStatus LiveAleRoute::suspend_station(NativeAudioSession& audio) noexcept
{
    if (mSubscription.value == 0U)
    {
        return ModuleStatus::unavailable;
    }
    mStationSuspended = true;
    mAcceptedInputMeter.reset();
    mStationWatermark.reset();
    mStationBoundaryReady = false;
    mPending.reset();
    return audio.subscriptions().skip_pending(mSubscription);
}

ModuleStatus LiveAleRoute::admit_station(NativeAudioSession& audio, AleStationRxContext context) noexcept
{
    if (!mStationSuspended || mSubscription.value == 0U)
    {
        return ModuleStatus::unavailable;
    }
    // Discard only the tune/settle interval in this subscription. Capture,
    // Recorder and any other subscriber keep their original stream.
    const auto skipped = audio.subscriptions().skip_pending(mSubscription);
    if (skipped != ModuleStatus::ok)
    {
        return skipped;
    }
    const auto& input = audio.input();
    if (!mStationWatermark)
    {
        mStationBarrierSource = input.source;
        mStationWatermark = input.captured_through_frame;
        mStationBoundaryReady = false;
        return ModuleStatus::busy;
    }
    if (input.source != mStationBarrierSource)
    {
        return ModuleStatus::stale;
    }
    if (!mStationBoundaryReady)
    {
        // Skip the first completed block after settle too: it can straddle
        // the cutoff. Once chosen, the end stays fixed while raw queues drain.
        if (input.captured_through_frame <= *mStationWatermark)
        {
            return ModuleStatus::busy;
        }
        mStationWatermark = input.captured_through_frame;
        mStationBoundaryReady = true;
    }
    if (input.next_frame < *mStationWatermark)
    {
        return ModuleStatus::busy;
    }
    context.next_frame = input.next_frame;
    const auto source = audio.input().source;
    if (source != mCaptureSource)
    {
        const auto gap = mRegistry.gap_ale(mModule, {source, context.next_frame, std::nullopt, AudioGapReason::capture_loss});
        if (gap != ModuleStatus::ok)
        {
            return gap;
        }
        mCaptureSource = source;
        mAcceptedInputMeter.reset();
        ++mSourceGaps;
        mMeasurementContextChanged = false; // the gap above already says so
    }
    else if (mMeasurementContextChanged)
    {
        // The same capture, but the Radio session behind it changed: a
        // zero-length discontinuity at the fence boundary retires every
        // learned noise baseline, distinct from an ordinary retune fence.
        const auto gap = mRegistry.gap_ale(mModule, {source, context.next_frame, std::nullopt, AudioGapReason::source_restart});
        if (gap != ModuleStatus::ok)
        {
            return gap;
        }
        mMeasurementContextChanged = false;
    }
    const auto admitted = mRegistry.fence_ale_channel(mModule, mSession, context);
    if (admitted == ModuleStatus::ok)
    {
        mStationSuspended = false;
        mAcceptedInputMeter.reset();
    }
    return admitted;
}

ModuleStatus LiveAleRoute::poll_protocol(::modem_app::AleProtocolObservation& observation) noexcept
{
    return mStationSuspended ? ModuleStatus::empty : mRegistry.poll_ale_protocol(mModule, mSession, observation);
}

ModuleResult<AleStationRxActivity> LiveAleRoute::station_activity() noexcept
{
    return mRegistry.ale_station_activity(mModule, mSession);
}

ModuleStatus LiveAleRoute::stop(NativeAudioSession& audio) noexcept
{
    mAcceptedInputMeter.reset();
    if (mSubscription.value != 0U)
    {
        static_cast<void>(audio.subscriptions().detach(mSubscription));
        mSubscription = {};
        mPending.reset();
        mInputGain.reset();
    }
    if (mModule.value == 0U)
    {
        return ModuleStatus::ok;
    }
    const auto status = mRegistry.close(mModule);
    if (status == ModuleStatus::ok)
    {
        mModule = {};
        mSession = {};
        mCaptureSource = {};
        mSourceGaps = 0U;
        mStationSuspended = false;
        mStationWatermark.reset();
    }
    return status;
}

} // namespace modem_app::terminal
