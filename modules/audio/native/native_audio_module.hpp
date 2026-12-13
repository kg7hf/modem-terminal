/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "native_audio_backend.hpp"
#include "terminal/module.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace modem_modules
{

// The ST07B native Audio root: Module lifecycle + NativeAudio control +
// AudioInput source over the exact-format backend. The host is the sole
// serialized caller of every control method; the backend's worker threads
// only touch the bounded rings through the sink/source callbacks, under the
// ring and lane mutexes.
//
// Outputs are two LANES - the modem playback and the optional listening
// monitor - routed by token.stream. Lanes on DISTINCT endpoints run
// independent physical streams with their own clocks; a monitor naming the
// modem's endpoint shares ONE physical stream whose configured formats must
// agree, admits one operation at a time (the monitor yields busy to the modem
// grant and vice versa) and is never mixed.
//
// roles(): the coordinated v3 RoleViews appends audio_input/native_audio
// pointers; until that central header revision lands here, roles() returns
// the v2 views (all null) and the typed interfaces are reachable directly.
class NativeAudioModule : public modem_app::terminal::Module, public modem_app::terminal::NativeAudio, public modem_app::terminal::AudioInput, private NativeAudioRawSink
{
public:
    explicit NativeAudioModule(NativeAudioBackend& backend,
                               std::span<const modem_app::terminal::ModuleActivityPublication> supervision = {}) noexcept;
    NativeAudioModule(const NativeAudioModule&) = delete;
    NativeAudioModule& operator=(const NativeAudioModule&) = delete;
    virtual ~NativeAudioModule() noexcept = default;

    // Module
    [[nodiscard]] modem_app::terminal::RoleViews roles() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleDiagnostic diagnostic() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus start() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus request_stop() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus drain() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus Release() noexcept override;

    // NativeAudio
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioListResult> enumerate(modem_app::terminal::AudioDirection direction,
                                                                                                    std::span<modem_app::terminal::AudioDeviceDescriptor> output) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioListResult> formats(modem_app::terminal::AudioDirection direction, const modem_app::terminal::AudioDeviceId& device,
                                                                                                  std::span<modem_app::terminal::AudioFormat> output) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus supports(modem_app::terminal::AudioDirection direction, const modem_app::terminal::AudioEndpointSelection& selection) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus configure(const modem_app::terminal::NativeAudioConfiguration& configuration) noexcept override;
    [[nodiscard]] modem_app::terminal::AudioNativeSnapshot native_snapshot() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioHardwareLevel> hardware_level(modem_app::terminal::AudioDirection direction) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioHardwareLevel> set_hardware_level(modem_app::terminal::AudioDirection direction, modem_app::terminal::AudioLevelUnit unit,
                                                                                                                double value) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus begin_playback(modem_app::terminal::AudioPlaybackToken token) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus submit_playback(modem_app::terminal::AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> samples) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus finish_playback(modem_app::terminal::AudioPlaybackToken token, std::uint64_t end_frame) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioPlaybackProgress> playback_progress(modem_app::terminal::AudioPlaybackToken token) const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus abort_playback(modem_app::terminal::AudioPlaybackToken token) noexcept override;

    // AudioInput
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioCaptureResult> capture(std::span<std::byte> output) noexcept override;
    [[nodiscard]] modem_app::terminal::AudioInputSnapshot input_snapshot() const noexcept override;

private:
    // Bounded capture ring: the backend worker pushes raw blocks, the host's
    // capture() pops them. A full ring drops the OLDEST undelivered block,
    // counts the loss and latches a discontinuity that precedes the next
    // delivered block; capture itself is never stalled.
    static constexpr std::size_t ring_capacity = 8U;

    struct RingBlock
    {
        std::uint64_t first_frame{};
        std::uint32_t frames{};
        std::uint32_t bytes{};
    };

    // One output lane: the modem playback or the listening monitor.
    struct OutputLane
    {
        bool configured{};
        bool shares_playback{}; // the monitor named the modem's endpoint
        NativeAudioEndpoint slot{NativeAudioEndpoint::playback};
        std::uint64_t stream_id{};
        std::uint16_t frames_per_block{};
        std::size_t frame_bytes{};
        std::unique_ptr<std::byte[]> fifo{};
        std::size_t fifo_capacity{};
        std::size_t fifo_head{};
        std::size_t fifo_count{};
        std::optional<modem_app::terminal::AudioPlaybackToken> active{};
        modem_app::terminal::AudioPlaybackProgress progress{};
        std::uint64_t submitted{};
        std::optional<std::uint64_t> finish{};
        // PAYLOAD frames whose buffers the device has returned: startup and
        // underrun silence never counts as played modem audio.
        std::uint64_t played_payload{};
        bool filled_payload{};
        bool gap_after_payload{};
        // Device-error baseline at begin: later errors fold into the
        // operation's status so a write failure can never look played.
        std::uint32_t base_device_errors{};
    };

    // Attributes device-completed buffers to the payload they carried. Every
    // fill pushes one entry; completions pop in the same strict FIFO order
    // the device returns buffers, crediting only the frames that came from a
    // lane's queue - silence entries credit nothing.
    struct SlotFill
    {
        OutputLane* lane{};
        std::uint32_t payload_frames{};
    };

    struct SlotTracking
    {
        std::uint64_t seen_completed{};
        std::array<SlotFill, 2U * ring_capacity> in_flight{};
        std::size_t head{};
        std::size_t count{};
    };

    // Routes one physical output slot's pull to whichever lane owns it now.
    class SlotSource final : public NativeAudioRawSource
    {
    public:
        void bind(NativeAudioModule& owner, NativeAudioEndpoint slot) noexcept
        {
            mOwner = &owner;
            mSlot = slot;
        }

        void on_playback_completed() noexcept override
        {
            const std::lock_guard lock{mOwner->mLaneMutex};
            mOwner->reconcile_slot_locked(mSlot);
        }

        [[nodiscard]] std::uint32_t fill_playback(std::span<std::byte> interleaved, std::uint64_t first_frame, std::uint32_t frames) noexcept override
        {
            return mOwner->fill_slot(mSlot, interleaved, first_frame, frames);
        }

    private:
        NativeAudioModule* mOwner{};
        NativeAudioEndpoint mSlot{NativeAudioEndpoint::playback};
    };

    // NativeAudioRawSink (backend capture worker)
    void on_capture_completed(std::uint64_t completed_buffers) noexcept override;
    void on_captured(std::span<const std::byte> interleaved, std::uint64_t first_frame, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t fill_slot(NativeAudioEndpoint slot, std::span<std::byte> interleaved, std::uint64_t first_frame, std::uint32_t frames) noexcept;

    void note_diagnostic(const ::modem::common::Status& status) noexcept;
    [[nodiscard]] modem_app::terminal::AudioSourceStamp current_stamp() const noexcept;
    [[nodiscard]] std::optional<modem_app::terminal::AudioMeter> read_meter(NativeAudioEndpoint endpoint) const noexcept;
    [[nodiscard]] static std::uint16_t choose_frames_per_block(const modem_app::terminal::AudioFormat& format) noexcept;
    [[nodiscard]] OutputLane* lane_for_stream(std::uint64_t stream) noexcept;
    [[nodiscard]] const OutputLane* lane_for_stream(std::uint64_t stream) const noexcept;
    [[nodiscard]] OutputLane& other_lane(const OutputLane& lane) noexcept;
    [[nodiscard]] modem_app::terminal::ModuleStatus open_lane(OutputLane& lane, const modem_app::terminal::AudioEndpointSelection& selection) noexcept;
    [[nodiscard]] SlotTracking& tracking_of(NativeAudioEndpoint slot) noexcept;
    [[nodiscard]] const SlotTracking& tracking_of(NativeAudioEndpoint slot) const noexcept;
    void reconcile_slot_locked(NativeAudioEndpoint slot) noexcept;
    void resync_slot_locked(NativeAudioEndpoint slot) noexcept;
    [[nodiscard]] std::uint64_t pending_credit_locked(NativeAudioEndpoint slot, const OutputLane& lane) const noexcept;
    void retire_if_played_locked(OutputLane& lane) noexcept;

    NativeAudioBackend& mBackend;
    modem_app::terminal::ModuleActivityPublication mCaptureProgress{};
    modem_app::terminal::ModuleActivityPublication mModemProgress{};
    modem_app::terminal::ModuleActivityPublication mMonitorProgress{};
    // Only the serialized lane-reconciliation path touches these totals.
    std::uint64_t mCompletedModemBuffers{};
    std::uint64_t mCompletedMonitorBuffers{};
    modem_app::terminal::ModuleDiagnostic mDiagnostic{};
    modem_app::terminal::NativeAudioConfiguration mConfiguration{};
    bool mConfigured{};
    bool mStarted{};
    bool mStopRequested{};
    bool mDrained{};
    bool mCleanupPending{};
    bool mCaptureFault{};
    modem_app::terminal::ModuleStatus mFault{modem_app::terminal::ModuleStatus::ok};

    // Capture side (ring shared with the backend worker).
    mutable std::mutex mRingMutex;
    std::array<RingBlock, ring_capacity> mRingInfo{};
    std::unique_ptr<std::byte[]> mRingBytes{};
    std::size_t mRingBlockBytes{};
    std::size_t mRingHead{};
    std::size_t mRingCount{};
    std::uint16_t mCaptureFramesPerBlock{};
    std::atomic<std::uint64_t> mEpochIncrements{};
    std::uint64_t mDeliveredFrames{};
    std::uint64_t mNextFrame{};
    std::uint64_t mOverrunEvents{};
    std::uint64_t mDiscardedFrames{};
    std::optional<modem_app::terminal::AudioDiscontinuity> mPendingGap{};

    // Output side (lanes shared with the backend workers).
    mutable std::mutex mLaneMutex;
    OutputLane mModem{};
    OutputLane mMonitor{};
    SlotTracking mPlaybackTracking{};
    SlotTracking mMonitorTracking{};
    SlotSource mPlaybackSource{};
    SlotSource mMonitorSource{};
    bool mPlaybackSlotStarted{};
    bool mMonitorSlotStarted{};
};

} // namespace modem_modules
