/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/station/station_draft.hpp"

#include "modem/common/status.hpp"

#include <filesystem>

namespace modem_app::terminal
{

// Portable station-draft persistence over the single existing native profile
// codec and atomic writer. Every call is synchronous, performs no apply,
// device, provider or waveform work, and a failed save always preserves the
// previous valid file. Results are pure values that carry no source path.

// Load a replay-safe native profile as a draft. A profile holding operational
// content (live source, channels, scan lists, bindings or selections) is
// rejected with a message directing the caller to the explicit legacy import.
[[nodiscard]] ::modem::common::Result<StationDraft> load_station_draft(const std::filesystem::path& path) noexcept;

// Validate the draft (1-63 byte nonblank control-free name, 1-15 character
// ALE individual address, optional positive declared Hz) and save it as a
// replay-only native profile with no bindings, channels or permissions.
// A draft without a declared frequency saves the unchanged v1 format.
[[nodiscard]] ::modem::common::Status save_station_draft(const std::filesystem::path& path, const StationDraft& draft) noexcept;

// Explicit legacy import: reduce any valid native profile to name and own
// address only. The declared frequency is cleared and no operational content
// (bindings, channels, scan lists, policies) can survive the reduction.
// Nothing is written; the original file is retained untouched.
[[nodiscard]] ::modem::common::Result<StationDraft> import_legacy_station_draft(const std::filesystem::path& path) noexcept;

} // namespace modem_app::terminal
