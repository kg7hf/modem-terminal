/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_fanout.hpp"
#include "audio_tx_tap.hpp"
#include "module_registry.hpp"
#include "software_gain.hpp"

namespace modem_app::terminal
{

enum class NativeCaptureStep : std::uint8_t
{
    delivered,
    pending
};

// The existing host control worker owns this session and the registry it
// borrows. Queries can mount a provider without opening a physical endpoint.
class NativeAudioSession final
{
public:
    NativeAudioSession(ModuleRegistry& registry, const std::filesystem::path& path) noexcept : mRegistry{registry}, mPath{path} {}
    NativeAudioSession(const NativeAudioSession&) = delete;
    NativeAudioSession& operator=(const NativeAudioSession&) = delete;

    [[nodiscard]] ModuleResult<AudioListResult> enumerate(AudioDirection direction, std::span<AudioDeviceDescriptor> output) noexcept;
    [[nodiscard]] ModuleResult<AudioListResult> formats(AudioDirection direction, const AudioDeviceId& device, std::span<AudioFormat> output) noexcept;
    [[nodiscard]] ModuleStatus validate(const NativeAudioConfiguration& configuration) noexcept;
    [[nodiscard]] ModuleStatus start(NativeAudioConfiguration configuration, bool source_restarted = false) noexcept;
    // One source event, including discontinuities, or Pending when drained.
    [[nodiscard]] ModuleResult<NativeCaptureStep> capture_step() noexcept;
    [[nodiscard]] ModuleStatus step() noexcept
    {
        const auto result = capture_step();
        return result ? ModuleStatus::ok : result.error();
    }
    [[nodiscard]] ModuleStatus stop() noexcept;

    [[nodiscard]] bool cleanup_pending() const noexcept { return mInput.phase == AudioStreamPhase::cleanup_pending; }
    [[nodiscard]] const AudioInputSnapshot& input() const noexcept { return mInput; }
    [[nodiscard]] const AudioNativeSnapshot& endpoints() const noexcept { return mEndpoints; }
    [[nodiscard]] AudioFanout& subscriptions() noexcept { return mFanout; }
    // An optional observer of accepted modem TX payload, across repeated bursts.
    // Source identity is the output session/stream; each observation has a new
    // epoch. Offsets are concatenated accepted samples, not a device clock.
    [[nodiscard]] ModuleResult<AudioInputSnapshot> begin_tx_observation() noexcept;
    [[nodiscard]] AudioFanout& tx_subscriptions() noexcept { return mTxTap.subscriptions(); }
    [[nodiscard]] std::span<const AudioTxBurst> tx_observation_timeline() const noexcept { return mTxTap.timeline(); }
    [[nodiscard]] bool tx_observation_partial() const noexcept { return mTxTap.partial(); }
    void end_tx_observation(bool interrupted = false) noexcept { mTxTap.end(interrupted); }
    // Call after Recording has drained EOF and completed its checked close.
    [[nodiscard]] ModuleStatus release_tx_observation() noexcept { return mTxTap.release(); }
    [[nodiscard]] ModuleResult<AudioHardwareLevel> level(AudioDirection direction) noexcept;
    [[nodiscard]] ModuleResult<AudioHardwareLevel> set_level(AudioDirection direction, AudioLevelSetting value) noexcept;
    [[nodiscard]] ModuleResult<AudioPlaybackToken> begin_playback(std::uint64_t stream) noexcept;
    [[nodiscard]] ModuleStatus submit_playback(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes) noexcept;
    [[nodiscard]] ModuleStatus finish_playback(AudioPlaybackToken token, std::uint64_t end_frame) noexcept;
    [[nodiscard]] ModuleResult<AudioPlaybackProgress> playback_progress(AudioPlaybackToken token) noexcept;
    [[nodiscard]] ModuleStatus abort_playback(AudioPlaybackToken token) noexcept;
    // The operator's software level for modem transmit output, 0 (mute) to
    // 10000 (unchanged). It scales a copy of each submit to the modem output
    // stream from the next submit; monitor output and the caller's bytes are
    // never changed. A level above 10000 is refused and the current one kept.
    [[nodiscard]] ModuleStatus set_output_level(std::uint32_t level) noexcept { return mOutputGain.set_level(level); }
    [[nodiscard]] std::uint32_t output_level() const noexcept { return mOutputGain.level(); }

private:
    [[nodiscard]] ModuleStatus mount() noexcept;

    ModuleRegistry& mRegistry;
    const std::filesystem::path& mPath;
    ModuleId mModule{};
    SessionStamp mSession{};
    AudioFanout mFanout{};
    AudioTxTap mTxTap{};
    AudioInputSnapshot mInput{};
    AudioNativeSnapshot mEndpoints{};
    std::array<std::byte, audio_block_max_bytes> mBytes{};
    std::size_t mFrameBytes{};
    SoftwareGain mOutputGain{};
    // The modem output's playback, the only one the output level scales.
    std::optional<AudioPlaybackToken> mModemPlayback{};
    std::array<std::byte, audio_block_max_bytes> mScaled{};
    bool mCreated{};
};

} // namespace modem_app::terminal
