/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_fanout.hpp"

namespace modem_app::terminal
{

inline constexpr std::size_t audio_tx_burst_capacity = 128U;

enum class AudioTxBurstOutcome : std::uint8_t
{
    pending, // No terminal playback outcome was observed before the tap froze.
    played,
    aborted,
    faulted
};

// One burst with accepted samples in the observation. These are host acceptance
// and progress-observation times, NEVER sample playout or RF transmission times.
// The WAV concatenates accepted payload; gaps between bursts are not silence.
struct AudioTxBurst
{
    AudioPlaybackToken token{};
    std::uint64_t playback_first_frame{};    // Original position within token.
    std::uint64_t observation_first_frame{}; // Position in concatenated PCM.
    std::uint64_t accepted_frames{};
    std::uint64_t first_accepted_monotonic_ns{};
    std::uint64_t last_accepted_monotonic_ns{};
    // Absent when observation began during an existing playback operation.
    std::optional<std::uint64_t> begin_monotonic_ns{};
    std::optional<std::uint64_t> declared_end_frame{};
    std::optional<std::uint64_t> finish_monotonic_ns{};
    std::optional<AudioPlaybackProgress> progress{};
    std::uint64_t progress_monotonic_ns{};
    AudioTxBurstOutcome outcome{AudioTxBurstOutcome::pending};
    std::uint64_t outcome_monotonic_ns{};
};

// Host-only, serialized by NativeAudioSession's existing control owner. This
// observes already accepted modem output; it never owns or calls an endpoint.
// RX fan-out is separate and unchanged. Subscriber overflow uses AudioFanout's
// existing independent gap accounting. Metadata exhaustion freezes a partial
// observation BEFORE admitting an unrepresentable block to this fan-out.
class AudioTxTap final
{
public:
    [[nodiscard]] ModuleResult<AudioInputSnapshot> begin(AudioSourceStamp source, const AudioFormat& format) noexcept;
    [[nodiscard]] bool held() const noexcept { return mState != State::idle; }
    [[nodiscard]] AudioFanout& subscriptions() noexcept { return mFanout; }
    [[nodiscard]] std::span<const AudioTxBurst> timeline() const noexcept { return std::span{mBursts}.first(mBurstCount); }
    [[nodiscard]] bool partial() const noexcept { return mPartial; }

    void began(AudioPlaybackToken token, std::uint64_t monotonic_ns) noexcept;
    // Called ONLY after native submission succeeds, with the submitted bytes.
    // Observer failure cannot turn native success into busy or another error.
    void accepted(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes,
                  std::uint64_t monotonic_ns) noexcept;
    void finished(AudioPlaybackToken token, std::uint64_t end_frame, std::uint64_t monotonic_ns) noexcept;
    void progressed(const AudioPlaybackProgress& progress, std::uint64_t monotonic_ns) noexcept;
    void aborted(AudioPlaybackToken token, std::uint64_t monotonic_ns) noexcept;

    // Freeze both PCM and metadata. EOF follows queued blocks even on a partial
    // end: publishing a source gap here would discard the accepted prefix.
    void end(bool interrupted = false) noexcept;
    // The owner calls this ONLY after every observer has detached/checked-close.
    // A frozen observation is never reset by begin while its drain is owed.
    [[nodiscard]] ModuleStatus release() noexcept;

private:
    enum class State : std::uint8_t { idle, observing, frozen };
    [[nodiscard]] AudioTxBurst* find(AudioPlaybackToken token) noexcept;

    AudioFanout mFanout{};
    AudioInputSnapshot mInput{};
    std::array<AudioTxBurst, audio_tx_burst_capacity> mBursts{};
    std::size_t mBurstCount{};
    std::optional<AudioPlaybackToken> mBegunToken{};
    std::uint64_t mBeginMonotonicNs{};
    State mState{State::idle};
    bool mPartial{};
};

} // namespace modem_app::terminal
