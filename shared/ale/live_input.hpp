/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/receive_decoder.hpp"
#include "shared/ale/scan_coordinator.hpp"
#include "modem/m141/rx/signal_presence.hpp"
#include "platform/capture_timeline.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <thread>

namespace modem_app
{

class AleCaptureSink
{
public:
    AleCaptureSink(const AleCaptureSink&) = delete;
    AleCaptureSink& operator=(const AleCaptureSink&) = delete;
    AleCaptureSink(AleCaptureSink&&) = delete;
    AleCaptureSink& operator=(AleCaptureSink&&) = delete;

    virtual void on_capture_samples(AleReceiveEpoch epoch, std::span<const float> samples) noexcept = 0;
    virtual void on_capture_gap(AleReceiveEpoch epoch, const CaptureGapEstimate& gap) noexcept = 0;

protected:
    AleCaptureSink() noexcept = default;
    ~AleCaptureSink() = default;
};

// Control-owner interface. Open/start may borrow the sink until successful
// stop. Stop is idempotent and its success proves that callbacks are quiescent.
// A backend may fail stop or close while its resources remain outstanding.
class AleCaptureDevice
{
public:
    AleCaptureDevice(const AleCaptureDevice&) = delete;
    AleCaptureDevice& operator=(const AleCaptureDevice&) = delete;
    AleCaptureDevice(AleCaptureDevice&&) = delete;
    AleCaptureDevice& operator=(AleCaptureDevice&&) = delete;

    [[nodiscard]] virtual Status open(std::string_view input_identity, AleReceiveEpoch epoch, AleCaptureSink& sink) noexcept = 0;
    [[nodiscard]] virtual Status start() noexcept = 0;
    [[nodiscard]] virtual Status stop() noexcept = 0;
    [[nodiscard]] virtual Status close() noexcept = 0;
    [[nodiscard]] virtual bool is_open() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t stream_errors() const noexcept = 0;
    [[nodiscard]] virtual Result<std::uint8_t> set_level(std::uint8_t percent) noexcept = 0;

protected:
    AleCaptureDevice() noexcept = default;
    ~AleCaptureDevice() = default;
};

enum class AleLivePhase : std::uint8_t
{
    stopped,
    running,
    stalled,
    faulted
};

struct AleLiveSnapshot
{
    AleLivePhase phase{};
    std::uint64_t captured_samples{};
    std::uint64_t processed_samples{};
    std::uint64_t dropped_blocks{};
    std::uint64_t capture_gaps{};
    Status error{};
};

// A source owns the device callback while it is open. Callbacks only copy
// one bounded record into the SPSC ring; the processing worker runs the DSP
// and publishes observations. The service owner drives start/stop/levels and
// health. The borrowed device and clock outlive this adapter.
class AleLiveInput final : public AleReceiveInput, public AleScanCapture, private AleCaptureSink, private AleProtocolFrameSink
{
public:
    static constexpr std::size_t maximum_capture_samples = 1024U;
    static constexpr std::size_t capture_block_capacity = 64U;
    static constexpr std::chrono::seconds capture_stall_timeout{3};

    AleLiveInput(AleCaptureDevice& device, const AleReceiveClock& clock) noexcept;
    ~AleLiveInput() noexcept;
    AleLiveInput(const AleLiveInput&) = delete;
    AleLiveInput& operator=(const AleLiveInput&) = delete;
    AleLiveInput(AleLiveInput&&) = delete;
    AleLiveInput& operator=(AleLiveInput&&) = delete;

    [[nodiscard]] Status decoder_status() const noexcept override { return Status::success(); }
    [[nodiscard]] Status start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept override;
    [[nodiscard]] Status stop_and_drain() noexcept override;
    [[nodiscard]] AleLiveSnapshot live_snapshot() noexcept;
    [[nodiscard]] Result<std::uint8_t> set_receive_level(std::uint8_t percent) noexcept;
    [[nodiscard]] Status configure_channels(std::span<const AleScanChannel> channels) noexcept override;
    [[nodiscard]] Status suspend_samples() noexcept override;
    // Close admission without touching the device. Stop uses this before
    // unkeying; suspend_samples() then drains the closed capture binding.
    void close_channel_admission() noexcept;
    [[nodiscard]] Result<std::uint64_t> admit_channel(std::size_t channel) noexcept override;
    [[nodiscard]] std::optional<AleScanActivity> activity() const noexcept override;
    [[nodiscard]] Status capture_health() noexcept override;
    // Owner-only. Mute retires the capture binding while retaining confirmed
    // tune identity. Resume opens a fresh binding and sample segment.
    [[nodiscard]] Status set_transmit_muted(bool muted) noexcept;
    void set_protocol_observations(bool enabled) noexcept;
    [[nodiscard]] Result<AleProtocolObservation> poll_protocol_observation() noexcept;
    [[nodiscard]] std::uint64_t dropped_protocol_observations() const noexcept;

private:
    static constexpr std::size_t protocol_queue_capacity = 8U;

