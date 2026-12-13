/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "native_audio_session.hpp"
#include "recording_panel_contract.hpp"
#include "recording_session.hpp"

#include <chrono>
#include <future>
#include <utility>
#include <vector>

namespace modem_app::terminal
{

// Serialized by the existing Audio worker. Each direction has an independent
// Audio subscription, recorder root and checked cleanup result.
class RecordingCollection final
{
public:
    RecordingCollection(ModuleRegistry& registry, NativeAudioSession& audio, const std::filesystem::path& library, std::filesystem::path recordings_directory = {}) noexcept
        : mAudio{audio}, mLibrary{library}, mRecordingsDirectory{std::move(recordings_directory)}, mRx{registry}, mTx{registry}
    {
    }

    void start(const RecordingStartRequest& request, AudioFanout* rx, const AudioInputSnapshot& rx_input, const std::optional<AudioFormat>& tx_format);
    void step_rx();
    void step_tx();
    [[nodiscard]] ModuleStatus stop(bool interrupted);
    [[nodiscard]] bool active() const noexcept;
    [[nodiscard]] bool retrying() const noexcept;
    [[nodiscard]] bool can_stop() const noexcept;
    [[nodiscard]] bool rx_pending() const noexcept;
    [[nodiscard]] const AudioRecordingSnapshot& rx() const noexcept { return mRx.view; }
    [[nodiscard]] const AudioRecordingSnapshot& tx() const noexcept { return mTx.view; }
    [[nodiscard]] const auto& timing_path() const noexcept { return mWrittenTimingPath; }
    [[nodiscard]] const auto& timing_detail() const noexcept { return mTimingDetail; }

    [[nodiscard]] static std::filesystem::path timing_path_for(const std::filesystem::path& tx_path);

private:
    struct Track
    {
        explicit Track(ModuleRegistry& registry) noexcept : recorder{registry} {}
        RecordingSession recorder;
        AudioRecordingSnapshot view{};
        ModuleStatus latest{ModuleStatus::ok};
        bool partial{};
    };

    void start_track(Track& track, AudioFanout& fanout, const AudioInputSnapshot& input, const std::filesystem::path& path);
    void step_track(Track& track);
    void publish(Track& track, ModuleStatus status);
    void retire_tx_observation();
    void update_timing();

    NativeAudioSession& mAudio;
    const std::filesystem::path& mLibrary;
    const std::filesystem::path mRecordingsDirectory;
    Track mRx;
    Track mTx;
    bool mTxObserving{};
    std::optional<std::chrono::steady_clock::time_point> mTxDrainDeadline{};
    std::uint64_t mStartedNs{};
    std::optional<std::uint64_t> mRxAttachedNs{};
    std::vector<AudioTxBurst> mBursts{};
    std::optional<std::filesystem::path> mPendingTimingPath{};
    std::optional<std::filesystem::path> mWrittenTimingPath{};
    std::string mTimingDetail{};
    std::future<bool> mTimingWrite{};
};

} // namespace modem_app::terminal
