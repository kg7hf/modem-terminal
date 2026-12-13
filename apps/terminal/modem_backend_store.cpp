/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem_backend_store.hpp"

#include "platform/file_io.hpp"

#include <array>
#include <system_error>

namespace modem_app::terminal
{

namespace
{

constexpr std::size_t max_file_bytes = 512U;
constexpr std::size_t max_port_chars = 31U;

} // namespace

bool valid_port_name(std::string_view port) noexcept
{
    if (port.empty() || port.size() > max_port_chars)
    {
        return false;
    }
    for (const char c : port)
    {
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool digit = c >= '0' && c <= '9';
        if (!letter && !digit && c != '.' && c != '_' && c != '-')
        {
            return false;
        }
    }
    return true;
}

std::string serialize_modem_backend(const ModemBackendSettings& settings)
{
    std::string text = settings.backend == ModemBackend::embedded ? "backend=embedded\n" : "backend=local\n";
    if (valid_port_name(settings.port))
    {
        text += "port=";
        text += settings.port;
        text += '\n';
    }
    return text;
}

ModemBackendLoad parse_modem_backend(std::string_view text)
{
    ModemBackendLoad result{};
    if (text.size() > max_file_bytes)
    {
        result.error = "The modem settings file is too large.";
        return result;
    }
    ModemBackendSettings parsed{};
    bool saw_backend = false;
    bool saw_port = false;
    while (!text.empty())
    {
        const auto end = text.find('\n');
        auto line = text.substr(0U, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1U);
        if (!line.empty() && line.back() == '\r')
        {
            line.remove_suffix(1U);
        }
        if (line.empty())
        {
            continue;
        }
        const auto equals = line.find('=');
        if (equals == std::string_view::npos)
        {
            result.error = "The modem settings file has a line that is not key=value.";
            return result;
        }
        const auto key = line.substr(0U, equals);
        const auto value = line.substr(equals + 1U);
        if (key == "backend" && !saw_backend)
        {
            saw_backend = true;
            if (value == "local")
            {
                parsed.backend = ModemBackend::local;
            }
            else if (value == "embedded")
            {
                parsed.backend = ModemBackend::embedded;
            }
            else
            {
                result.error = "The modem settings file names an unknown backend.";
                return result;
            }
        }
        else if (key == "port" && !saw_port)
        {
            saw_port = true;
            if (!valid_port_name(value))
            {
                result.error = "The modem settings file names an invalid port.";
                return result;
            }
            parsed.port = std::string{value};
        }
        else
        {
            result.error = "The modem settings file has an unknown or repeated key.";
            return result;
        }
    }
    result.settings = parsed;
    return result;
}

ModemBackendLoad load_modem_backend(const std::filesystem::path& file)
{
    if (file.empty())
    {
        return {};
    }
    std::error_code code;
    const bool exists = std::filesystem::exists(file, code);
    if (code)
    {
        return {{}, "The modem settings file could not be inspected."};
    }
    if (!exists)
    {
        return {}; // No file: the local station, nothing to say.
    }
    std::array<char, max_file_bytes> text{};
    const auto read = read_text_file(file, text);
    if (!read)
    {
        return {{}, read.error().code == ::modem::common::StatusCode::buffer_too_small
                        ? "The modem settings file is too large (maximum 512 bytes)."
                        : "The modem settings file could not be read."};
    }
    return parse_modem_backend(std::string_view{text.data(), read.value()});
}

std::string save_modem_backend(const std::filesystem::path& file, const ModemBackendSettings& settings)
{
    if (file.empty())
    {
        return "There is nowhere to save the modem settings.";
    }
    if ((!settings.port.empty() && !valid_port_name(settings.port)) ||
        (settings.backend != ModemBackend::local && settings.backend != ModemBackend::embedded))
    {
        return "The modem settings are invalid; the previous file was retained.";
    }
    std::error_code code;
    if (!file.parent_path().empty())
    {
        std::filesystem::create_directories(file.parent_path(), code);
    }
    if (code || !write_text_file_atomic(file, serialize_modem_backend(settings)).is_ok())
    {
        return "The modem settings could not be saved; the previous file was retained.";
    }
    return {};
}

} // namespace modem_app::terminal