    struct CaptureBlock
    {
        std::array<float, maximum_capture_samples> samples{};
        std::size_t count{};
        AleSamplePosition position{};
        std::uint64_t capture_tag{};
        std::uint64_t mute_revision{};
        std::uint64_t protocol_admission{};
        bool gap_before{};
    };

    void on_capture_samples(AleReceiveEpoch epoch, std::span<const float> samples) noexcept override;
    void on_capture_gap(AleReceiveEpoch epoch, const CaptureGapEstimate& gap) noexcept override;
    void on_protocol_frame(const ::modem::m141::Ale2GReceivedFrame& frame, AleReceiveEpoch epoch, AleSamplePosition end, std::uint64_t channel_generation,
                           std::optional<AleLocalQuality> quality) noexcept override;
    void run() noexcept;
    void advance_capture_position(std::uint64_t samples) noexcept;
    void report_decoder_status(Status status) noexcept;
    void process_presence(std::span<const float> samples, std::uint64_t tag) noexcept;
    void process_block(const CaptureBlock& block, std::uint64_t& active_tag) noexcept;
    [[nodiscard]] Status start_capture() noexcept;
    [[nodiscard]] Status retire_capture() noexcept;

    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);

    AleCaptureDevice& mDevice;
    const AleReceiveClock& mClock;
    AleReceiveDecoder mDecoder{};
    std::array<CaptureBlock, capture_block_capacity> mBlocks{};
    std::array<AleScanChannel, AleScanCoordinator::maximum_channels> mScanChannels{};
    std::size_t mScanChannelCount{};
    std::uint64_t mGateRevision{};
    std::atomic<std::uint64_t> mGateTag{};
    std::atomic<std::uint64_t> mActivityTag{};
    std::atomic<std::uint64_t> mActivityData{};
    std::atomic<std::uint64_t> mActivityMuteRevision{};
    // Odd while gated for own transmission. Even values also change after
    // TX, so a worker cannot feed a pre-TX buffer after the gate reopens.
    std::atomic<std::uint64_t> mMuteRevision{};
    std::uint64_t mWorkerMuteRevision{};
    struct ProtocolRecord
    {
        AleProtocolObservation observation{};
        std::uint64_t admission_revision{};
        std::uint64_t mute_revision{};
    };
    std::atomic<std::uint64_t> mProtocolAdmission{};
    std::uint64_t mWorkerProtocolAdmission{};
    std::array<ProtocolRecord, protocol_queue_capacity> mProtocolEvents{};
    std::atomic<std::uint64_t> mProtocolWritten{};
    std::atomic<std::uint64_t> mProtocolRead{};
    std::atomic<std::uint64_t> mProtocolDropped{};
    std::array<float, ::modem::m141::ale_presence_samples_for(::modem::m141::ale_presence_measure_symbols_default)> mPresenceSamples{};
    std::size_t mPresenceFilled{};
    std::uint64_t mPresenceCount{};
    AleInputIdentity mInputIdentity{};
    AleReceiveEpoch mDeviceEpoch{};
    AleSamplePosition mNextPosition{};
    bool mGapPending{};
    std::atomic<bool> mAccepting{};
    std::atomic<std::uint64_t> mWritten{};
    std::atomic<std::uint64_t> mRead{};
    std::atomic<std::uint64_t> mCaptured{};
    std::atomic<std::uint64_t> mProcessed{};
    std::atomic<std::uint64_t> mDropped{};
    std::atomic<std::uint64_t> mGaps{};
    std::atomic<bool> mWorkerFailed{};
    std::atomic<bool> mStopping{};
    std::thread mWorker{};
    bool mDecoderOpened{};
    bool mRunning{};
    bool mCaptureRunning{};
    std::chrono::steady_clock::time_point mLastCapture{};
    std::uint64_t mLastCapturedCount{};
    std::optional<std::uint8_t> mReceiveLevel{};
    Status mControlError{};
};

} // namespace modem_app
