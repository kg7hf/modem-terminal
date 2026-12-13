/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// Saved individual contacts: a bounded local directory of ALE individual
// addresses with optional operator labels. Pure values and synchronous file
// calls only - nothing here calls, tunes, trusts or auto-collects, and net or
// group addresses are not accepted.

inline constexpr std::size_t contact_directory_capacity = 128U;
inline constexpr std::size_t contact_label_max_bytes = 63U;

struct AleContact
{
    std::string address; // 1..15 uppercase letters or digits, unique in the directory
    std::string label;   // optional, <= 63 UTF-8 bytes, no control characters
    friend bool operator==(const AleContact&, const AleContact&) = default;
};

using ContactDirectory = std::vector<AleContact>;

// The whole-directory rule: within the application's 128-entry bound (an
// application limit, not a standard one); every address 1..15 characters of
// the ALE basic-38 alphanumerics (the same primitives the station profile
// validates with); addresses unique; labels optional within the byte and
// control-character rule. The first violation names the offending entry.
[[nodiscard]] ::modem::common::Status validate_contact_directory(std::span<const AleContact> value) noexcept;

// Load a saved directory. A missing or empty path answers an EMPTY list -
// the host's default; malformed or invalid content answers the exact error,
// and a load never modifies the file.
[[nodiscard]] ::modem::common::Result<ContactDirectory> load_contact_directory(const std::filesystem::path& path) noexcept;

// Validate, create a missing parent directory where one is configured, and
// replace the file atomically (temp + rename via the existing platform
// writer): any failure keeps the previous valid file. An empty path is a
// valid no-op, exactly like the Audio settings store.
[[nodiscard]] ::modem::common::Status save_contact_directory(const std::filesystem::path& path, std::span<const AleContact> value) noexcept;

} // namespace modem_app::terminal
