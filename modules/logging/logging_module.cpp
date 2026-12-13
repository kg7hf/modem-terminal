/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "logging_module.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <tuple>

namespace modem_modules
{
namespace
{

namespace terminal = modem_app::terminal;
using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticDelivery;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticRecord;
using terminal::LogCategory;
using terminal::LogLevel;
using terminal::LogRecord;
using ::modem::common::Status;
using ::modem::common::StatusCode;
using terminal::LoggingFileState;
using terminal::ModuleStatus;

// The worker also wakes on its own, so a missed notification costs at most this.
constexpr auto worker_interval = std::chrono::milliseconds{50};
constexpr std::size_t maximum_path_bytes = 255U;

[[nodiscard]] ModuleStatus map_status(const Status& status) noexcept
{
    switch (status.code)
    {
    case StatusCode::ok:
        return ModuleStatus::ok;
    case StatusCode::invalid_argument:
    case StatusCode::invalid_configuration:
        return ModuleStatus::invalid;
    case StatusCode::unavailable:
        return ModuleStatus::unavailable;
    case StatusCode::busy:
        return ModuleStatus::busy;
    default:
        return ModuleStatus::failed;
    }
}

// The role's own record is the core's, value for value; the queues and the
// shared writer keep the core form, and the host never sees it.
static_assert(static_cast<unsigned>(LogLevel::error) == static_cast<unsigned>(DiagnosticLevel::error));
static_assert(static_cast<unsigned>(LogLevel::off) == static_cast<unsigned>(DiagnosticLevel::off));
static_assert(static_cast<unsigned>(LogLevel::trace) == static_cast<unsigned>(DiagnosticLevel::trace));
static_assert(static_cast<unsigned>(LogCategory::all) == static_cast<unsigned>(DiagnosticCategory::all));
static_assert(static_cast<unsigned>(LogCategory::session) == static_cast<unsigned>(DiagnosticCategory::session));
static_assert(static_cast<unsigned>(LogCategory::dsp) == static_cast<unsigned>(DiagnosticCategory::dsp));
static_assert(std::tuple_size_v<decltype(LogRecord::message)> == std::tuple_size_v<decltype(DiagnosticRecord::message)>);

[[nodiscard]] constexpr bool valid_level(LogLevel level) noexcept
{
    return level <= LogLevel::off;
}

[[nodiscard]] constexpr bool valid_category(LogCategory category) noexcept
{
    return category <= LogCategory::dsp;
}

[[nodiscard]] DiagnosticRecord to_core(const LogRecord& record) noexcept
{
    DiagnosticRecord out{};
    out.sequence = record.sequence;
    out.control_time_us = record.control_time_us;
    out.sample_position = record.sample_position;
    out.session = record.session;
    out.request = record.request;
    out.message_id = record.message_id;
    out.level = static_cast<DiagnosticLevel>(record.level);
    out.category = static_cast<DiagnosticCategory>(record.category);
    out.sample_position_valid = record.sample_position_valid;
    out.message = record.message;
    return out;
}

[[nodiscard]] LogRecord to_role(const DiagnosticRecord& record) noexcept
{
    LogRecord out{};
    out.sequence = record.sequence;
    out.control_time_us = record.control_time_us;
    out.sample_position = record.sample_position;
    out.session = record.session;
    out.request = record.request;
    out.message_id = record.message_id;
    out.level = static_cast<LogLevel>(record.level);
    out.category = static_cast<LogCategory>(record.category);
    out.sample_position_valid = record.sample_position_valid;
    out.message = record.message;
    return out;
}

// An absolute path: a drive or UNC root on Windows, a leading slash elsewhere.
[[nodiscard]] bool absolute_path(std::string_view path) noexcept
{
#if defined(_WIN32)
    const auto separator = [](char value) noexcept { return value == '\\' || value == '/'; };
    const bool drive = path.size() >= 3U && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':' && separator(path[2]);
    const bool unc = path.size() >= 3U && separator(path[0]) && separator(path[1]);
    return drive || unc;
#else
    return !path.empty() && path[0] == '/';
#endif
}

} // namespace

LoggingModule::LoggingModule(LogFileSink& sink) noexcept : mSink{sink} {}

LoggingModule::~LoggingModule() noexcept
{
    // Release deletes only a drained instance whose worker was joined. Any
    // other path still stops the worker before the members go.
    if (mWorker.joinable())
    {
        {
            const std::lock_guard lock{mMutex};
            mStopRequested = true;
        }
        mAdmitting.store(false);
        mWake.notify_all();
        mWorker.join();
    }
}

terminal::RoleViews LoggingModule::roles() noexcept
{
    terminal::RoleViews views{};
    views.logging = this;
    return views;
}

terminal::ModuleDiagnostic LoggingModule::diagnostic() const noexcept
{
    const std::lock_guard lock{mMutex};
    return mDiagnostic;
}

ModuleStatus LoggingModule::start() noexcept
{
    const std::lock_guard lock{mMutex};
    if (mStarted || mStopRequested || mDrained)
    {
        return ModuleStatus::invalid;
    }
    // Start only launches the worker; no file exists until the operator asks.
    mStarted = true;
    mWorker = std::thread{[this] { run(); }};
    mAdmitting.store(true);
    return ModuleStatus::ok;
}

ModuleStatus LoggingModule::request_stop() noexcept
{
    mAdmitting.store(false);
    {
        const std::lock_guard lock{mMutex};
        mStopRequested = true;
        if (!mStarted)
        {
            mWorkerQuiesced.store(true);
        }
        else if (mFileOpen || mFileState == LoggingFileState::opening)
        {
            mFileState = LoggingFileState::closing;
        }
    }
    mWake.notify_all();
    return ModuleStatus::ok;
}

ModuleStatus LoggingModule::drain() noexcept
{
    {
        const std::lock_guard lock{mMutex};
        if (!mStopRequested)
        {
            return ModuleStatus::invalid;
        }
        if (mDrained)
        {
            return ModuleStatus::ok;
        }
    }
    // Never waits on the disk: while the worker still writes, flushes or
    // closes, the answer is a prompt busy. A file fault, including a failed
    // close that already gave up its handle, is reported in the snapshot and
    // does not hold the provider.
    if (!mWorkerQuiesced.load())
    {
        return ModuleStatus::busy;
    }
    if (mWorker.joinable())
    {
        mWorker.join();
    }
    const std::lock_guard lock{mMutex};
    mDrained = true;
    return ModuleStatus::ok;
}

ModuleStatus LoggingModule::Release() noexcept
{
    {
        const std::lock_guard lock{mMutex};
        if (!mDrained)
        {
            return ModuleStatus::busy;
        }
    }
    delete this;
    return ModuleStatus::ok;
}

ModuleStatus LoggingModule::set_filter(LogLevel level, LogCategory category) noexcept
{
    if (!valid_level(level) || !valid_category(category))
    {
        return ModuleStatus::invalid;
    }
    mLevel.store(level);
    mCategory.store(category);
    return ModuleStatus::ok;
}

ModuleStatus LoggingModule::submit(const LogRecord& record) noexcept
{
    if (!mAdmitting.load())
    {
        return ModuleStatus::unavailable;
    }
    if (record.level >= LogLevel::off || record.category == LogCategory::all || !valid_category(record.category))
    {
        return ModuleStatus::invalid;
    }
    const auto threshold = mLevel.load();
    const auto filter = mCategory.load();
    if (threshold == LogLevel::off || record.level > threshold || (filter != LogCategory::all && record.category != filter))
    {
        return ModuleStatus::ok; // Excluded by the filter: not kept, not a loss.
    }

    std::unique_lock lock{mMutex, std::try_to_lock};
    if (!lock.owns_lock())
    {
        mContentionDropped.fetch_add(1U);
        return ModuleStatus::busy;
    }
    auto owned = to_core(record);
    owned.sequence = ++mSequence;
    ++mAccepted;
    // The display copy never waits for the file; its queue counts its own overflow.
    static_cast<void>(mDisplay.push(owned));
    const bool file_wanted = mFileState == LoggingFileState::opening || mFileState == LoggingFileState::writing;
    bool wake = false;
    if (file_wanted)
    {
        if (mFileQueue.push(owned) == DiagnosticDelivery::accepted)
        {
            ++mFileQueued;
            wake = true;
        }
        else
        {
            ++mFileDropped;
        }
    }
    else if (mFileState == LoggingFileState::failed || (mFileState == LoggingFileState::closing && mRequest && mRequest->open))
    {
        // The operator asked for a file that is not taking records: it failed,
        // or one file is closing so the next can open.
        ++mFileDropped;
    }
    lock.unlock();
    if (wake)
    {
        mWake.notify_one();
    }
    return ModuleStatus::ok;
}

std::size_t LoggingModule::drain_display(std::span<LogRecord> out) noexcept
{
    const std::lock_guard lock{mMutex};
    std::size_t count = 0U;
    for (auto& record : out)
    {
        auto next = mDisplay.pop();
        if (!next)
        {
            break;
        }
        record = to_role(next.value());
        ++count;
    }
    return count;
}

ModuleStatus LoggingModule::set_file(std::string_view absolute_utf8_path) noexcept
{
    FileRequest request{};
    if (!absolute_utf8_path.empty())
    {
        if (absolute_utf8_path.size() > maximum_path_bytes || absolute_utf8_path.find('\0') != std::string_view::npos || !absolute_path(absolute_utf8_path))
        {
            return ModuleStatus::invalid;
        }
        std::ranges::copy(absolute_utf8_path, request.path.begin());
        request.open = true;
    }
    {
        const std::lock_guard lock{mMutex};
        if (!mStarted || mStopRequested)
        {
            return ModuleStatus::unavailable;
        }
        if (mRequest)
        {
            return ModuleStatus::busy;
        }
        mRequest = request;
        if (request.open)
        {
            // With no file open, records are kept for the new one while it
            // opens. Switching from an open file closes its admission now, so
            // it flushes a finite queue and closes before the next one opens.
            mFileState = mFileOpen ? LoggingFileState::closing : LoggingFileState::opening;
        }
        else if (mFileOpen || mFileState == LoggingFileState::opening)
        {
            mFileState = LoggingFileState::closing;
        }
    }
    mWake.notify_all();
    return ModuleStatus::ok;
}

terminal::LoggingSnapshot LoggingModule::snapshot() const noexcept
{
    terminal::LoggingSnapshot out{};
    out.level = mLevel.load();
    out.category = mCategory.load();
    out.contention_dropped = mContentionDropped.load();
    out.admitting = mAdmitting.load();
    const std::lock_guard lock{mMutex};
    out.accepted = mAccepted;
    out.display_dropped = mDisplay.dropped();
    out.file_dropped = mFileDropped;
    out.written = mWritten;
    out.file = mFileState;
    out.file_fault = mFileFault;
    out.path = mPath;
    return out;
}

void LoggingModule::fail_file_locked(const Status& status) noexcept
{
    // The first fault since the last successful open is the one kept.
    if (mFileFault == ModuleStatus::ok)
    {
        mFileFault = map_status(status);
        if (mFileFault == ModuleStatus::ok)
        {
            mFileFault = ModuleStatus::failed;
        }
        mDiagnostic = {};
        static_cast<void>(std::snprintf(mDiagnostic.text.data(), mDiagnostic.text.size(), "%s", status.message == nullptr ? "" : status.message));
    }
    mFileState = LoggingFileState::failed;
    discard_file_queue_locked();
}

void LoggingModule::discard_file_queue_locked() noexcept
{
    while (mFileQueue.pop())
    {
        ++mFileDropped;
    }
    mFileQueued = 0U;
}

bool LoggingModule::flush_file_queue(std::unique_lock<std::mutex>& lock) noexcept
{
    for (;;)
    {
        auto next = mFileQueue.pop();
        if (!next)
        {
            return true;
        }
        --mFileQueued;
        const auto record = next.value();
        lock.unlock();
        const auto written = mSink.write(record);
        lock.lock();
        if (!written.is_ok())
        {
            ++mFileDropped; // The record being written did not reach the file.
            mFileOpen = false;
            fail_file_locked(written);
            // The handle is given up outside the lock, so a slow close delays
            // neither the display, the snapshot nor Stop.
            lock.unlock();
            static_cast<void>(mSink.close());
            lock.lock();
            return false;
        }
        ++mWritten;
    }
}

void LoggingModule::close_file(std::unique_lock<std::mutex>& lock) noexcept
{
    if (!mFileOpen)
    {
        discard_file_queue_locked();
        if (mFileState != LoggingFileState::failed)
        {
            mFileState = LoggingFileState::disabled;
        }
        return;
    }
    if (!flush_file_queue(lock))
    {
        return;
    }
    mFileOpen = false;
    lock.unlock();
    const auto closed = mSink.close();
    lock.lock();
    if (!closed.is_ok())
    {
        // The handle is already gone; only the fault remains to report.
        fail_file_locked(closed);
        return;
    }
    mFileState = LoggingFileState::disabled;
}

void LoggingModule::open_file(std::unique_lock<std::mutex>& lock, const FileRequest& request) noexcept
{
    mPath = request.path;
    mFileState = LoggingFileState::opening;
    lock.unlock();
    const auto opened = mSink.open_new(request.path.data());
    lock.lock();
    if (!opened.is_ok())
    {
        fail_file_locked(opened);
        return;
    }
    mFileOpen = true;
    // A file that opens clears the earlier fault and its text together.
    mFileFault = ModuleStatus::ok;
    mDiagnostic = {};
    // A Stop or another request that arrived while opening is handled next.
    if (mFileState == LoggingFileState::opening)
    {
        mFileState = LoggingFileState::writing;
    }
}

void LoggingModule::run() noexcept
{
    std::unique_lock lock{mMutex};
    for (;;)
    {
        mWake.wait_for(lock, worker_interval, [this] { return mStopRequested || mRequest.has_value() || (mFileOpen && mFileQueued != 0U); });

        if (mRequest)
        {
            const auto request = *mRequest;
            // An open file first writes what it holds, then closes, even when
            // the next request opens another file. With no file open yet, the
            // records accepted while the first one opens are kept for it.
            if (mFileOpen || !request.open)
            {
                close_file(lock);
            }
            if (request.open && !mStopRequested)
            {
                open_file(lock, request);
            }
            else if (!request.open)
            {
                // The operator turned the file off: no longer a loss, though
                // any fault stays in the snapshot until a file opens.
                mFileState = LoggingFileState::disabled;
            }
            mRequest.reset();
            continue;
        }

        if (mFileOpen && mFileQueued != 0U && mFileState == LoggingFileState::writing)
        {
            static_cast<void>(flush_file_queue(lock));
            continue;
        }

        if (mStopRequested)
        {
            close_file(lock);
            mWorkerQuiesced.store(true);
            return;
        }
    }
}

} // namespace modem_modules
