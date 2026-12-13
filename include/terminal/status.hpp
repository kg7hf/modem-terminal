/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdint>
#include <expected>

namespace modem_app::terminal
{

enum class ModuleStatus : std::uint8_t
{
    ok,
    invalid,
    unsupported,
    busy,
    stale,
    unavailable,
    incompatible,
    failed,
    empty
};

template <typename T> using ModuleResult = std::expected<T, ModuleStatus>;

} // namespace modem_app::terminal
