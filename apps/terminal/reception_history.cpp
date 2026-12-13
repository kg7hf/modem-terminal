/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reception_history.hpp"

#include "operator_log_records.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

namespace modem_app::terminal
{
namespace
{
constexpr std::size_t directory_limit = 4096U;
constexpr std::size_t file_limit = 64U;
constexpr std::uint64_t file_bytes_limit = 2U * 1024U * 1024U;
constexpr std::uint64_t total_bytes_limit = 8U * 1024U * 1024U;
constexpr std::size_t line_limit = 639U; // Existing DiagnosticFileWriter has a 640-byte buffer.

bool decimal(std::string_view value, std::uint64_t& out) noexcept
{
    if (value.empty() || !std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; })) { return false; }
    const auto converted = std::from_chars(value.data(), value.data() + value.size(), out);
    return converted.ec == std::errc{} && converted.ptr == value.data() + value.size();
}

bool consume(std::string_view& input, std::string_view literal) noexcept
{
    if (!input.starts_with(literal)) { return false; }
    input.remove_prefix(literal.size());
    return true;
}

bool number(std::string_view& input, std::uint64_t& out) noexcept
{
    const auto end = input.find(',');
    if (end == std::string_view::npos) { return false; }
    const auto digits = input.substr(0U, end);
    if ((digits.size() > 1U && digits.front() == '0') || !decimal(digits, out)) { return false; }
    input.remove_prefix(end); // the next required field consumes its comma
    return true;
}

std::optional<std::int64_t> parse_utc(std::string_view value) noexcept
{
    if (value.size() != 24U || value[4] != '-' || value[7] != '-' || value[10] != 'T' ||
        value[13] != ':' || value[16] != ':' || value[19] != '.' || value[23] != 'Z') { return std::nullopt; }
    std::uint64_t year{}, month{}, day{}, hour{}, minute{}, second{}, millisecond{};
    if (!decimal(value.substr(0U, 4U), year) || !decimal(value.substr(5U, 2U), month) ||
        !decimal(value.substr(8U, 2U), day) || !decimal(value.substr(11U, 2U), hour) ||
        !decimal(value.substr(14U, 2U), minute) || !decimal(value.substr(17U, 2U), second) ||
        !decimal(value.substr(20U, 3U), millisecond) || year == 0U || hour > 23U || minute > 59U || second > 59U)
    {
        return std::nullopt;
    }
    const std::chrono::year_month_day date{std::chrono::year{static_cast<int>(year)},
        std::chrono::month{static_cast<unsigned>(month)}, std::chrono::day{static_cast<unsigned>(day)}};
    if (!date.ok()) { return std::nullopt; }
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::sys_days{date}.time_since_epoch()).count() +
        static_cast<std::int64_t>(hour * 3600000U + minute * 60000U + second * 1000U + millisecond);
}

bool address(std::string_view value) noexcept
{
    // Receive addresses include the protocol's special all/group-call forms;
    // these are not constrained to the operator's individual own callsign.
    return !value.empty() && value.size() <= 15U && std::ranges::all_of(value, [](char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '@' || c == '?';
    });
}

bool token(std::string_view& input, std::string_view& value) noexcept
{
    const auto end = input.find(' ');
    if (end == std::string_view::npos) { return false; }
    value = input.substr(0U, end);
    input.remove_prefix(end + 1U);
    return !value.empty();
}

bool summary(std::string_view input, std::uint64_t message_id, AleRxObservation& out) noexcept
{
    std::string_view utc, frequency, event;
    if (!consume(input, "UTC=") || !token(input, utc))
    {
        return false;
    }
    // A record written after the basis was kept names where its UTC came from; an
    // older one does not. Only the two names the writer uses are read.
    if (consume(input, "Basis="))
    {
        std::string_view basis;
        if (!token(input, basis) || (basis != "event_utc" && basis != "pc_receipt"))
        {
            return false;
        }
        out.utc_basis = basis == "event_utc" ? AleRxUtcBasis::event_utc : AleRxUtcBasis::pc_receipt;
    }
    if (!consume(input, "Hz=") || !token(input, frequency) || !token(input, event))
    {
        return false;
    }
    if (utc != "unknown")
    {
        out.observed_utc_unix_milliseconds = parse_utc(utc);
        if (!out.observed_utc_unix_milliseconds) { return false; }
    }
    if (frequency != "unknown")
    {
        std::uint64_t hertz{};
        if (!decimal(frequency, hertz) || hertz == 0U || (frequency.size() > 1U && frequency.front() == '0')) { return false; }
        out.confirmed_frequency_hz = hertz;
    }
    std::string_view origin = input;
    if (event == "CALL" && message_id == ale_log_call_id)
    {
        const auto separator = input.find('>');
        if (separator == std::string_view::npos) { return false; }
        origin = input.substr(0U, separator);
        const auto destination = input.substr(separator + 1U);
        if (!address(destination)) { return false; }
        std::ranges::copy(destination, out.destination_address.begin());
        out.kind = AleRxObservationKind::call;
    }
    else if ((event == "TIS" || event == "TWAS") && message_id == ale_log_sounding_id)
    {
        out.kind = AleRxObservationKind::sounding;
    }
    else { return false; }
    if (!address(origin)) { return false; }
    std::ranges::copy(origin, out.origin_address.begin());
    out.source_kind = AudioSourceKind::device;
    return true;
}

