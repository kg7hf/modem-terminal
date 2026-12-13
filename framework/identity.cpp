/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "identity.hpp"

#include <atomic>
#include <limits>

namespace modem_app::terminal::detail
{

std::uint64_t issue_identity() noexcept
{
    static std::atomic<std::uint64_t> last{};
    auto current = last.load(std::memory_order_relaxed);
    while (current != std::numeric_limits<std::uint64_t>::max())
    {
        if (last.compare_exchange_weak(current, current + 1U, std::memory_order_relaxed))
        {
            return current + 1U;
        }
    }
    return 0U;
}

} // namespace modem_app::terminal::detail
