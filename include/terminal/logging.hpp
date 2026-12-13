/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace modem_app::terminal
{

// The module contract carries no core types, so the logging role has its own
// record. Its levels, categories and fields match the core's DiagnosticRecord
// value for value, so a host copies one into the other field by field.
enum class LogLevel : std::uint8_t
{
    error,
    warning,
    info,
    debug,
    trace,
    off
};

enum class LogCategory : std::uint8_t
{
    all,
    host,
    session,
    audio,
    dte,
    module,
    dsp
};

struct LogRecord
{
    // Assigned by the provider when it accepts the record.
    std::uint64_t sequence{};
    std::uint64_t control_time_us{};
    std::uint64_t sample_position{};
    std::uint64_t session{};
    std::uint64_t request{};
    std::uint32_t message_id{};
    LogLevel level{LogLevel::info};
    LogCategory category{LogCategory::host};
    bool sample_position_valid{};
    std::array<char, 96U> message{};
};

// Where the optional local log file stands. Every file operation runs on the
// provider's own worker, so the state changes after the call that asked for it.
enum class LoggingFileState : std::uint8_t
{
    // No file: the default until the operator enables one.
    disabled,
    // set_file was accepted; the worker has not opened the file yet.
    opening,
    // The worker writes each record handed to the file as one JSON line.
    writing,
    // Disable or Stop was accepted; the worker writes what the file already
    // holds, then closes it.
    closing,
    // Open, write, rotate or close failed. The fault stays until a later
    // set_file opens a file; records keep reaching the display meanwhile.
    failed
};

// Every count only grows, and the last snapshot before Release keeps them all.
struct LoggingSnapshot
{
    LogLevel level{LogLevel::info};
    LogCategory category{LogCategory::all};
    // Records accepted: each has a sequence number and was offered to the
    // display queue (and to the file queue while a file was requested).
    std::uint64_t accepted{};
    // Records refused at submit because another call held the admission lock
    // at that instant. They reached neither the display nor the file.
    std::uint64_t contention_dropped{};
    // Accepted records the display queue could not hold because nobody
    // drained it. They may still be in the file.
    std::uint64_t display_dropped{};
    // Accepted records a requested file never received: its queue was full,
    // it was still opening and full, it failed, or it closed before writing
    // them. Never counted when no file was requested.
    std::uint64_t file_dropped{};
    // Records the worker wrote to the file.
    std::uint64_t written{};
    LoggingFileState file{LoggingFileState::disabled};
    // The first file fault since the last successful open, ok when none.
    ModuleStatus file_fault{ModuleStatus::ok};
    std::array<char, 256U> path{};
    // False before Start and once Stop was requested: submit refuses then.
    bool admitting{};
};

// The structured logging role. The host hands it COPIED diagnostic records:
// ALE events and every other producer alike, never raw samples. No call waits
// on the disk: submit only copies into two bounded queues, one for the display
// and one for the file, and the provider's worker does all file I/O. A slow or
// failing disk stalls only that worker and the file queue; the display keeps
// receiving every accepted record.
class Logging
{
public:
    // Immediate. Refuses an unknown level or category and keeps the current one.
    [[nodiscard]] virtual ModuleStatus set_filter(LogLevel level, LogCategory category) noexcept = 0;
    // Copies the record and never waits.
    // ok: accepted, and the provider assigns its sequence. A record the
    //     filter excludes is also ok and is simply not kept.
    // busy: refused by contention and counted in contention_dropped.
    // invalid: an unknown level or category.
    // unavailable: before Start or after Stop.
    [[nodiscard]] virtual ModuleStatus submit(const LogRecord& record) noexcept = 0;
    // Copies out what the display queue holds, oldest first; never waits on the file.
    [[nodiscard]] virtual std::size_t drain_display(std::span<LogRecord> out) noexcept = 0;
    // A non-empty absolute UTF-8 path asks for a NEW log file: the worker
    // refuses a path, or a "<path>.1" rotation backup, that already exists, so
    // an existing file is never truncated or replaced. An empty path closes the
    // file. Returns at once; the snapshot reports the outcome. busy while an
    // earlier file request is still pending; invalid for a relative path or one
    // of 256 bytes or more.
    [[nodiscard]] virtual ModuleStatus set_file(std::string_view absolute_utf8_path) noexcept = 0;
    [[nodiscard]] virtual LoggingSnapshot snapshot() const noexcept = 0;

protected:
    ~Logging() = default;
};

} // namespace modem_app::terminal
