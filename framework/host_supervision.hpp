/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "plugin_supervisor.hpp"

#include <chrono>
#include <mutex>
#include <string>

namespace modem_app::terminal
{

// The registry retains this storage through checked module retirement. The
// observer only acquires this mutex, never the registry or a provider lock.
// Publisher callbacks bypass it and write the supervisor's atomic slots.
struct HostSupervision
{
    std::mutex mutex{};
    PluginSupervisor policy{};
    std::uint64_t journal_dropped{};
    std::string journal_fault{};
};

inline std::int64_t supervision_now_us() noexcept
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace modem_app::terminal
