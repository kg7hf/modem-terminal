/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/module.hpp"
#include "terminal/station_host.hpp"

#include <string_view>

namespace modem_test
{

// "local" or "remote" selects which detach behaviour the stand-in station
// provider shows; anything else returns null. "local-host" is a local station
// the host drives: it needs the services, offers the owner step, and finishes
// its detach only after the host has stepped it twice. The caller owns the root and
// releases it through Module::Release.
[[nodiscard]] modem_app::terminal::Module* make_station_fixture(std::string_view location, const modem_app::terminal::LocalStationServices* services = nullptr) noexcept;

} // namespace modem_test
