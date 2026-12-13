/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace modem_app::terminal::detail
{

// Local contact labels and preset names pass through QString. Reject invalid
// UTF-8 and C0/C1 controls before a Qt edit can replace or hide those bytes.
[[nodiscard]] inline bool valid_operator_tool_text(std::string_view text) noexcept
{
    while (!text.empty())
    {
        const auto lead = static_cast<unsigned char>(text.front());
        text.remove_prefix(1U);
        if (lead < 0x80U)
        {
            if (lead < 0x20U || lead == 0x7FU)
            {
                return false;
            }
            continue;
        }
        if (lead < 0xC2U || lead > 0xF4U)
        {
            return false;
        }

        const std::size_t trailing = lead < 0xE0U ? 1U : lead < 0xF0U ? 2U : 3U;
        const std::uint32_t minimum = trailing == 1U ? 0x80U : trailing == 2U ? 0x800U : 0x10000U;
        std::uint32_t value = lead & (0x3FU >> trailing);
        if (text.size() < trailing)
        {
            return false;
        }
        for (const auto character : text.substr(0U, trailing))
        {
            const auto byte = static_cast<unsigned char>(character);
            if ((byte & 0xC0U) != 0x80U)
            {
                return false;
            }
            value = (value << 6U) | (byte & 0x3FU);
        }
        text.remove_prefix(trailing);
        if (value < minimum || value > 0x10FFFFU ||
            (value >= 0xD800U && value <= 0xDFFFU) || (value >= 0x80U && value <= 0x9FU))
        {
            return false;
        }
    }
    return true;
}

} // namespace modem_app::terminal::detail
