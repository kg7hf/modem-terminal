/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/diagnostics.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// The Logging view contract: ordinary owned values copied from the host, no
// provider pointer and nothing of the DLL backend's ABI. The snapshot's rows
// are the host's bounded window; a view renders them and accumulates nothing.

// The fixed log-file policy the Settings page states: one cap, one backup.
inline constexpr std::uint64_t logging_file_cap_bytes = 64ULL * 1024U * 1024U;
inline constexpr std::size_t logging_file_backups = 1U;

struct LoggingSettingsDraft
{
    ::modem::common::DiagnosticLevel level{::modem::common::DiagnosticLevel::info};
    ::modem::common::DiagnosticCategory category{::modem::common::DiagnosticCategory::all};
    bool file_enabled{false};
    std::filesystem::path path{};
    friend bool operator==(const LoggingSettingsDraft&, const LoggingSettingsDraft&) = default;
};

struct LoggingPanelSnapshot
{
    std::uint64_t revision{};
    LoggingSettingsDraft settings{};
    std::vector<::modem::common::DiagnosticRecord> records{};
    std::uint64_t contention_dropped{};
    std::uint64_t file_dropped{};
    std::uint64_t display_dropped{};
    std::uint64_t written{};
    bool file_active{};
    bool starting{};
    bool stopping{};
    std::string status{};
    std::string error{};
    bool can_apply{};
    std::string apply_reason{};
};

} // namespace modem_app::terminal
