/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include <span>
#include <string>
#include <vector>

namespace modem_app
{

// OS inventory only: never opens a port, changes control lines, or filters by
// radio protocol. Presence does not imply that a port is free or is a radio.
[[nodiscard]] modem::common::Result<std::vector<std::string>> discover_serial_ports() noexcept;

namespace serial_discovery_detail
{
// Decode the bounded Windows DOS-name MULTI_SZ; also used by portable tests.
[[nodiscard]] modem::common::Result<std::vector<std::string>> ports_from_dos_names(std::span<const wchar_t> names) noexcept;
}

} // namespace modem_app
