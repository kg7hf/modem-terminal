/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QString>

#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace modem_app::terminal
{

inline constexpr std::uint64_t hertz_per_megahertz = 1000000U;

// Decimal MHz as whole Hz, with no floating-point rounding.
inline std::optional<std::uint64_t> parse_megahertz(std::string_view text)
{
    constexpr std::size_t maximum_decimals = 6U;
    while (!text.empty() && text.front() == ' ')
    {
        text.remove_prefix(1U);
    }
    while (!text.empty() && text.back() == ' ')
    {
        text.remove_suffix(1U);
    }
    const auto point = text.find('.');
    const auto whole = text.substr(0U, point);
    const auto fraction = point == std::string_view::npos ? std::string_view{} : text.substr(point + 1U);
    if (whole.empty() || fraction.size() > maximum_decimals || (point != std::string_view::npos && fraction.empty()))
    {
        return std::nullopt;
    }
    std::uint64_t megahertz = 0U;
    const auto whole_end = whole.data() + whole.size();
    const auto conversion = std::from_chars(whole.data(), whole_end, megahertz);
    if (conversion.ec != std::errc{} || conversion.ptr != whole_end)
    {
        return std::nullopt;
    }

    std::uint64_t fractional_hertz = 0U;
    auto scale = hertz_per_megahertz;
    for (const char digit : fraction)
    {
        if (digit < '0' || digit > '9')
        {
            return std::nullopt;
        }
        scale /= 10U;
        fractional_hertz += static_cast<std::uint64_t>(digit - '0') * scale;
    }
    if (megahertz > (std::numeric_limits<std::uint64_t>::max() - fractional_hertz) / hertz_per_megahertz)
    {
        return std::nullopt;
    }
    const auto hertz = megahertz * hertz_per_megahertz + fractional_hertz;
    return hertz != 0U ? std::optional{hertz} : std::nullopt;
}

inline QString format_megahertz(std::uint64_t hertz)
{
    return QStringLiteral("%1.%2").arg(hertz / hertz_per_megahertz).arg(hertz % hertz_per_megahertz, 6, 10, QLatin1Char('0'));
}

} // namespace modem_app::terminal
