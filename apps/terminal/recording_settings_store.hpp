/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "recording_direction.hpp"
#include "terminal/status.hpp"

#include <filesystem>

namespace modem_app::terminal
{

[[nodiscard]] ModuleResult<RecordingDirection> load_recording_direction(const std::filesystem::path& path) noexcept;
[[nodiscard]] ModuleStatus save_recording_direction(const std::filesystem::path& path, RecordingDirection direction) noexcept;

} // namespace modem_app::terminal
