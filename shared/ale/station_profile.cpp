/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/station_profile.hpp"

#include "modem/m141/modulation/ale_tx_render.hpp"

#include "modem/m141/words/ale_address.hpp"
#include "platform/file_io.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <charconv>
#include <span>
#include <string_view>
#include <utility>

namespace modem_app
{
namespace
{
using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

constexpr std::string_view profile_format = "modem-ale-station";
constexpr std::string_view profile_version = "1";
constexpr std::string_view profile_version_metadata = "2";
constexpr std::string_view profile_version_groups = "3";
constexpr std::string_view profile_version_radio = "4";
constexpr std::string_view profile_version_sounding = "5";
constexpr std::string_view profile_version_call_scan = "6";
// Worst-case encoded sizes include fixed keys, separators and decimal fields.
// A validated profile therefore fits the one reserved host serialization buffer.
static_assert(2048U + ale_profile_max_channels * (ale_profile_max_id_bytes + ale_profile_max_name_bytes + 64U) +
                  ale_profile_max_scan_lists * (ale_profile_max_id_bytes + ale_profile_max_name_bytes + 64U + ale_profile_max_channels * (ale_profile_max_id_bytes + 1U)) <
              ale_profile_max_file_bytes);

[[nodiscard]] Status invalid(const char* reason) noexcept
{
    return {StatusCode::invalid_configuration, reason};
}

[[nodiscard]] bool valid_text(std::string_view text, std::size_t limit, bool allow_empty = false) noexcept
{
    return (allow_empty || !text.empty()) && text.size() <= limit && std::ranges::all_of(text, [](unsigned char character) noexcept { return character >= 0x20U && character != 0x7FU; });
}

[[nodiscard]] bool valid_id(std::string_view id, bool allow_empty = false) noexcept
{
    return (allow_empty || !id.empty()) && id.size() <= ale_profile_max_id_bytes &&
           std::ranges::all_of(id,
                               [](char character) noexcept
                               {
                                   return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '_' ||
                                          character == '-' || character == '.';
                               });
}

template <typename Integer> [[nodiscard]] bool parse_integer(std::string_view text, Integer& value) noexcept
{
    if (text.empty())
    {
        return false;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

[[nodiscard]] bool parse_bool(std::string_view text, bool& value) noexcept
{
    if (text != "true" && text != "false")
    {
        return false;
    }
    value = text == "true";
    return true;
}

template <typename Records> [[nodiscard]] bool contains_id(const Records& records, std::string_view id) noexcept
{
    return std::ranges::any_of(records, [id](const auto& record) noexcept { return record.id == id; });
}

[[nodiscard]] Result<std::size_t> split_fields(std::string_view text, std::span<std::string_view> fields) noexcept
{
    std::size_t count = 0U;
    for (;;)
    {
        if (count == fields.size())
        {
            return invalid("Too many fields in ALE profile record");
        }
        const auto end = text.find('\t');
        fields[count++] = text.substr(0U, end);
        if (end == std::string_view::npos)
        {
            return count;
        }
        text.remove_prefix(end + 1U);
    }
}

[[nodiscard]] Status parse_channel(std::string_view text, AleStationProfile& profile) noexcept
{
    if (profile.channels.size() == ale_profile_max_channels)
    {
        return invalid("Too many ALE channels");
    }
    std::array<std::string_view, 6U> fields{};
    const auto count = split_fields(text, fields);
    if (!count || count.value() != fields.size() || !valid_id(fields[0]) || !valid_text(fields[1], ale_profile_max_name_bytes))
    {
        return invalid("Invalid ALE channel record");
    }
    if (fields[3] != "USB")
    {
        return {StatusCode::unavailable, "Only USB ALE channel mode is supported"};
    }
    AleChannelProfile channel{};
    if (!parse_integer(fields[2], channel.frequency_hz) || !parse_bool(fields[4], channel.receive_permitted) || !parse_bool(fields[5], channel.transmit_permitted))
    {
        return invalid("Invalid ALE channel frequency or permissions");
    }
    channel.id = fields[0];
    channel.name = fields[1];
    profile.channels.push_back(std::move(channel));
    return Status::success();
}

[[nodiscard]] Status parse_scan_list(std::string_view text, AleStationProfile& profile, bool explicit_group) noexcept
{
    if (profile.scan_lists.size() == ale_profile_max_scan_lists)
    {
        return invalid("Too many ALE scan lists");
    }
    const std::size_t first_channel = explicit_group ? 5U : 3U;
    std::array<std::string_view, ale_profile_max_channels + 5U> fields{};
    const auto count = split_fields(text, fields);
    const auto required_fields = explicit_group ? first_channel : first_channel + 1U;
    if (!count || count.value() < required_fields || count.value() - first_channel > ale_profile_max_channels ||
        !valid_id(fields[0]) || !valid_text(fields[1], ale_profile_max_name_bytes))
    {
        return invalid("Invalid ALE scan-list record");
    }
    AleScanListProfile list{};
    if (!parse_integer(fields[2], list.dwell_ms))
    {
        return invalid("Invalid ALE scan dwell");
    }
    list.id = fields[0];
    list.name = fields[1];
    if (explicit_group)
    {
        AleScanListPolicy policy;
        if (!parse_bool(fields[3], policy.transmit_permitted) || !parse_bool(fields[4], policy.sounding_permitted))
        {
            return invalid("Invalid ALE scan group permissions");
        }
        list.group_policy = policy;
    }
    for (const auto id : std::span{fields}.subspan(first_channel, count.value() - first_channel))
    {
        if (!valid_id(id))
        {
            return invalid("Invalid ALE scan channel reference");
        }
        list.channel_ids.emplace_back(id);
    }
    profile.scan_lists.push_back(std::move(list));
    return Status::success();
}

struct TextField
{
    std::string_view key;
    std::string AleStationProfile::* member;
    std::size_t limit;
};
constexpr std::array text_fields{
    TextField{"name", &AleStationProfile::name, ale_profile_max_name_bytes},
    TextField{"own_address", &AleStationProfile::own_address, ale_max_address_characters},
    TextField{"input_identity", &AleStationProfile::input_identity, ale_profile_max_binding_bytes},
    TextField{"radio_identity", &AleStationProfile::radio_identity, ale_profile_max_binding_bytes},
    TextField{"selected_channel_id", &AleStationProfile::selected_channel_id, ale_profile_max_id_bytes},
    TextField{"selected_scan_list_id", &AleStationProfile::selected_scan_list_id, ale_profile_max_id_bytes},
};
constexpr std::array other_fields{"format", "version", "source_kind", "channel_count", "scan_list_count"};

struct ParseState
{
    AleStationProfile profile{};
    std::bitset<text_fields.size() + other_fields.size()> seen{};
    std::size_t channels{};
    std::size_t scan_lists{};
    std::string_view version;
};

[[nodiscard]] Status parse_scalar(std::string_view key, std::string_view value, ParseState& state) noexcept
{
    if (key == "call_scan_duration_s")
    {
        std::uint32_t duration{};
        if (state.profile.call_scan_duration_s || !parse_integer(value, duration))
        {
            return invalid("Duplicate or invalid ALE call scan time");
        }
        state.profile.call_scan_duration_s = duration;
        return Status::success();
    }
    if (key == "sounding_duration_s")
    {
        std::uint32_t duration{};
        if (state.profile.sounding_duration_s || !parse_integer(value, duration))
        {
            return invalid("Duplicate or invalid ALE sounding duration");
        }
        state.profile.sounding_duration_s = duration;
        return Status::success();
    }
    if (key == "radio_policy")
    {
        std::array<std::string_view, 3U> fields{};
        const auto count = split_fields(value, fields);
        AleRadioOperatingPolicy policy{};
        std::uint64_t park{};
        if (state.profile.radio_policy || !count || count.value() != fields.size() ||
            !parse_integer(fields[0], park) || !parse_bool(fields[1], policy.use_tuner_for_tx) ||
            !parse_integer(fields[2], policy.tune_hold_ms))
        {
            return invalid("Duplicate or invalid ALE radio policy");
        }
        if (park != 0U)
        {
            policy.parked_vfo_b_hz = park;
        }
        state.profile.radio_policy = policy;
        return Status::success();
    }
    if (key == "declared_frequency_hz")
    {
        std::uint64_t frequency{};
        if (state.profile.declared_frequency_hz || !parse_integer(value, frequency) || frequency == 0U)
        {
            return invalid("Duplicate or invalid declared recording frequency");
        }
        state.profile.declared_frequency_hz = frequency;
        return Status::success();
    }
    for (std::size_t index = 0U; index < text_fields.size(); ++index)
    {
        const auto& field = text_fields[index];
        if (key == field.key)
        {
            if (state.seen.test(index) || !valid_text(value, field.limit, true))
            {
                return invalid("Duplicate or invalid ALE profile text field");
            }
            state.seen.set(index);
            state.profile.*field.member = value;
            return Status::success();
        }
    }
    for (std::size_t index = 0U; index < other_fields.size(); ++index)
    {
        if (key != other_fields[index])
        {
            continue;
        }
        if (state.seen.test(text_fields.size() + index))
        {
            return invalid("Duplicate ALE profile field");
        }
        state.seen.set(text_fields.size() + index);
        if (key == "format")
        {
            return value == profile_format ? Status::success() : invalid("Not a native ALE station profile");
        }
        if (key == "version")
        {
            if (value != profile_version && value != profile_version_metadata && value != profile_version_groups && value != profile_version_radio &&
                value != profile_version_sounding && value != profile_version_call_scan)
            {
                return Status{StatusCode::unavailable, "Unsupported ALE station profile version"};
            }
            state.version = value;
            return Status::success();
        }
        if (key == "source_kind")
        {
            if (value != "replay" && value != "live")
            {
                return {StatusCode::unavailable, "Unsupported ALE input source kind"};
            }
            state.profile.source_kind = value == "replay" ? AleSourceKind::replay : AleSourceKind::live;
            return Status::success();
        }
        if (key == "channel_count")
        {
            return parse_integer(value, state.channels) && state.channels <= ale_profile_max_channels ? Status::success() : invalid("Invalid ALE channel count");
        }
        return parse_integer(value, state.scan_lists) && state.scan_lists <= ale_profile_max_scan_lists ? Status::success() : invalid("Invalid ALE scan-list count");
    }
    return {StatusCode::unavailable, "Unsupported ALE station profile field or policy"};
}

// 50K view: A versioned native profile is an all-or-nothing host value.
// Detailed view: Every scalar is required exactly once. Explicit record counts
// detect a file truncated between records; per-record limits bound all ownership.
// 5th-grade view: Read the whole settings sheet before replacing the old one.
[[nodiscard]] Result<AleStationProfile> parse_profile(std::string_view text) noexcept
{
    ParseState state{};
    while (!text.empty())
    {
        const auto end = text.find('\n');
        auto line = text.substr(0U, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1U);
        if (!line.empty() && line.back() == '\r')
        {
            line.remove_suffix(1U);
        }
        const auto separator = line.find('=');
        if (separator == std::string_view::npos)
        {
            return invalid("Malformed ALE station profile line");
        }
        const auto key = line.substr(0U, separator);
        const auto value = line.substr(separator + 1U);
        Status result{};
        if (key == "channel")
        {
            result = parse_channel(value, state.profile);
        }
        else if (key == "scan_list" || key == "scan_group")
        {
            result = parse_scan_list(value, state.profile, key == "scan_group");
        }
        else
        {
            result = parse_scalar(key, value, state);
        }
        if (!result.is_ok())
        {
            return result;
        }
    }
    if (!state.seen.all() || state.channels != state.profile.channels.size() || state.scan_lists != state.profile.scan_lists.size())
    {
        return invalid("ALE profile fields or records are missing");
    }
    const auto has_metadata = state.profile.declared_frequency_hz.has_value();
    if ((state.version == profile_version && has_metadata) ||
        (state.version == profile_version_metadata && !has_metadata))
    {
        return invalid("Declared recording frequency does not match the profile version");
    }
    const bool has_group_policy = std::ranges::any_of(state.profile.scan_lists, [](const auto& list) { return list.group_policy.has_value(); });
    const bool call_scan_version = state.version == profile_version_call_scan;
    if (state.profile.call_scan_duration_s.has_value() != call_scan_version)
    {
        return invalid("ALE call scan time does not match the profile version");
    }
    if (!call_scan_version && state.profile.sounding_duration_s.has_value() != (state.version == profile_version_sounding))
    {
        return invalid("ALE sounding duration does not match the profile version");
    }
    if (!call_scan_version && state.version != profile_version_sounding &&
        ((state.version != profile_version_radio && has_group_policy != (state.version == profile_version_groups)) ||
         (state.profile.radio_policy.has_value() != (state.version == profile_version_radio))))
    {
        return invalid("ALE policies do not match the profile version");
    }
    const auto valid = validate_ale_station_profile(state.profile);
    if (!valid.is_ok())
    {
        return valid;
    }
    return std::move(state.profile);
}

void append_field(std::string& text, std::string_view key, std::string_view value)
{
    text.append(key).append("=").append(value).append("\n");
}

[[nodiscard]] std::string serialize_profile(const AleStationProfile& profile)
{
    std::string text{};
    text.reserve(ale_profile_max_file_bytes);
    append_field(text, "format", profile_format);
    const bool has_group_policy = std::ranges::any_of(profile.scan_lists, [](const auto& list) { return list.group_policy.has_value(); });
    const auto legacy_version = profile.declared_frequency_hz ? profile_version_metadata : profile_version;
    append_field(text, "version", profile.call_scan_duration_s ? profile_version_call_scan :
        profile.sounding_duration_s ? profile_version_sounding : profile.radio_policy ? profile_version_radio :
        has_group_policy ? profile_version_groups : legacy_version);
    if (profile.call_scan_duration_s)
    {
        append_field(text, "call_scan_duration_s", std::to_string(*profile.call_scan_duration_s));
    }
    if (profile.sounding_duration_s)
    {
        append_field(text, "sounding_duration_s", std::to_string(*profile.sounding_duration_s));
    }
    if (profile.radio_policy)
    {
        const auto& policy = *profile.radio_policy;
        append_field(text, "radio_policy", std::to_string(policy.parked_vfo_b_hz.value_or(0U)) + "\t" +
            (policy.use_tuner_for_tx ? "true" : "false") + "\t" + std::to_string(policy.tune_hold_ms));
    }
    for (const auto& field : text_fields)
    {
        append_field(text, field.key, profile.*field.member);
    }
    append_field(text, "source_kind", profile.source_kind == AleSourceKind::replay ? "replay" : "live");
    if (profile.declared_frequency_hz)
    {
        append_field(text, "declared_frequency_hz", std::to_string(*profile.declared_frequency_hz));
    }
    append_field(text, "channel_count", std::to_string(profile.channels.size()));
    append_field(text, "scan_list_count", std::to_string(profile.scan_lists.size()));
    for (const auto& channel : profile.channels)
    {
        text.append("channel=").append(channel.id).append("\t").append(channel.name).append("\t").append(std::to_string(channel.frequency_hz));
        text.append("\tUSB\t").append(channel.receive_permitted ? "true" : "false").append("\t").append(channel.transmit_permitted ? "true" : "false").append("\n");
    }
    for (const auto& list : profile.scan_lists)
    {
        text.append(list.group_policy ? "scan_group=" : "scan_list=").append(list.id).append("\t").append(list.name).append("\t").append(std::to_string(list.dwell_ms));
        if (list.group_policy)
        {
            text.append("\t").append(list.group_policy->transmit_permitted ? "true" : "false");
            text.append("\t").append(list.group_policy->sounding_permitted ? "true" : "false");
        }
        for (const auto& id : list.channel_ids)
        {
            text.append("\t").append(id);
        }
        text.append("\n");
    }
    return text;
}
} // namespace

Status validate_ale_station_profile(const AleStationProfile& profile) noexcept
{
    if (!valid_text(profile.name, ale_profile_max_name_bytes) || profile.own_address.empty() || profile.own_address.size() > ale_max_address_characters ||
        !std::ranges::all_of(profile.own_address, ::modem::m141::ale_is_basic38_alnum))
    {
        return invalid("ALE profile needs a name and an individual address of 1-15 uppercase letters or digits");
    }
    if (profile.source_kind != AleSourceKind::replay && profile.source_kind != AleSourceKind::live)
    {
        return {StatusCode::unavailable, "Unsupported ALE input source kind"};
    }
    if (profile.call_scan_duration_s && !::modem::m141::valid_ale_call_scan_duration_s(*profile.call_scan_duration_s))
    {
        return invalid("ALE call scan time must be from 5 to 60 seconds");
    }
    if (profile.sounding_duration_s && (*profile.sounding_duration_s < ::modem::m141::ale_min_sounding_duration_s || *profile.sounding_duration_s > ::modem::m141::ale_max_sounding_duration_s))
    {
        return invalid("ALE sounding duration must be from 5 to 60 seconds");
    }
    if (profile.declared_frequency_hz && *profile.declared_frequency_hz == 0U)
    {
        return invalid("Declared recording frequency must be positive");
    }
    if (!valid_text(profile.input_identity, ale_profile_max_binding_bytes, true) || !valid_text(profile.radio_identity, ale_profile_max_binding_bytes, true) ||
        !valid_id(profile.selected_channel_id, true) || !valid_id(profile.selected_scan_list_id, true) || profile.channels.size() > ale_profile_max_channels ||
        profile.scan_lists.size() > ale_profile_max_scan_lists)
    {
        return invalid("Invalid or oversized ALE profile bindings or collections");
    }
    if (profile.radio_policy)
    {
        const auto hold_ms = profile.radio_policy->tune_hold_ms;
        if (hold_ms < 1000U || hold_ms > 20000U || hold_ms % 1000U != 0U)
        {
            return invalid("The legacy tune hold must be a whole number of seconds from 1 to 20");
        }
    }
    const auto park_hz = profile.radio_policy ? profile.radio_policy->parked_vfo_b_hz : std::nullopt;
    if (park_hz && (*park_hz < 1'800'000U || *park_hz > 54'000'000U))
    {
        return invalid("Enter a VFO B park frequency from 1.8 to 54 MHz");
    }
    for (std::size_t index = 0U; index < profile.channels.size(); ++index)
    {
        const auto& channel = profile.channels[index];
        if (!valid_id(channel.id) || !valid_text(channel.name, ale_profile_max_name_bytes) || channel.frequency_hz == 0U || channel.frequency_hz > ale_profile_max_frequency_hz ||
            contains_id(std::span{profile.channels}.first(index), channel.id))
        {
            return invalid("ALE channels require unique IDs and a positive representable frequency in Hz");
        }
        if (channel.mode != AleChannelMode::usb)
        {
            return {StatusCode::unavailable, "Only USB ALE channel mode is supported"};
        }
    }
    for (std::size_t index = 0U; index < profile.scan_lists.size(); ++index)
    {
        const auto& list = profile.scan_lists[index];
        if (!valid_id(list.id) || !valid_text(list.name, ale_profile_max_name_bytes) ||
            (list.channel_ids.empty() && !list.group_policy) || list.channel_ids.size() > ale_profile_max_channels || list.dwell_ms == 0U ||
            list.dwell_ms > ale_profile_max_dwell_ms || contains_id(std::span{profile.scan_lists}.first(index), list.id))
        {
            return invalid("ALE scan lists require unique IDs and bounded membership and dwell");
        }
        for (std::size_t member = 0U; member < list.channel_ids.size(); ++member)
        {
            const auto& id = list.channel_ids[member];
            const auto previous = std::span{list.channel_ids}.first(member);
            if (!valid_id(id) || !contains_id(profile.channels, id) || std::ranges::find(previous, id) != previous.end())
            {
                return invalid("ALE scan list contains an invalid or duplicate channel reference");
            }
        }
    }
    const auto selected_list = std::ranges::find(profile.scan_lists, profile.selected_scan_list_id, &AleScanListProfile::id);
    if ((!profile.selected_channel_id.empty() && !contains_id(profile.channels, profile.selected_channel_id)) ||
        (!profile.selected_scan_list_id.empty() && selected_list == profile.scan_lists.end()))
    {
        return invalid("Selected ALE channel or scan list does not exist");
    }
    if (park_hz && selected_list != profile.scan_lists.end() &&
        std::ranges::any_of(profile.channels, [&](const auto& channel)
        {
            return channel.frequency_hz == *park_hz &&
                   std::ranges::find(selected_list->channel_ids, channel.id) != selected_list->channel_ids.end();
        }))
    {
        return invalid("VFO B park matches a channel in the selected scan group. Clear Scan for that channel or choose a different park frequency.");
    }
    return Status::success();
}

Result<AleStationProfile> load_ale_station_profile(const std::filesystem::path& path) noexcept
{
    std::vector<char> text(ale_profile_max_file_bytes);
    const auto read = read_text_file(path, text);
    if (!read)
    {
        return read.error();
    }
    return parse_profile(std::string_view{text.data(), read.value()});
}

Status save_ale_station_profile(const std::filesystem::path& path, const AleStationProfile& profile) noexcept
{
    const auto valid = validate_ale_station_profile(profile);
    if (!valid.is_ok())
    {
        return valid;
    }
    const auto text = serialize_profile(profile);
    if (text.size() > ale_profile_max_file_bytes)
    {
        return {StatusCode::buffer_too_small, "ALE station profile exceeds its file size limit"};
    }
    return write_text_file_atomic(path, text);
}

} // namespace modem_app
