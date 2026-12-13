/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "logging_settings_store.hpp"

#include "platform/file_io.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <charconv>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace modem_app::terminal
{
namespace
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticLevel;
using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

// Header, one numbers line (level category), then the destination path as
// verbatim UTF-8 on its own line - spaces and all, no escaping needed.
constexpr std::string_view format_header = "modem-terminal logging v1";
// Header + numbers + a long path still fit comfortably; the file is bounded.
constexpr std::size_t settings_file_max_bytes = 4U * 1024U;

[[nodiscard]] Status invalid(const char* message) noexcept
{
    return {StatusCode::invalid_configuration, message};
}

[[nodiscard]] bool parse_number(std::string_view text, unsigned& value) noexcept
{
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

// The line format cannot carry these, and a NUL never belongs in a path.
[[nodiscard]] bool line_safe(std::string_view bytes) noexcept
{
    return bytes.find('\0') == std::string_view::npos && bytes.find('\r') == std::string_view::npos && bytes.find('\n') == std::string_view::npos;
}

// Compact non-throwing well-formed UTF-8 check: correct continuation counts,
// no overlongs, no surrogates, nothing above U+10FFFF. It gates BOTH codec
// directions on EVERY platform, so POSIX raw-byte paths obey the same rule
// the Windows conversion enforces and a corrupt file byte never becomes a
// filename anywhere.
[[nodiscard]] bool well_formed_utf8(std::string_view bytes) noexcept
{
    std::size_t index = 0U;
    while (index < bytes.size())
    {
        const auto lead = static_cast<unsigned char>(bytes[index]);
        std::size_t continuations = 0U;
        unsigned minimum = 0U;
        unsigned value = 0U;
        if (lead < 0x80U)
        {
            ++index;
            continue;
        }
        if (lead >= 0xC2U && lead <= 0xDFU)
        {
            continuations = 1U;
            minimum = 0x80U;
            value = lead & 0x1FU;
        }
        else if (lead >= 0xE0U && lead <= 0xEFU)
        {
            continuations = 2U;
            minimum = 0x800U;
            value = lead & 0x0FU;
        }
        else if (lead >= 0xF0U && lead <= 0xF4U)
        {
            continuations = 3U;
            minimum = 0x10000U;
            value = lead & 0x07U;
        }
        else
        {
            return false; // a bare continuation, an overlong lead or 0xF5+
        }
        if (index + continuations >= bytes.size())
        {
            return false;
        }
        for (std::size_t offset = 1U; offset <= continuations; ++offset)
        {
            const auto continuation = static_cast<unsigned char>(bytes[index + offset]);
            if (continuation < 0x80U || continuation > 0xBFU)
            {
                return false;
            }
            value = (value << 6U) | (continuation & 0x3FU);
        }
        if (value < minimum || value > 0x10FFFFU || (value >= 0xD800U && value <= 0xDFFFU))
        {
            return false;
        }
        index += continuations + 1U;
    }
    return true;
}

// Checked local path codec, the replay_path_utf8 pattern: a corrupt byte or
// an unrepresentable name REPORTS inside these noexcept calls instead of
// throwing out of a conversion and terminating.
[[nodiscard]] bool utf8_to_path(std::string_view utf8, std::filesystem::path& out) noexcept
{
    if (!line_safe(utf8) || !well_formed_utf8(utf8))
    {
        return false;
    }
    if (utf8.empty())
    {
        out.clear();
        return true;
    }
#ifdef _WIN32
    if (utf8.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
    {
        return false;
    }
    const auto length = static_cast<int>(utf8.size());
    const auto chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), length, nullptr, 0);
    if (chars == 0)
    {
        return false;
    }
    std::wstring wide(static_cast<std::size_t>(chars), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), length, wide.data(), chars) != chars)
    {
        return false;
    }
    out = std::filesystem::path{wide};
#else
    out = std::filesystem::path{std::string{utf8}};
#endif
    return true;
}

[[nodiscard]] bool path_to_utf8(const std::filesystem::path& path, std::string& out) noexcept
{
    const auto& native = path.native();
    if (native.empty())
    {
        out.clear();
        return true;
    }
#ifdef _WIN32
    if (native.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
    {
        return false;
    }
    const auto length = static_cast<int>(native.size());
    const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, native.data(), length, nullptr, 0, nullptr, nullptr);
    if (bytes == 0)
    {
        return false;
    }
    out.assign(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, native.data(), length, out.data(), bytes, nullptr, nullptr) != bytes)
    {
        return false;
    }
