/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "answer_policy_store.hpp"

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

// Header, then one boolean line (0 or 1). Strict: a missing line is a
// truncated file, never an empty field, and nothing may follow.
constexpr std::string_view format_header = "modem-terminal answer-policy v1";
constexpr std::size_t settings_file_max_bytes = 256U;

[[nodiscard]] Status invalid(const char* message) noexcept
{
    return {StatusCode::invalid_configuration, message};
}

} // namespace

Result<AnswerPolicyDraft> load_answer_policy(const std::filesystem::path& path) noexcept
{
    // A missing or empty path answers the default; a probe failure is an
    // error, never silently a default.
    if (path.empty())
    {
        return AnswerPolicyDraft{};
    }
    std::error_code probe{};
    const bool present = std::filesystem::exists(path, probe);
    if (probe)
    {
        return Status{StatusCode::io_error, "Cannot probe the answer-policy file"};
    }
    if (!present)
    {
        return AnswerPolicyDraft{};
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
        return invalid("Not a modem-terminal answer-policy v1 file");
    }
    if (text.empty())
    {
        return invalid("The answer policy is missing its value line");
    }
    const auto value = take_line();
    if (value != "0" && value != "1")
    {
        return invalid("The automatic-answer value must be 0 or 1");
    }
    if (!text.empty())
    {
        return invalid("The answer policy carries unexpected trailing content");
    }

    AnswerPolicyDraft loaded{};
    loaded.auto_answer = value == "1";
    return loaded;
}

Status save_answer_policy(const std::filesystem::path& path, const AnswerPolicyDraft& value) noexcept
{
    if (path.empty())
    {
        return Status::success();
    }

    std::string text{format_header};
    text.push_back('\n');
    text.append(value.auto_answer ? "1\n" : "0\n");

    if (path.has_parent_path())
    {
        std::error_code error{};
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
        {
            return {StatusCode::io_error, "Cannot create the answer-policy folder"};
        }
    }
    // The platform writer replaces the file atomically; any failure keeps
    // the previous valid file in place.
    return write_text_file_atomic(path, text);
}

} // namespace modem_app::terminal
