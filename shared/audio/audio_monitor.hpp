/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "native_audio_session.hpp"

namespace modem_app::terminal
{

// The serialized control owner feeds this monitor from one copied subscription.
// Output sample positions start at zero for each exclusive registry grant.
class AudioMonitor final
{
public:
    [[nodiscard]] static bool compatible(const AudioFormat& input, const AudioFormat& output) noexcept;
    [[nodiscard]] ModuleStatus start(NativeAudioSession& session, const AudioFormat& format) noexcept;
    [[nodiscard]] ModuleStatus stop(NativeAudioSession& session) noexcept;
    void reset() noexcept;
    void set_volume(std::uint8_t percent, bool muted) noexcept;

    [[nodiscard]] std::span<std::byte> storage() noexcept { return mSamples; }
    [[nodiscard]] bool needs_input() const noexcept { return mToken && mPendingBytes == 0U && !mEof; }
    [[nodiscard]] std::optional<AudioPlaybackToken> token() const noexcept { return mToken; }
    [[nodiscard]] const std::optional<AudioPlaybackProgress>& progress() const noexcept { return mProgress; }

    [[nodiscard]] ModuleStatus accept(const AudioCaptureResult& result) noexcept;
    [[nodiscard]] ModuleStatus step(NativeAudioSession& session) noexcept;

private:
    std::array<std::byte, audio_block_max_bytes> mSamples{};
    std::optional<AudioPlaybackToken> mToken{};
    std::optional<AudioPlaybackProgress> mProgress{};
    AudioFormat mFormat{};
    std::uint64_t mNextFrame{};
    std::size_t mPendingBytes{};
    std::size_t mPendingFrames{};
    std::uint8_t mVolume{100U};
    bool mMuted{};
    bool mEof{};
    bool mDeclaredEnd{};
};

} // namespace modem_app::terminal
