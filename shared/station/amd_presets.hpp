/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// Editable AMD message presets: named texts the operator keeps for the
// existing Call-with-message composer. Pure persistence and validation —
// nothing here sends, starts a call or touches TX authority, and selecting
// a preset elsewhere only fills the composer draft.
struct AmdPreset
{
    std::string name;
    std::string text;
    friend bool operator==(const AmdPreset&, const AmdPreset&) = default;
};
using AmdPresets = std::vector<AmdPreset>;

// An application limit for the editor and store, not a standard's number.
inline constexpr std::size_t amd_preset_capacity = 32U;
inline constexpr std::size_t amd_preset_name_bytes = 63U;

// Names are unique, non-blank, at most 63 UTF-8 bytes with no control
// characters. Texts are 1..90 characters accepted by the exact core
// validator (::modem::m141::ale_amd_text_valid) with no silent case
// conversion or truncation anywhere. One validation, one reason: the UI
// and the host both show this Status rather than duplicating the rules.
[[nodiscard]] ::modem::common::Status validate_amd_presets(std::span<const AmdPreset> presets) noexcept;

// A missing file or an empty path is an empty list, not an error. A
// malformed or oversized file is an error and is preserved untouched —
// loading never rewrites anything.
[[nodiscard]] ::modem::common::Result<AmdPresets> load_amd_presets(const std::filesystem::path& path) noexcept;

// Validates first and writes through the existing atomic text writer, so a
// refused draft or a failed write always leaves the previous file intact.
// An empty path stores nowhere and reports success, like the audio store.
[[nodiscard]] ::modem::common::Status save_amd_presets(const std::filesystem::path& path, std::span<const AmdPreset> presets) noexcept;

} // namespace modem_app::terminal
