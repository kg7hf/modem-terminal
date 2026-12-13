/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "recording_io.hpp"
#include "terminal/module.hpp"
#include "wav_format.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace modem_modules
{

// The ST07B Recording provider: one active Audio subscription written to a
// new WAV file with the raw samples, rate, valid bits and channels preserved
// exactly. Configure is inert and rejects unsupported representations before
// anything exists; Start exclusively creates the file; submit copies a whole
// contiguous raw block into the bounded writer queue or returns busy
// accepting none of it; the queue's own worker does every byte of file I/O -
// never the capture path; lifecycle Stop closes admission, drains the
// accepted prefix and finalizes the header with the truthful committed
// count. No conversion, no resampling, no device access, no second capture.
class RecordingModule : public modem_app::terminal::Module, public modem_app::terminal::Recording
{
public:
    explicit RecordingModule(RecordingIo& io) noexcept;
    RecordingModule(const RecordingModule&) = delete;
    RecordingModule& operator=(const RecordingModule&) = delete;
    virtual ~RecordingModule() noexcept;

    // Module
    [[nodiscard]] modem_app::terminal::RoleViews roles() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleDiagnostic diagnostic() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus start() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus request_stop() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus drain() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus Release() noexcept override;

    // Recording
    [[nodiscard]] modem_app::terminal::ModuleStatus configure(std::string_view absolute_utf8_path, modem_app::terminal::AudioSourceStamp source,
                                                              const modem_app::terminal::AudioFormat& format) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus submit(const modem_app::terminal::AudioBlockInfo& block, std::span<const std::byte> bytes) noexcept override;
    [[nodiscard]] modem_app::terminal::RecordingProgress progress() const noexcept override;

private:
    static constexpr std::size_t queue_entries = 64U;
    static constexpr std::size_t queue_bytes = 8U * modem_app::terminal::audio_block_max_bytes;

    struct QueueEntry
    {
        std::uint32_t frames{};
        std::uint32_t bytes{};
    };

    void note_diagnostic(const ::modem::common::Status& status) noexcept;
    void writer_worker() noexcept;
    [[nodiscard]] modem_app::terminal::ModuleStatus finalize_file() noexcept;

    RecordingIo& mIo;
    // The worker writes the diagnostic while the host reads it: the snapshot
    // copy is the only thing inside this short boundary, never file I/O.
    mutable std::mutex mDiagnosticMutex;
    modem_app::terminal::ModuleDiagnostic mDiagnostic{};
    std::array<char, modem_app::terminal::file_audio_path_max_bytes + 1U> mPath{};
    modem_app::terminal::AudioSourceStamp mStamp{};
    modem_app::terminal::AudioFormat mFormat{};
    wav::HeaderLayout mHeader{};
    bool mConfigured{};
    bool mStarted{};
    bool mStopRequested{};
    bool mDrained{};
    bool mWorkerRetired{};
    bool mWorkerSpawned{};
    bool mFinalized{};
    bool mPadWritten{};
    // Set by the worker as its very last act: drain never joins - and never
    // blocks the host - before this says the worker is quiescent.
    std::atomic<bool> mWorkerQuiesced{};

    // EVERY finalize attempt - including the retry after a worker fault or a
    // failed worker finalize - runs on its own worker: drain answers busy
    // while an attempt is in flight and only surfaces its result, so a
    // failing disk can never stall the host through drain's error paths.
    enum class FinalizeState : std::uint8_t
    {
        idle,
        running,
        done
    };

    std::atomic<FinalizeState> mFinalizeState{FinalizeState::idle};
    modem_app::terminal::ModuleStatus mFinalizeOutcome{modem_app::terminal::ModuleStatus::ok};
    std::thread mFinalizeWorker{};
    std::optional<std::uint64_t> mNextFrame{};
    std::uint64_t mAcceptedFrames{};

    // Bounded writer queue, owned by the worker thread; submit only copies.
    std::mutex mQueueMutex;
    std::condition_variable mQueueSignal;
    std::array<QueueEntry, queue_entries> mEntries{};
    std::size_t mEntryHead{};
    std::size_t mEntryCount{};
    std::unique_ptr<std::byte[]> mBytes{};
    std::size_t mByteHead{};
    std::size_t mByteCount{};
    bool mWorkerExit{};
    std::thread mWorker{};

    std::atomic<std::uint64_t> mCommittedFrames{};
    std::atomic<modem_app::terminal::ModuleStatus> mFault{modem_app::terminal::ModuleStatus::ok};
};

} // namespace modem_modules
