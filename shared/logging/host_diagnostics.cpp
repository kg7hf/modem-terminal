/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/logging/host_diagnostics.hpp"

#include "shared/logging/diagnostic_file_writer.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>

#include "modem/common/status.hpp"

namespace modem_app
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticDelivery;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticQueue;
using ::modem::common::DiagnosticRecord;
using ::modem::common::DiagnosticService;
using ::modem::common::DiagnosticTarget;
using ::modem::common::Status;
using ::modem::common::StatusCode;

// The collector implements the core's DiagnosticTarget: service_interface() returns
// a DiagnosticService bound to it (the host's modem_host.cpp hands that to its
// producers), and records arrive through try_emit.
struct HostDiagnostics::Implementation final : DiagnosticTarget
{
    mutable std::mutex mutex;
    DiagnosticQueue pending;
    DiagnosticQueue display;
    std::atomic<DiagnosticLevel> level{DiagnosticLevel::info};
    std::atomic<DiagnosticCategory> category{DiagnosticCategory::all};
    std::atomic<std::uint64_t> contention_drops{};
    std::uint64_t sequence{};
    HostDiagnosticSnapshot state{};
    // The file itself: the same JSON lines and rotation the logging provider writes.
    DiagnosticFileWriter file{};

    [[nodiscard]] bool enabled(DiagnosticLevel requested, DiagnosticCategory source) noexcept override
    {
        const auto threshold = level.load();
        const auto filter = category.load();
        return threshold != DiagnosticLevel::off && requested <= threshold && (filter == DiagnosticCategory::all || source == filter);
    }

    [[nodiscard]] DiagnosticDelivery try_emit(const DiagnosticRecord& record) noexcept override
    {
        std::unique_lock lock{mutex, std::try_to_lock};

        if (!lock.owns_lock())
        {
            contention_drops.fetch_add(1U);
            return DiagnosticDelivery::dropped;
        }

        if (sequence == std::numeric_limits<std::uint64_t>::max())
        {
            contention_drops.fetch_add(1U);
            return DiagnosticDelivery::dropped;
        }

        auto owned = record;
        owned.sequence = ++sequence;
        return pending.push(owned);
    }
};

HostDiagnostics::HostDiagnostics() noexcept : mImplementation{new(std::nothrow) Implementation{}} {}

HostDiagnostics::~HostDiagnostics() noexcept
{
    if (mImplementation != nullptr)
    {
        // close_file records its failure independently of modem status. No
        // modem operation can succeed or fail because optional logging did.
        const auto status = close_file();

        if (!status.is_ok())
        {
            std::fputs("M110: diagnostic file could not be closed cleanly\n", stderr);
        }

        delete mImplementation;
    }
}

DiagnosticService HostDiagnostics::service_interface() noexcept
{
    // A failed allocation leaves the target null, which is an absent service.
    return DiagnosticService{mImplementation, false};
}

Status HostDiagnostics::set_filter(DiagnosticLevel level, DiagnosticCategory category) noexcept
{
    if (mImplementation == nullptr || level > DiagnosticLevel::off || category > DiagnosticCategory::dsp)
    {
        return {StatusCode::invalid_argument, "Invalid diagnostic filter or unavailable collector"};
    }

    mImplementation->level.store(level);
    mImplementation->category.store(category);
    return Status::success();
}

Status HostDiagnostics::open_file(const char* path) noexcept
{
    if (mImplementation == nullptr)
    {
        return {StatusCode::unavailable, "Diagnostic collector allocation failed"};
    }

    auto& self = *mImplementation;

    if (path == nullptr || path[0] == '\0')
    {
        return Status::success();
    }

    const auto length = std::strlen(path);

    if (length >= self.state.path.size() || self.file.is_open())
    {
        std::scoped_lock lock{self.mutex};
        self.state.file_error = StatusCode::invalid_argument;
        return {StatusCode::invalid_argument, "Invalid diagnostic path or repeated open"};
    }

    // Only the control task opens/writes/closes. Snapshot publication is brief;
    // filesystem operations never execute while the diagnostic mutex is held.
    const auto status = self.file.open_replace(path);
    std::scoped_lock lock{self.mutex};
    std::memcpy(self.state.path.data(), path, length + 1U);
    self.state.file_enabled = self.file.is_open();
    self.state.file_error = status.code;
    return status;
}

Status HostDiagnostics::service_file() noexcept
{
    if (mImplementation == nullptr)
    {
        return {StatusCode::unavailable, "Diagnostic collector allocation failed"};
    }

    auto& self = *mImplementation;

    for (std::size_t i = 0U; i < DiagnosticQueue::capacity; ++i)
    {
        DiagnosticRecord record{};
        {
            std::scoped_lock lock{self.mutex};
            const auto next = self.pending.pop();

            if (!next)
            {
                return Status::success();
            }

            record = next.value();
            const auto delivery = self.display.push(record);

            if (delivery == DiagnosticDelivery::invalid)
            {
                return {StatusCode::internal_error, "Invalid accepted diagnostic"};
            }

            // Display saturation is counted by its independent queue. File
            // recording continues even if the UI is paused or not consuming.
        }
        const auto status = self.file.write(record);

        if (!status.is_ok())
        {
            const auto closed = self.file.close();
            std::scoped_lock lock{self.mutex};
            self.state.file_enabled = false;
            self.state.file_error = status.code;

            if (!closed.is_ok())
            {
                self.state.file_error = closed.code;
            }

            return status;
        }

        std::scoped_lock lock{self.mutex};

        if (self.file.is_open())
        {
            ++self.state.written;
        }
    }

    return Status::success();
}

Status HostDiagnostics::close_file() noexcept
{
    if (mImplementation == nullptr)
    {
        return Status::success();
    }

    auto& self = *mImplementation;
    const auto status = self.file.close();
    std::scoped_lock lock{self.mutex};
    self.state.file_enabled = false;

    if (!status.is_ok())
    {
        self.state.file_error = status.code;
    }

    return status;
}

std::size_t HostDiagnostics::drain(std::span<DiagnosticRecord> out) noexcept
{
    if (mImplementation == nullptr)
    {
        return 0U;
    }

    std::scoped_lock lock{mImplementation->mutex};
    std::size_t count = 0U;

    for (auto& record : out)
    {
        const auto next = mImplementation->display.pop();

        if (!next)
        {
            break;
        }

        record = next.value();
        ++count;
    }

    return count;
}

HostDiagnosticSnapshot HostDiagnostics::snapshot() const noexcept
{
    if (mImplementation == nullptr)
    {
        HostDiagnosticSnapshot missing{};
        missing.file_error = StatusCode::unavailable;
        return missing;
    }

    const auto& self = *mImplementation;
    std::scoped_lock lock{self.mutex};
    auto result = self.state;
    result.level = self.level.load();
    result.category = self.category.load();
    result.dropped = self.pending.dropped() + self.contention_drops.load();
    result.display_dropped = self.display.dropped();
    return result;
}

} // namespace modem_app
