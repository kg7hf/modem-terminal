/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/m141/modulation/ale_tx_render.hpp"
#include "shared/ale/link_controller.hpp"
#include "shared/ale/station_types.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace modem_app
{

struct AlePlaybackProgress
{
    std::uint32_t terminal_buffer{}; // 0 until the final non-silent block is submitted
    std::uint32_t completed_buffers{};
    bool failed{};
};

// Owner-only boundary. Prepare may borrow the samples until Close succeeds.
// Close is idempotent and must quiesce any playback callbacks on success.
class AlePlaybackPort
{
public:
    AlePlaybackPort(const AlePlaybackPort&) = delete;
    AlePlaybackPort& operator=(const AlePlaybackPort&) = delete;
    AlePlaybackPort(AlePlaybackPort&&) = delete;
    AlePlaybackPort& operator=(AlePlaybackPort&&) = delete;

    [[nodiscard]] virtual bool available() const noexcept = 0;
    [[nodiscard]] virtual Status prepare(std::string_view device, std::span<const float> samples) noexcept = 0;
    [[nodiscard]] virtual Status confirm_channel(std::uint64_t frequency_hz) noexcept = 0;
    // Retire capture before TX or reopen a fresh stream after unkey.
    [[nodiscard]] virtual Status mute_receive(bool muted) noexcept = 0;
    // Remaining preparation time after rendering/setup and reserved post-key settle.
    [[nodiscard]] virtual Status key(std::optional<std::uint32_t> preparation_budget_ms = {}) noexcept = 0;
    [[nodiscard]] virtual bool key_expired() const noexcept = 0;
    [[nodiscard]] virtual bool radio_pending() const noexcept { return false; }
    [[nodiscard]] virtual Status play() noexcept = 0;
    [[nodiscard]] virtual AlePlaybackProgress progress() const noexcept = 0;
    [[nodiscard]] virtual Status unkey() noexcept = 0;
    [[nodiscard]] virtual Status close() noexcept = 0;

protected:
    AlePlaybackPort() noexcept = default;
    ~AlePlaybackPort() = default;
};

struct AlePlaybackCompletion
{
    AleLinkTransmissionToken token{};
    Status outcome{};
};

// The station owner polls through the keyed period. There are no waits or
// device calls from a sample callback. The port, the clock and the transmit
// storage outlive this object. The storage is the only memory a transmission
// is rendered in: playback never allocates, and a transmission that does not
// fit it is refused before anything is keyed.
class AleLinkPlayback final : public AleLinkOutput
{
public:
    AleLinkPlayback(AlePlaybackPort& port, const AleReceiveClock& clock, ::modem::m141::AleTxStorage storage) noexcept;
    ~AleLinkPlayback() noexcept;
    AleLinkPlayback(const AleLinkPlayback&) = delete;
    AleLinkPlayback& operator=(const AleLinkPlayback&) = delete;
    AleLinkPlayback(AleLinkPlayback&&) = delete;
    AleLinkPlayback& operator=(AleLinkPlayback&&) = delete;

    [[nodiscard]] Status configure_device(std::string_view name, std::chrono::milliseconds key_settle = {}) noexcept;
    [[nodiscard]] Status configure_call_scan_time(std::uint32_t duration_s) noexcept;
    [[nodiscard]] Status bind_channel(const AleLinkChannelState& channel) noexcept;
    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] std::optional<AlePlaybackCompletion> poll_completion() noexcept;

    [[nodiscard]] Status start(AleLinkTransmissionToken token, const ::modem::m141::Ale2GFrame& frame, std::size_t scanning_words,
                               std::optional<std::uint32_t> preparation_budget_ms = {}) noexcept override;
    [[nodiscard]] Status start_sounding(AleLinkTransmissionToken token, ::modem::m141::Ale2GWordType conclusion,
                                        std::string_view address, std::chrono::seconds duration) noexcept;
    [[nodiscard]] Status stop_and_drain() noexcept override;

private:
    enum class Phase : std::uint8_t
    {
        idle,
        keying,
        settling,
        playing,
        retiring,
        cleanup_required
    };

    [[nodiscard]] Status start_frame(AleLinkTransmissionToken token, const ::modem::m141::Ale2GFrame& frame,
                                     std::size_t repetitions, std::optional<std::uint32_t> preparation_budget_ms,
                                     std::size_t scanning_words = 0U) noexcept;
    [[nodiscard]] std::optional<AlePlaybackCompletion> finish(Status status) noexcept;

    AlePlaybackPort& mPort;
    const AleReceiveClock& mClock;
    ::modem::m141::AleTxStorage mStorage;
    std::array<char, ale_input_identity_capacity> mOutputDevice{};
    std::size_t mOutputDeviceLength{};
    AleLinkChannelState mChannel{};
    std::optional<AleLinkTransmissionToken> mToken{};
    std::size_t mAudioSamples{}; // The part of mStorage.samples holding the current transmission.
    std::chrono::milliseconds mKeySettle{};
    std::chrono::steady_clock::time_point mDeadline{};
    std::optional<std::chrono::steady_clock::time_point> mPreparationDeadline{};
    std::optional<std::uint32_t> mKeyBudget{};
    std::optional<std::uint32_t> mCallScanDuration{};
    Phase mPhase{Phase::idle};
    std::optional<Status> mTerminalStatus{};
    bool mMuted{};
    bool mKeyMayBeSet{};
};

} // namespace modem_app
