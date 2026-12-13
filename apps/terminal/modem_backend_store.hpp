/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The file that remembers where the ALE station runs and the modem's COM port.
//
// 50K view: two lines of text, "backend=local" or "backend=embedded" and
// "port=COM9". A missing file means the local station. The file is read once at
// start and written when the operator changes the choice.
//
// Detailed view: the parser is strict and small. Unknown keys, a backend other than
// the two names, a port with anything but letters, digits and the characters the
// OS uses for a COM name, or a line that is not key=value make the whole file
// invalid: the local station is used and the reason is returned, so a damaged
// file never starts the embedded modem by accident. A write goes to a temporary
// file next to the target and is renamed over it, so an interrupted write leaves
// the old file. Reads use a 512-byte buffer with one-byte overflow detection.
// Inspection/read/save failures return an error; only a missing file is silent.
//
// 5th-grade view: a sticky note that says which radio box to use.

#include "modem_panel_contract.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace modem_app::terminal
{

struct ModemBackendLoad
{
    ModemBackendSettings settings{};
    std::string error{}; // Empty when the file was absent or valid.
};

[[nodiscard]] std::string serialize_modem_backend(const ModemBackendSettings& settings);
[[nodiscard]] ModemBackendLoad parse_modem_backend(std::string_view text);
[[nodiscard]] ModemBackendLoad load_modem_backend(const std::filesystem::path& file);
// An empty error means saved.
[[nodiscard]] std::string save_modem_backend(const std::filesystem::path& file, const ModemBackendSettings& settings);
// True for a name the OS can open as a serial port: "COM" and digits, or a short
// run of letters, digits, '.', '_' and '-' (a COM alias).
[[nodiscard]] bool valid_port_name(std::string_view port) noexcept;

} // namespace modem_app::terminal
