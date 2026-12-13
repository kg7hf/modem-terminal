/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdint>

namespace modem_app::terminal::detail
{

// A single process domain, including replacement registries and host objects.
// Zero is invalid; exhaustion never reissues an ID.
[[nodiscard]] std::uint64_t issue_identity() noexcept;

} // namespace modem_app::terminal::detail
