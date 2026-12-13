/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "radio_panel_contract.hpp"

#include <filesystem>

namespace modem_app::terminal
{

// The operator's saved radio setup: which radio, on which port, at which
// speed and optional tuner policy. Loading or saving never opens a
// port and never stores connection, read-back, transmit or scan state; the port opens
// only when the operator connects.

// True only for a setup the current radio provider actually applies: the
// Icom IC-9100 over CI-V on a 1 to 31 byte port name, address 7Ch (or the
// radio's default), 9600 or 19200 baud, 8N1, no flow control and CAT keying,
// with optional tuner use and unsupported options
// left empty or off. The host's Apply and load both use this, so an unsupported setting is never kept as if
// it were in effect.
[[nodiscard]] bool valid_radio_setup(const RadioSetupDraft& setup) noexcept;

// Empty for an empty path or a missing file, failed when the file cannot be
// read, invalid when it is malformed or holds a setup valid_radio_setup
// refuses. Version 1 loads with tuner off; version 2 persists
// the tuner checkbox. A refused file is left exactly as it is.
[[nodiscard]] ModuleResult<RadioSetupDraft> load_radio_settings(const std::filesystem::path& path);

// Invalid for a setup valid_radio_setup refuses, with nothing written. The file
// is replaced atomically: a failed write or replace returns failed and keeps
// the last saved file. An empty path saves nothing and returns ok.
[[nodiscard]] ModuleStatus save_radio_settings(const std::filesystem::path& path, const RadioSetupDraft& setup);

} // namespace modem_app::terminal
