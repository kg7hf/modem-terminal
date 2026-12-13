/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/contact_directory.hpp"

#include "shared/station/operator_tool_text.hpp"

#include "platform/file_io.hpp"

#include "modem/m141/words/ale_address.hpp"
#include "modem/m141/words/ale_frame.hpp"

#include <algorithm>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

// Header line first, then one contact per line as ADDRESS [space label]. The
// address alphabet is uppercase letters and digits only, so the first space
// is an unambiguous separator and labels need no escaping.
constexpr std::string_view format_header = "modem-terminal contacts v1";
// Header + 128 lines of 15-character address, space, 63-byte label.
constexpr std::size_t contact_file_max_bytes = 16U * 1024U;

[[nodiscard]] Status invalid(const char* message) noexcept
{
    return {StatusCode::invalid_configuration, message};
}

[[nodiscard]] bool valid_address(std::string_view address) noexcept
{
    return !address.empty() && address.size() <= ::modem::m141::ale_max_address_characters && std::ranges::all_of(address, ::modem::m141::ale_is_basic38_alnum);
}

[[nodiscard]] bool valid_label(std::string_view label) noexcept
{
    return label.size() <= contact_label_max_bytes && detail::valid_operator_tool_text(label);
}

} // namespace

Status validate_contact_directory(std::span<const AleContact> value) noexcept
{
    if (value.size() > contact_directory_capacity)
    {
        return invalid("The contact directory holds at most 128 contacts");
    }
    for (std::size_t index = 0U; index < value.size(); ++index)
    {
        const auto& contact = value[index];
        if (!valid_address(contact.address))
        {
            return invalid("A contact address needs 1-15 uppercase letters or digits");
        }
        if (!valid_label(contact.label))
        {
            return invalid("A contact label is at most 63 UTF-8 bytes with no control characters");
        }
        for (std::size_t earlier = 0U; earlier < index; ++earlier)
        {
            if (value[earlier].address == contact.address)
            {
                return invalid("Contact addresses must be unique");
            }
        }
    }
    return Status::success();
}

Result<ContactDirectory> load_contact_directory(const std::filesystem::path& path) noexcept
{
    // A missing or empty path is the host's empty default - but only a REAL
    // miss: a probe failure (permissions, I/O) is an error, never silently an
    // empty directory.
    if (path.empty())
    {
        return ContactDirectory{};
    }
    std::error_code probe{};
    const bool present = std::filesystem::exists(path, probe);
    if (probe)
    {
        return Status{StatusCode::io_error, "Cannot probe the contact directory file"};
    }
    if (!present)
    {
        return ContactDirectory{};
    }

    std::vector<char> buffer(contact_file_max_bytes);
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
        return invalid("Not a modem-terminal contacts v1 file");
    }

    ContactDirectory loaded{};
    while (!text.empty())
    {
        const auto line = take_line();
        if (line.empty())
        {
            continue; // a trailing newline is not a contact
        }
        // The documented list bound gates the parse itself, not only the
        // whole-directory validation afterwards.
        if (loaded.size() == contact_directory_capacity)
        {
            return invalid("The contact directory holds at most 128 contacts");
        }
        const auto separator = line.find(' ');
        AleContact contact{};
        contact.address.assign(line.substr(0U, separator));
        if (separator != std::string_view::npos)
        {
            contact.label.assign(line.substr(separator + 1U));
        }
        loaded.push_back(std::move(contact));
    }

    const auto valid = validate_contact_directory(loaded);
    if (!valid.is_ok())
    {
        return valid;
    }
    return loaded;
}

Status save_contact_directory(const std::filesystem::path& path, std::span<const AleContact> value) noexcept
{
    const auto valid = validate_contact_directory(value);
    if (!valid.is_ok())
    {
        return valid;
    }
    if (path.empty())
    {
        return Status::success(); // a valid no-op, like the Audio settings store
    }

    std::string text{format_header};
    text.push_back('\n');
    for (const auto& contact : value)
    {
        text.append(contact.address);
        if (!contact.label.empty())
        {
            text.push_back(' ');
            text.append(contact.label);
        }
        text.push_back('\n');
    }

    // A configured parent directory is created like the Audio settings
    // store's; the platform writer then replaces the file atomically, so any
    // failure keeps the previous valid file in place.
    if (path.has_parent_path())
    {
        std::error_code error{};
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
        {
            return {StatusCode::io_error, "Cannot create the contact directory's folder"};
        }
    }
    return write_text_file_atomic(path, text);
}

} // namespace modem_app::terminal
