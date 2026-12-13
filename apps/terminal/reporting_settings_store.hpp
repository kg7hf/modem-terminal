/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "reporting_panel_contract.hpp"

#include "modem/common/status.hpp"

#include <filesystem>

namespace modem_app::terminal
{

// Persistent Reporting preferences over the existing atomic text writer:
// reporter, marker and the explicit automatic-send preference. Version 1 loads
// with automatic sending off; version 2 preserves the choice. This codec has
// no network effects; the worker admits only future eligible live soundings.
//
// The fields are wire identity, so the rules are strict and nothing is
// normalized, truncated or guessed: the reporter may be EMPTY (the
// unconfigured default) or 1-15 characters of A-Z, 0-9 and '/'; the marker
// is printable ASCII up to 15 characters; together they stay within the
// 30-character wire budget; CR, LF and NUL never pass. Automatic sending
// requires a configured reporter rather than the empty default.

// A missing or empty path answers the defaulted draft; an inaccessible,
// malformed, truncated, oversized or rule-breaking file answers the exact
// error, and a load never rewrites anything.
[[nodiscard]] ::modem::common::Result<ReportingSettingsDraft> load_reporting_settings(const std::filesystem::path& path) noexcept;

// Validates first, creates a configured parent, and replaces the file
// atomically so any failure keeps the previous valid file. An empty path is
// a valid no-op for a valid draft.
[[nodiscard]] ::modem::common::Status save_reporting_settings(const std::filesystem::path& path, const ReportingSettingsDraft& value) noexcept;

} // namespace modem_app::terminal
