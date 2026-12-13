/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/logging.hpp"
#include "terminal/module.hpp"

#include "modem/common/diagnostics.hpp"
#include "modem/common/status.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

namespace modem_modules
{

// The file the worker writes. The production library writes through the shared
// DiagnosticFileWriter; tests supply a sink that can stall or fail on demand.
// Only the worker calls it, never while holding the admission lock.
class LogFileSink
{
public:
    [[nodiscard]] virtual ::modem::common::Status open_new(const char* absolute_utf8_path) noexcept = 0;
    [[nodiscard]] virtual ::modem::common::Status write(const ::modem::common::DiagnosticRecord& record) noexcept = 0;
    // Gives up the handle whatever the outcome; a failure is reported, not retried.
    [[nodiscard]] virtual ::modem::common::Status close() noexcept = 0;

protected:
    ~LogFileSink() = default;
};

// The ST09B logging provider. Host calls only copy: submit takes the admission
// lock with try_lock and never waits, and puts each accepted record in the
// display queue and, while a file is requested, the file queue. The worker owns
// every file operation and takes the lock only to move records and state, so a
// stalled or failing disk delays nothing but the file queue.
//
// The concrete library supplies the sink and keeps it alive past this object
// (the composition puts it in a base constructed first).
class LoggingModule : public modem_app::terminal::Module, public modem_app::terminal::Logging
{
public:
    explicit LoggingModule(LogFileSink& sink) noexcept;
    LoggingModule(const LoggingModule&) = delete;
    LoggingModule& operator=(const LoggingModule&) = delete;
    virtual ~LoggingModule() noexcept;

    [[nodiscard]] modem_app::terminal::RoleViews roles() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleDiagnostic diagnostic() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus start() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus request_stop() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus drain() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus Release() noexcept override;

    [[nodiscard]] modem_app::terminal::ModuleStatus set_filter(modem_app::terminal::LogLevel level, modem_app::terminal::LogCategory category) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus submit(const modem_app::terminal::LogRecord& record) noexcept override;
    [[nodiscard]] std::size_t drain_display(std::span<modem_app::terminal::LogRecord> out) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus set_file(std::string_view absolute_utf8_path) noexcept override;
    [[nodiscard]] modem_app::terminal::LoggingSnapshot snapshot() const noexcept override;

private:
    // A queued file request: a path to open, or empty to close.
    struct FileRequest
    {
        std::array<char, 256U> path{};
        bool open{};
    };

    void run() noexcept;
    // Writes what the file queue holds; returns false after a latched failure.
    [[nodiscard]] bool flush_file_queue(std::unique_lock<std::mutex>& lock) noexcept;
    void close_file(std::unique_lock<std::mutex>& lock) noexcept;
    void open_file(std::unique_lock<std::mutex>& lock, const FileRequest& request) noexcept;
    // Called with mMutex held.
    void fail_file_locked(const ::modem::common::Status& status) noexcept;
    void discard_file_queue_locked() noexcept;

    LogFileSink& mSink;
    std::atomic<modem_app::terminal::LogLevel> mLevel{modem_app::terminal::LogLevel::info};
    std::atomic<modem_app::terminal::LogCategory> mCategory{modem_app::terminal::LogCategory::all};
    std::atomic<bool> mAdmitting{};
    std::atomic<std::uint64_t> mContentionDropped{};
    // Set by the worker as its last act: drain joins only after this.
    std::atomic<bool> mWorkerQuiesced{};

    mutable std::mutex mMutex;
    std::condition_variable mWake;
    std::thread mWorker{};

    // Guarded by mMutex.
    ::modem::common::DiagnosticQueue mDisplay{};
    ::modem::common::DiagnosticQueue mFileQueue{};
    std::uint64_t mSequence{};
    std::uint64_t mAccepted{};
    std::uint64_t mFileDropped{};
    std::uint64_t mWritten{};
    std::size_t mFileQueued{};
    modem_app::terminal::LoggingFileState mFileState{modem_app::terminal::LoggingFileState::disabled};
    modem_app::terminal::ModuleStatus mFileFault{modem_app::terminal::ModuleStatus::ok};
    std::array<char, 256U> mPath{};
    std::optional<FileRequest> mRequest{};
    bool mFileOpen{};
    bool mStarted{};
    bool mStopRequested{};
    bool mDrained{};
    modem_app::terminal::ModuleDiagnostic mDiagnostic{};
};

} // namespace modem_modules