#else
    out.assign(native);
#endif
    return line_safe(out) && well_formed_utf8(out);
}

} // namespace

Result<LoggingSettingsDraft> load_logging_settings(const std::filesystem::path& path) noexcept
{
    // A missing or empty path answers the defaults; a probe failure is an
    // error, never silently a default.
    if (path.empty())
    {
        return LoggingSettingsDraft{};
    }
    std::error_code probe{};
    const bool present = std::filesystem::exists(path, probe);
    if (probe)
    {
        return Status{StatusCode::io_error, "Cannot probe the logging settings file"};
    }
    if (!present)
    {
        return LoggingSettingsDraft{};
    }

    std::vector<char> buffer(settings_file_max_bytes);
    const auto read = read_text_file(path, buffer);
    if (!read)
    {
        return read.error();
    }

    std::string_view text{buffer.data(), read.value()};
    const auto take_line = [&text]() noexcept -> std::string_view
    {
        const auto end = text.find('\n');
        auto line = text.substr(0U, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1U);
        if (!line.empty() && line.back() == '\r')
        {
            line.remove_suffix(1U);
        }
        return line;
    };

    if (take_line() != format_header)
    {
        return invalid("Not a modem-terminal logging v1 file");
    }

    const auto numbers = take_line();
    const auto separator = numbers.find(' ');
    unsigned level{};
    unsigned category{};
    if (separator == std::string_view::npos || !parse_number(numbers.substr(0U, separator), level) || !parse_number(numbers.substr(separator + 1U), category) ||
        level > static_cast<unsigned>(DiagnosticLevel::off) || category > static_cast<unsigned>(DiagnosticCategory::dsp))
    {
        return invalid("Logging settings carry an unknown severity or category");
    }

    LoggingSettingsDraft loaded{};
    loaded.level = static_cast<DiagnosticLevel>(level);
    loaded.category = static_cast<DiagnosticCategory>(category);
    // file_enabled is session state: ALWAYS false on load, never persisted -
    // the remembered destination arms nothing by itself.
    loaded.file_enabled = false;
    // The destination line must EXIST (an empty line is an empty destination;
    // a truncated file is not), convert as checked UTF-8, and nothing may
    // follow it: trailing content is corruption, never silently ignored.
    if (text.empty())
    {
        return invalid("Logging settings are missing the destination line");
    }
    const auto destination = take_line();
    if (!utf8_to_path(destination, loaded.path))
    {
        return invalid("The logging destination is not valid UTF-8 text");
    }
    if (!text.empty())
    {
        return invalid("Logging settings carry unexpected trailing content");
    }
    return loaded;
}

Status save_logging_settings(const std::filesystem::path& path, const LoggingSettingsDraft& value) noexcept
{
    // The draft is judged FIRST, so the empty-path no-op means "a valid draft
    // with nowhere configured", never "anything goes".
    if (static_cast<unsigned>(value.level) > static_cast<unsigned>(DiagnosticLevel::off) || static_cast<unsigned>(value.category) > static_cast<unsigned>(DiagnosticCategory::dsp))
    {
        return invalid("Logging settings carry an unknown severity or category");
    }
    std::string destination{};
    if (!path_to_utf8(value.path, destination))
    {
        return invalid("The logging destination is not representable as one UTF-8 line");
    }
    if (path.empty())
    {
        return Status::success(); // a valid no-op, like the other stores
    }
    std::string text{format_header};
    text.push_back('\n');
    text.append(std::to_string(static_cast<unsigned>(value.level)));
    text.push_back(' ');
    text.append(std::to_string(static_cast<unsigned>(value.category)));
    text.push_back('\n');
    text.append(destination);
    text.push_back('\n');
    if (text.size() > settings_file_max_bytes)
    {
        return invalid("The logging destination path is too long to store");
    }

    if (path.has_parent_path())
    {
        std::error_code error{};
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
        {
            return {StatusCode::io_error, "Cannot create the logging settings folder"};
        }
    }
    // The platform writer replaces the file atomically; any failure keeps the
    // previous valid file in place.
    return write_text_file_atomic(path, text);
}

} // namespace modem_app::terminal
