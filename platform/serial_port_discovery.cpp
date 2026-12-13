/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "platform/serial_port_discovery.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace modem_app
{
using modem::common::Result;
using modem::common::Status;
using modem::common::StatusCode;

Result<std::vector<std::string>> serial_discovery_detail::ports_from_dos_names(std::span<const wchar_t> names) noexcept
{
    std::vector<std::pair<std::uint32_t, std::string>> numbered;
    bool terminated = false;
    while (!names.empty())
    {
        const auto end = std::find(names.begin(), names.end(), L'\0');
        if (end == names.end())
        {
            break;
        }
        const std::wstring_view name{names.data(), static_cast<std::size_t>(end - names.begin())};
        if (name.empty())
        {
            terminated = true;
            break;
        }
        if (name.starts_with(L"COM") && name.size() > 3U)
        {
            std::uint32_t number = 0U;
            bool valid = true;
            for (const auto digit : name.substr(3U))
            {
                if (digit < L'0' || digit > L'9' || number > (std::numeric_limits<std::uint32_t>::max() - static_cast<std::uint32_t>(digit - L'0')) / 10U)
                {
                    valid = false;
                    break;
                }
                number = number * 10U + static_cast<std::uint32_t>(digit - L'0');
            }
            if (valid)
            {
                std::string port;
                port.reserve(name.size());
                for (const auto character : name)
                {
                    port.push_back(static_cast<char>(character)); // validated ASCII COM + digits
                }
                numbered.emplace_back(number, std::move(port));
            }
        }
        names = names.subspan(name.size() + 1U);
    }
    if (!terminated)
    {
        return Status{StatusCode::io_error, "Serial port inventory was incomplete. You can enter the port name manually."};
    }
    std::sort(numbered.begin(), numbered.end());
    numbered.erase(std::unique(numbered.begin(), numbered.end()), numbered.end());
    std::vector<std::string> ports;
    ports.reserve(numbered.size());
    for (auto& entry : numbered)
    {
        ports.push_back(std::move(entry.second));
    }
    return ports;
}

Result<std::vector<std::string>> discover_serial_ports() noexcept
{
#if defined(_WIN32)
    // Query the complete name namespace, including high-numbered and virtual
    // COM ports. Grow the metadata buffer; never scan by opening COM1..COMn.
    for (std::size_t capacity = 4096U; capacity <= 1048576U; capacity *= 2U)
    {
        std::vector<wchar_t> names(capacity);
        const DWORD copied = QueryDosDeviceW(nullptr, names.data(), static_cast<DWORD>(names.size()));
        if (copied != 0U)
        {
            return serial_discovery_detail::ports_from_dos_names(std::span{names}.first(copied));
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        {
            return Status{StatusCode::io_error, "Serial port discovery failed. You can enter the port name manually."};
        }
    }
    return Status{StatusCode::unavailable, "Serial port inventory exceeded its limit. You can enter the port name manually."};
#else
    return Status{StatusCode::unavailable, "Serial port discovery is unavailable on this platform. Enter the port name manually."};
#endif
}

} // namespace modem_app
