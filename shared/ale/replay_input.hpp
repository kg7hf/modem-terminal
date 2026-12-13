/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/receive_decoder.hpp"
#include "platform/file_io.hpp"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <thread>

namespace modem_app
{

enum class AleReplayPhase : std::uint8_t
{
    no_file,
    ready,
    running,
    paused,
    eof,
    faulted,
    cancelled
};

enum class AleReplayPacing : std::uint8_t
{
    realtime,
    accelerated
};

struct AleReplaySnapshot
{
    AleReplayPhase phase{};
    std::uint64_t processed_samples{};
    std::uint64_t total_samples{};
    std::uint32_t sample_rate_hz{};
    Status error{};
};

// The ALE service control owner selects the file and drives these public
// methods. The replay worker owns file reads, decoder state and publication
// after Start, until joined. It never holds the status mutex over a read or
// a sample/observation call. EOF and faults remain visible until next Start
// or file selection; Stop still joins and closes after either outcome.
class AleReplayInput final : public AleReceiveInput
{
public:
    AleReplayInput() noexcept = default;
    ~AleReplayInput() noexcept;
    AleReplayInput(const AleReplayInput&) = delete;
    AleReplayInput& operator=(const AleReplayInput&) = delete;
    AleReplayInput(AleReplayInput&&) = delete;
    AleReplayInput& operator=(AleReplayInput&&) = delete;

    [[nodiscard]] Status set_file(const std::filesystem::path& path, AleReplayPacing pacing = AleReplayPacing::realtime) noexcept;
    // A pause takes effect at the next file block boundary.
    [[nodiscard]] Status set_paused(bool paused) noexcept;
    [[nodiscard]] AleReplaySnapshot replay_snapshot() const noexcept;

    [[nodiscard]] Status decoder_status() const noexcept override { return Status::success(); }
    [[nodiscard]] Status start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept override;
    [[nodiscard]] Status stop_and_drain() noexcept override;

private:
    void run() noexcept;
    void finish(AleReplayPhase phase, Status status = Status::success()) noexcept;

    VectorFileSource mFile{};
    std::filesystem::path mPath{};
    AleReceiveDecoder mDecoder{};
    std::thread mWorker{};
    AleReplayPacing mPacing{};
    mutable std::mutex mStateMutex{};
    std::condition_variable mWake{};
    AleReplaySnapshot mSnapshot{};
    bool mStopRequested{};
};

} // namespace modem_app
