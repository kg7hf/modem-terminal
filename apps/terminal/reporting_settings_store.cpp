/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reporting_settings_store.hpp"

#include "platform/file_io.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace modem_app::terminal
{
namespace
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

// Header, reporter, marker, then the v2 automatic-send boolean (0 or 1).
// ASCII fields are preserved verbatim; v1 remains readable with automatic off.
constexpr std::string_view format_header = "modem-terminal reporting v2";
constexpr std::string_view legacy_header = "modem-terminal reporting v1";
constexpr std::size_t settings_file_max_bytes = 1024U;
constexpr std::size_t field_max_characters = 15U;
constexpr std::size_t wire_total_max_characters = 30U;

[[nodiscard]] Status invalid(const char* message) noexcept
{
    return {StatusCode::invalid_configuration, message};
}

[[nodiscard]] bool valid_reporter(std::string_view reporter) noexcept
{
    if (reporter.empty())
    {
        return true; // the unconfigured default
    }
    if (reporter.size() > field_max_characters)
    {
        return false;
    }
    for (const char character : reporter)
    {
        const bool allowed = (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || character == '/';
        if (!allowed)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_marker(std::string_view marker) noexcept
{
    if (marker.size() > field_max_characters)
    {
        return false;
    }
    for (const char character : marker)
    {
        if (character < 0x20 || character > 0x7E)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] Status validate(const ReportingSettingsDraft& value) noexcept
{
    if (value.automatic_send && value.reporter.empty())
    {
        return invalid("Configure a reporter callsign before enabling automatic reporting");
    }
    if (!valid_reporter(value.reporter))
    {
        return invalid("The reporter is empty or 1-15 characters of A-Z, 0-9 and '/'");
    }
    if (!valid_marker(value.marker))
    {
        return invalid("The marker is printable ASCII of at most 15 characters");
    }
    // The wire total counts the separating space a nonempty marker brings,
    // so what validates here is exactly what the formatter will accept.
    const std::size_t separator = value.marker.empty() ? 0U : 1U;
    if (value.reporter.size() + separator + value.marker.size() > wire_total_max_characters)
    {
        return invalid("Reporter, separator and marker exceed the 30-character wire budget");
    }
    return Status::success();
}

} // namespace

Result<ReportingSettingsDraft> load_reporting_settings(const std::filesystem::path& path) noexcept
{
    // A missing or empty path answers the defaults; a probe failure is an
    // error, never silently a default.
    if (path.empty())
    {
        return ReportingSettingsDraft{};
    }
    std::error_code probe{};
    const bool present = std::filesystem::exists(path, probe);
    if (probe)
    {
        return Status{StatusCode::io_error, "Cannot probe the reporting settings file"};
    }
    if (!present)
    {
        return ReportingSettingsDraft{};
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

    const auto header = take_line();
    const bool version_two = header == format_header;
    if (!version_two && header != legacy_header)
    {
        return invalid("Not a modem-terminal reporting v1 or v2 file");
    }
    // Both field lines must EXIST (an empty line is an empty field; a
    // truncated file is not), and nothing may follow them.
    if (text.empty())
    {
        return invalid("Reporting settings are missing the reporter line");
    }
    const auto reporter = take_line();
    if (text.empty())
    {
        return invalid("Reporting settings are missing the marker line");
    }
    const auto marker = take_line();
    bool automatic_send = false;
    if (version_two)
    {
        if (text.empty()) { return invalid("Reporting settings are missing the automatic-send line"); }
        const auto automatic = take_line();
        if (automatic != "0" && automatic != "1") { return invalid("Automatic sending must be 0 or 1"); }
        automatic_send = automatic == "1";
    }
    if (!text.empty())
    {
        return invalid("Reporting settings carry unexpected trailing content");
    }

    ReportingSettingsDraft loaded{};
    loaded.reporter.assign(reporter);
    loaded.marker.assign(marker);
    loaded.automatic_send = automatic_send;
    const auto valid = validate(loaded);
    if (!valid.is_ok())
    {
        return valid;
    }
    return loaded;
}

Status save_reporting_settings(const std::filesystem::path& path, const ReportingSettingsDraft& value) noexcept
{
    // The draft is judged FIRST, so the empty-path no-op means "a valid
    // draft with nowhere configured", never "anything goes".
    const auto valid = validate(value);
    if (!valid.is_ok())
    {
        return valid;
    }
    if (path.empty())
    {
        return Status::success();
    }

    std::string text{format_header};
    text.push_back('\n');
    text.append(value.reporter);
    text.push_back('\n');
    text.append(value.marker);
    text.push_back('\n');
    text.append(value.automatic_send ? "1\n" : "0\n");

    if (path.has_parent_path())
    {
        std::error_code error{};
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
        {
            return {StatusCode::io_error, "Cannot create the reporting settings folder"};
        }
    }
    // The platform writer replaces the file atomically; any failure keeps
    // the previous valid file in place.
    return write_text_file_atomic(path, text);
}

} // namespace modem_app::terminal