// Deliberately reads only the current writer's fixed JSON shape, not arbitrary
// JSON. All accepted message characters are plain ASCII, so escapes, extra
// fields, duplicate keys and unconsumed suffixes are refused rather than guessed.
bool parse_row(std::string_view input, std::uint64_t& logger_sequence, AleRxObservation& out) noexcept
{
    std::uint64_t control{}, level{}, category{}, message_id{};
    if (!consume(input, "{\"seq\":") || !number(input, logger_sequence) || logger_sequence == 0U ||
        !consume(input, ",\"control_us\":") || !number(input, control) ||
        !consume(input, ",\"session\":") || !number(input, out.session.session) || out.session.session == 0U ||
        !consume(input, ",\"request\":") || !number(input, out.sequence) || out.sequence == 0U ||
        !consume(input, ",\"level\":") || !number(input, level) || level != static_cast<unsigned>(LogLevel::info) ||
        !consume(input, ",\"category\":") || !number(input, category) || category != static_cast<unsigned>(LogCategory::session) ||
        !consume(input, ",\"id\":") || !number(input, message_id) ||
        !consume(input, ",\"sample_valid\":true,\"sample\":") || !number(input, out.sample_index) ||
        !consume(input, ",\"message\":\"") || !input.ends_with("\"}")) { return false; }
    input.remove_suffix(2U);
    return input.size() < LogRecord{}.message.size() && summary(input, message_id, out);
}

struct File
{
    std::filesystem::path path;
    std::string launch;
    std::int64_t launched_at{};
    std::uint64_t identity{};
    std::uint64_t bytes{};
    bool backup{};
};

std::optional<File> journal_file(const std::filesystem::directory_entry& entry)
{
    const auto encoded = entry.path().filename().u8string();
    std::string name{reinterpret_cast<const char*>(encoded.data()), encoded.size()};
    const bool backup = name.ends_with(".jsonl.1");
    if (!backup && !name.ends_with(".jsonl")) { return std::nullopt; }
    name.resize(name.size() - (backup ? 8U : 6U));
    if (!name.starts_with("receptions-") || name.size() <= 36U || name[35] != '-') { return std::nullopt; }
    auto utc = name.substr(11U, 24U);
    if (utc[13] != '-' || utc[16] != '-') { return std::nullopt; }
    utc[13] = ':';
    utc[16] = ':';
    const auto launched_at = parse_utc(utc);
    std::uint64_t identity{};
    if (!launched_at || !decimal(std::string_view{name}.substr(36U), identity)) { return std::nullopt; }
    return File{entry.path(), std::move(name), *launched_at, identity, 0U, backup};
}

void finish(ReceptionHistory& result)
{
    std::ranges::reverse(result.observations);
    result.status = result.observations.empty() ? "No saved reception history." :
        "Loaded " + std::to_string(result.observations.size()) + " saved receptions.";
    const auto warn = [&](std::string detail)
    {
        if (!result.warning.empty()) { result.warning += " "; }
        result.warning += std::move(detail);
    };
    if (result.capped) { warn("History limits reached; only the inspected recent tail is shown."); }
    if (result.invalid_rows != 0U) { warn(std::to_string(result.invalid_rows) + " invalid rows skipped."); }
    if (result.truncated_rows != 0U) { warn(std::to_string(result.truncated_rows) + " truncated rows skipped."); }
    if (result.unreadable_files != 0U) { warn(std::to_string(result.unreadable_files) + " unreadable files skipped."); }
}

} // namespace

