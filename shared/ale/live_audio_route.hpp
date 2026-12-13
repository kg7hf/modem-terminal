/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "native_audio_session.hpp"
#include "software_gain.hpp"

namespace modem_app::terminal
{

// The control owner calls this route and the native source serially. The
// loaded ALE provider owns its worker and all bytes accepted by that worker.
class LiveAleRoute final
{
public:
    explicit LiveAleRoute(ModuleRegistry& registry) noexcept : mRegistry{registry} {}
    LiveAleRoute(const LiveAleRoute&) = delete;
    LiveAleRoute& operator=(const LiveAleRoute&) = delete;

    [[nodiscard]] ModuleStatus start(NativeAudioSession& audio, const std::filesystem::path& library, AleRxProfile profile) noexcept;
    [[nodiscard]] ModuleStatus step(NativeAudioSession& audio) noexcept;
    [[nodiscard]] ModuleResult<std::optional<AleRxObservation>> poll() noexcept;
    [[nodiscard]] ModuleResult<AleRxProgress> progress() noexcept;
    [[nodiscard]] ModuleResult<AudioSubscriptionStats> stats(NativeAudioSession& audio) const noexcept;
    [[nodiscard]] ModuleStatus stop(NativeAudioSession& audio) noexcept;
    [[nodiscard]] ModuleStatus suspend_station(NativeAudioSession& audio) noexcept;
    [[nodiscard]] ModuleStatus admit_station(NativeAudioSession& audio, AleStationRxContext context) noexcept;
    // A known Radio session or configuration change (connect, disconnect):
    // the next admission tells the provider, with a zero-length discontinuity
    // before its fence, that no measurement learned before it is comparable.
    void invalidate_measurement_context() noexcept { mMeasurementContextChanged = true; }
    [[nodiscard]] ModuleStatus poll_protocol(::modem_app::AleProtocolObservation& observation) noexcept;
    [[nodiscard]] ModuleResult<AleStationRxActivity> station_activity() noexcept;
    [[nodiscard]] std::uint64_t source_gaps() const noexcept { return mSourceGaps; }
    [[nodiscard]] bool station_suspended() const noexcept { return mStationSuspended; }
    [[nodiscard]] SubscriptionId subscription() const noexcept { return mSubscription; }
    [[nodiscard]] SessionStamp session() const noexcept { return mSession; }
    [[nodiscard]] bool cleanup_pending() const noexcept { return mModule.value != 0U && mSubscription.value == 0U; }
    // The operator's software level for ALE input, 0 (mute) to 10000 (unchanged).
    // It scales only this route's private copy, from the next block taken; the
    // raw capture, recording, meters and other subscribers are not touched.
    // A level above 10000 is refused and the current one kept.
    [[nodiscard]] ModuleStatus set_input_level(std::uint32_t level) noexcept { return mInputGain.set_level(level); }
    [[nodiscard]] std::uint32_t input_level() const noexcept { return mInputGain.level(); }
    // Peak and RMS of the last block ALE received, after the level: what the
    // modem hears, as opposed to the raw capture meter.
    [[nodiscard]] const std::optional<AudioMeter>& adjusted_input_meter() const noexcept { return mAcceptedInputMeter; }

private:
    ModuleRegistry& mRegistry;
    ModuleId mModule{};
    SessionStamp mSession{};
    SubscriptionId mSubscription{};
    AudioSourceStamp mCaptureSource{};
    std::uint64_t mSourceGaps{};
    AudioSourceStamp mStationBarrierSource{};
    std::optional<std::uint64_t> mStationWatermark{};
    bool mStationBoundaryReady{};
    bool mStationSuspended{};
    bool mMeasurementContextChanged{};
    std::optional<AudioCaptureResult> mPending{};
    std::uint32_t mPendingInputLevel{ale_unadjusted_input_level};
    SoftwareGainStage mInputGain{};
    std::optional<AudioMeter> mAcceptedInputMeter{};
    std::array<std::byte, audio_block_max_bytes> mBytes{};
};

} // namespace modem_app::terminal
