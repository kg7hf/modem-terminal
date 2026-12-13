/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "logging_panel_contract.hpp"

#include "modem/common/status.hpp"

#include <filesystem>

namespace modem_app::terminal
{

// Persistent Logging preferences over the existing atomic text writer, in the
// radio/audio settings-store style: portable, synchronous, no Qt, no sink.
//
// WHAT PERSISTS: severity, category and the LAST FILE DESTINATION only.
// file_enabled is SESSION state and always LOADS FALSE - a recorded log path
// must never be reopened or overwritten automatically at startup; the
// operator re-arms the file each session with the remembered destination.

// A missing file answers the defaulted draft; an inaccessible, malformed,
// wrong-version or out-of-range-enum file answers the exact error, and a load
// never rewrites anything.
[[nodiscard]] ::modem::common::Result<LoggingSettingsDraft> load_logging_settings(const std::filesystem::path& path) noexcept;

// Validates, creates a configured parent, and replaces the file atomically so
// any failure keeps the previous valid file. An empty path is a valid no-op.
// The draft's file_enabled is deliberately NOT persisted (see above); the
// destination path is stored verbatim as UTF-8 on its own line, spaces and
// all, with no truncation.
[[nodiscard]] ::modem::common::Status save_logging_settings(const std::filesystem::path& path, const LoggingSettingsDraft& value) noexcept;

} // namespace modem_app::terminal