ReceptionHistory load_reception_history(const std::filesystem::path& directory)
{
    ReceptionHistory result;
    if (directory.empty()) { finish(result); return result; }
    std::error_code error;
    const bool exists = std::filesystem::exists(directory, error);
    if (!exists && !error) { finish(result); return result; }
    std::filesystem::directory_iterator iterator{directory, error};
    if (error)
    {
        result.warning = "Reception history directory could not be read.";
        finish(result);
        return result;
    }
    std::vector<File> files;
    for (std::size_t visited = 0U; iterator != std::filesystem::directory_iterator{}; iterator.increment(error))
    {
        if (error) { break; }
        if (visited++ == directory_limit) { result.capped = true; break; }
        auto candidate = journal_file(*iterator);
        if (!candidate) { continue; }
        const auto type = iterator->symlink_status(error);
        if (error) { ++result.unreadable_files; error.clear(); continue; }
        if (!std::filesystem::is_regular_file(type)) { continue; }
        const auto bytes = iterator->file_size(error);
        if (error) { ++result.unreadable_files; error.clear(); continue; }
        if (bytes == 0U) { continue; } // ordinary empty launches never consume the file budget
        candidate->bytes = bytes;
        files.push_back(std::move(*candidate));
    }
    if (error) { result.warning = "Reception history directory could not be fully read."; }
    std::ranges::sort(files, [](const File& left, const File& right)
    {
        if (left.launched_at != right.launched_at) { return left.launched_at > right.launched_at; }
        if (left.identity != right.identity) { return left.identity > right.identity; }
        return left.backup < right.backup; // current file precedes its older rotation
    });
    if (files.size() > file_limit) { files.resize(file_limit); result.capped = true; }
    std::set<std::pair<std::string, std::uint64_t>> seen;
    result.observations.reserve(reception_history_capacity);
    for (const auto& file : files)
    {
        if (result.observations.size() == reception_history_capacity || result.bytes_read == total_bytes_limit)
        {
            result.capped = true;
            break;
        }
        auto bytes = std::min({file.bytes, file_bytes_limit, total_bytes_limit - result.bytes_read});
        const bool tail = bytes < file.bytes;
        if (tail)
        {
            result.capped = true;
            if (bytes <= 1U) { break; }
            --bytes; // the preceding-byte boundary probe is inside the same byte budget
        }
        const auto offset = file.bytes - bytes;
        if (offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()))
        {
            ++result.unreadable_files;
            continue;
        }
        std::ifstream input{file.path, std::ios::binary};
        if (!input) { ++result.unreadable_files; continue; }
        input.seekg(static_cast<std::streamoff>(offset - (tail ? 1U : 0U)));
        char preceding = '\n';
        if (tail)
        {
            if (!input.get(preceding)) { ++result.unreadable_files; continue; }
            ++result.bytes_read;
        }
        std::string buffer(static_cast<std::size_t>(bytes), '\0');
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        result.bytes_read += static_cast<std::uint64_t>(input.gcount());
        if (static_cast<std::size_t>(input.gcount()) != buffer.size()) { ++result.unreadable_files; continue; }
        ++result.files_read;
        std::size_t begin{};
        if (tail && preceding != '\n')
        {
            const auto first = buffer.find('\n');
            if (first == std::string::npos) { ++result.truncated_rows; continue; }
            begin = first + 1U;
            if (first != 0U) { ++result.truncated_rows; }
        }
        auto end = buffer.size();
        if (end != 0U && buffer.back() != '\n')
        {
            ++result.truncated_rows;
            const auto last = buffer.rfind('\n');
            if (last == std::string::npos || last < begin) { continue; }
            end = last + 1U;
        }
        while (end > begin)
        {
            if (result.observations.size() == reception_history_capacity) { result.capped = true; break; }
            const auto newline = end - 1U;
            const auto previous = newline == 0U ? std::string::npos : buffer.rfind('\n', newline - 1U);
            const auto start = previous == std::string::npos ? 0U : previous + 1U;
            if (start < begin) { break; }
            auto line = std::string_view{buffer}.substr(start, newline - start);
            end = start;
            if (line.ends_with('\r')) { line.remove_suffix(1U); }
            AleRxObservation observation{};
            std::uint64_t sequence{};
            if (line.size() > line_limit || !parse_row(line, sequence, observation)) { ++result.invalid_rows; continue; }
            if (!seen.emplace(file.launch, sequence).second) { ++result.duplicate_rows; continue; }
            result.observations.push_back(std::move(observation));
        }
    }
    finish(result);
    return result;
}

} // namespace modem_app::terminal
