/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/module.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace modem_app::terminal
{

inline constexpr std::size_t reception_history_capacity = 2048U;

struct ReceptionHistory
{
    // Oldest to newest persisted delivery order. Frame/quality/commands are
    // absent: these are saved summaries, never reconstructed decoder input.
    // The host assigns fresh display-only session/sequence identities.
    std::vector<AleRxObservation> observations{};
    std::uint64_t files_read{};
    std::uint64_t unreadable_files{};
    std::uint64_t invalid_rows{};
    std::uint64_t truncated_rows{};
    std::uint64_t duplicate_rows{};
    std::uint64_t bytes_read{};
    bool capped{};
    std::string status{};
    std::string warning{};
};

// Startup-only, read-only filesystem work. Inspects at most 4096 directory
// entries, 64 nonempty journals, 2 MiB per file tail and 8 MiB overall. Current
// and .1 files share a launch identity; different launches never deduplicate
// each other merely because their numeric logger IDs happen to match.
[[nodiscard]] ReceptionHistory load_reception_history(const std::filesystem::path& directory);

} // namespace modem_app::terminal
