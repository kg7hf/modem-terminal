/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/settings_validator.hpp"

#include "modem/m141/words/ale_address.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace modem_app::station
{
namespace
{

// Field numbers of the wire reference, section 5.
namespace field
{
inline constexpr std::uint16_t schema = 1U;
inline constexpr std::uint16_t profile_id = 2U;
inline constexpr std::uint16_t profile_name = 3U;
inline constexpr std::uint16_t own = 4U;
inline constexpr std::uint16_t channel_id = 6U;
inline constexpr std::uint16_t channel_name = 7U;
inline constexpr std::uint16_t channel_frequency = 8U;
inline constexpr std::uint16_t group_id = 11U;
inline constexpr std::uint16_t group_name = 12U;
inline constexpr std::uint16_t group_members = 13U;
inline constexpr std::uint16_t group_dwell = 14U;
inline constexpr std::uint16_t selected_group = 17U;
inline constexpr std::uint16_t parked_tx = 18U;
inline constexpr std::uint16_t loss_policy = 23U;
inline constexpr std::uint16_t sounding_seconds = 19U;
inline constexpr std::uint16_t call_scan_seconds = 20U;
// 27 to 33 are the radio setup's fields on the embedded modem (ALE1 1.1), so
// the link timeout is the next one.
inline constexpr std::uint16_t link_timeout_seconds = 34U;
} // namespace field

// The sentences the operator sees. They are the ones the earlier profile and
// plan validators used.
inline constexpr const char* need_identity = "ALE profile needs a name and an individual address of 1-15 uppercase letters or digits";
inline constexpr const char* bad_schema = "The station settings record has an unsupported schema.";
inline constexpr const char* bad_profile_id = "The station settings profile ID is not valid.";
inline constexpr const char* bad_call_scan = "ALE call scan time must be from 5 to 60 seconds";
inline constexpr const char* bad_sounding = "ALE sounding duration must be from 5 to 60 seconds";
inline constexpr const char* bad_link_timeout = "Link timeout must be from 1 to 3600 seconds, or disabled";
inline constexpr const char* bad_loss_policy = "The station settings loss policy is not one of the defined values.";
inline constexpr const char* bad_park = "Enter a VFO B park frequency from 1.8 to 54 MHz";
inline constexpr const char* bad_channel = "ALE channels require unique IDs and a positive representable frequency in Hz";
inline constexpr const char* bad_group = "ALE scan lists require unique IDs and bounded membership and dwell";
inline constexpr const char* bad_member = "ALE scan list contains an invalid or duplicate channel reference";
inline constexpr const char* bad_selection = "Selected ALE channel or scan list does not exist";
inline constexpr const char* park_conflict = "VFO B park matches a channel in the selected scan group. Clear Scan for that channel or choose a different park frequency.";
inline constexpr const char* bad_frequency = "Use unique channel frequencies from 1.8 to 54 MHz.";
inline constexpr const char* repeated_name = "Use a different name for each network.";

// One row of the Unicode standard's table of well-formed UTF-8 (3-7): the
// lead bytes it covers, how long the sequence is, and the range of the second
// byte. Every later byte of a sequence is 0x80..0xBF. The rows are what keep
// out overlong forms, surrogates and anything above U+10FFFF.
struct Utf8Form
{
    unsigned char lead_low;
    unsigned char lead_high;
    std::size_t length;
    unsigned char second_low;
    unsigned char second_high;
};

constexpr std::array utf8_forms{
    Utf8Form{0x00U, 0x7FU, 1U, 0x00U, 0x00U}, Utf8Form{0xC2U, 0xDFU, 2U, 0x80U, 0xBFU}, Utf8Form{0xE0U, 0xE0U, 3U, 0xA0U, 0xBFU},
    Utf8Form{0xE1U, 0xECU, 3U, 0x80U, 0xBFU}, Utf8Form{0xEDU, 0xEDU, 3U, 0x80U, 0x9FU}, Utf8Form{0xEEU, 0xEFU, 3U, 0x80U, 0xBFU},
    Utf8Form{0xF0U, 0xF0U, 4U, 0x90U, 0xBFU}, Utf8Form{0xF1U, 0xF3U, 4U, 0x80U, 0xBFU}, Utf8Form{0xF4U, 0xF4U, 4U, 0x80U, 0x8FU},
};

// The number of bytes the UTF-8 sequence starting at text[index] occupies, or
// zero when it is not well formed.
[[nodiscard]] std::size_t utf8_sequence_length(std::string_view text, std::size_t index) noexcept
{
    const auto lead = static_cast<unsigned char>(text[index]);
    const auto form = std::ranges::find_if(utf8_forms, [lead](const Utf8Form& row) noexcept { return lead >= row.lead_low && lead <= row.lead_high; });
    if (form == utf8_forms.end() || index + form->length > text.size())
    {
        return 0U;
    }
    for (std::size_t offset = 1U; offset < form->length; ++offset)
    {
        const auto byte = static_cast<unsigned char>(text[index + offset]);
        const auto low = offset == 1U ? form->second_low : 0x80U;
        const auto high = offset == 1U ? form->second_high : 0xBFU;
        if (byte < low || byte > high)
        {
            return 0U;
        }
    }
    return form->length;
}

// A wire Name: 1..limit bytes, well-formed UTF-8, no U+0000..U+001F or U+007F,
// and not only ASCII spaces.
[[nodiscard]] bool valid_name_bytes(std::string_view text, std::size_t limit) noexcept
{
    if (text.empty() || text.size() > limit)
    {
        return false;
    }
    bool only_spaces = true;
    for (std::size_t index = 0U; index < text.size();)
    {
        const auto length = utf8_sequence_length(text, index);
        const auto first = static_cast<unsigned char>(text[index]);
        if (length == 0U || first < 0x20U || first == 0x7FU)
        {
            return false;
        }
        only_spaces = only_spaces && first == 0x20U;
        index += length;
    }
    return !only_spaces;
}

[[nodiscard]] bool valid_id(std::string_view id) noexcept
{
    return is_valid_id(id);
}

[[nodiscard]] bool in_station_range(std::uint64_t hertz) noexcept
{
    return hertz >= min_frequency_hz && hertz <= max_frequency_hz;
}

[[nodiscard]] bool valid_seconds(std::uint32_t seconds) noexcept
{
    return seconds >= min_duration_seconds && seconds <= max_duration_seconds;
}

[[nodiscard]] SettingsCheck refuse(std::uint16_t field_id, const char* reason, std::string_view element = {}, std::optional<std::size_t> member = std::nullopt) noexcept
{
    SettingsCheck check{};
    check.status = Status::invalid;
    check.reason = reason;
    FieldError error{};
    error.field = field_id;
    error.status = Status::invalid;
    // An element is an ID on the wire. An offending ID that breaks the ID
    // grammar cannot be encoded as one, so the field and member say where it is.
    Id id{};
    if (is_valid_id(element) && id.assign(element))
    {
        error.element = id;
    }
    if (member)
    {
        error.member = static_cast<std::uint8_t>(*member);
    }
    static_cast<void>(check.errors.push_back(error));
    return check;
}

[[nodiscard]] SettingsCheck accept() noexcept
{
    return {};
}

// The record's identity and the settings that need no table: schema, profile,
// own address, durations and the parked frequency.
[[nodiscard]] SettingsCheck check_scalars(const Settings& settings) noexcept
{
    if (settings.schema != settings_schema && settings.schema != settings_schema_without_link_timeout)
    {
        return refuse(field::schema, bad_schema);
    }
    // A schema 1 record has no place for the timeout, so it can only mean the
    // default. Any other value there would be lost by the first station or
    // file that stores the record.
    const auto timeout_limit = settings.schema == settings_schema ? max_link_timeout_seconds : default_link_timeout_seconds;
    const auto timeout_floor = settings.schema == settings_schema ? 0U : default_link_timeout_seconds;
    if (settings.link_timeout_seconds < timeout_floor || settings.link_timeout_seconds > timeout_limit)
    {
        return refuse(field::link_timeout_seconds, bad_link_timeout);
    }
    if (!valid_id(settings.profile_id.view()))
    {
        return refuse(field::profile_id, bad_profile_id);
    }
    if (!is_valid_name(settings.profile_name.view(), max_profile_name_bytes))
    {
        return refuse(field::profile_name, need_identity);
    }
    const auto own = settings.own.view();
    if (own.empty() || !std::ranges::all_of(own, ::modem::m141::ale_is_basic38_alnum))
    {
        return refuse(field::own, need_identity);
    }
    if (!valid_seconds(settings.call_scan_seconds))
    {
        return refuse(field::call_scan_seconds, bad_call_scan);
    }
    if (!valid_seconds(settings.sounding_seconds))
    {
        return refuse(field::sounding_seconds, bad_sounding);
    }
    if (settings.parked_tx_hz && !in_station_range(*settings.parked_tx_hz))
    {
        return refuse(field::parked_tx, bad_park);
    }
    // Unconfigured (0) is a valid record locally; a remote station refuses to
    // activate while it holds it. Any other value is not a defined policy.
    if (static_cast<std::uint8_t>(settings.loss_policy) > static_cast<std::uint8_t>(LossPolicy::stop_ale))
    {
        return refuse(field::loss_policy, bad_loss_policy);
    }
    return accept();
}

[[nodiscard]] SettingsCheck check_channels(std::span<const Channel> channels) noexcept
{
    for (std::size_t index = 0U; index < channels.size(); ++index)
    {
        const auto& channel = channels[index];
        const auto previous = channels.first(index);
        if (!valid_id(channel.id.view()) || std::ranges::any_of(previous, [&channel](const Channel& other) noexcept { return other.id == channel.id; }))
        {
            return refuse(field::channel_id, bad_channel, channel.id.view(), index);
        }
        if (!is_valid_name(channel.name.view(), max_name_bytes))
        {
            return refuse(field::channel_name, bad_channel, channel.id.view(), index);
        }
        if (channel.frequency_hz == 0U)
        {
            return refuse(field::channel_frequency, bad_channel, channel.id.view(), index);
        }
    }
    return accept();
}

// One group's members: indices into the channel table, each used once.
[[nodiscard]] bool members_valid(const Group& group, std::size_t channel_count) noexcept
{
    const auto members = group.channel_indices.values();
    for (std::size_t position = 0U; position < members.size(); ++position)
    {
        const auto previous = members.first(position);
        if (members[position] >= channel_count || std::ranges::find(previous, members[position]) != previous.end())
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] SettingsCheck check_groups(std::span<const Group> groups, std::size_t channel_count) noexcept
{
    for (std::size_t index = 0U; index < groups.size(); ++index)
    {
        const auto& group = groups[index];
        const auto previous = groups.first(index);
        if (!valid_id(group.id.view()) || std::ranges::any_of(previous, [&group](const Group& other) noexcept { return other.id == group.id; }))
        {
            return refuse(field::group_id, bad_group, group.id.view(), index);
        }
        if (!is_valid_name(group.name.view(), max_name_bytes))
        {
            return refuse(field::group_name, bad_group, group.id.view(), index);
        }
        if (group.dwell_ms < min_dwell_ms || group.dwell_ms > max_dwell_ms)
        {
            return refuse(field::group_dwell, bad_group, group.id.view(), index);
        }
        if (!members_valid(group, channel_count))
        {
            return refuse(field::group_members, bad_member, group.id.view(), index);
        }
    }
    return accept();
}

// The selected group exists, and the parked frequency is not one of its channels.
[[nodiscard]] SettingsCheck check_selection(const Settings& settings) noexcept
{
    if (!settings.selected_group)
    {
        return accept();
    }
    const auto groups = settings.groups.values();
    if (*settings.selected_group >= groups.size())
    {
        return refuse(field::selected_group, bad_selection);
    }
    const auto& selected = groups[*settings.selected_group];
    const auto channels = settings.channels.values();
    if (settings.parked_tx_hz && std::ranges::any_of(selected.channel_indices.values(), [&](std::uint8_t member) noexcept { return channels[member].frequency_hz == *settings.parked_tx_hz; }))
    {
        return refuse(field::parked_tx, park_conflict, selected.id.view(), *settings.selected_group);
    }
    return accept();
}

// What the standalone station adds: one range, every frequency used once and
// a different name for each group.
[[nodiscard]] SettingsCheck check_standalone(const Settings& settings) noexcept
{
    const auto channels = settings.channels.values();
    for (std::size_t index = 0U; index < channels.size(); ++index)
    {
        const auto frequency = channels[index].frequency_hz;
        const auto previous = channels.first(index);
        if (!in_station_range(frequency) || std::ranges::any_of(previous, [frequency](const Channel& other) noexcept { return other.frequency_hz == frequency; }))
        {
            return refuse(field::channel_frequency, bad_frequency, channels[index].id.view(), index);
        }
    }
    const auto groups = settings.groups.values();
    for (std::size_t index = 0U; index < groups.size(); ++index)
    {
        const auto previous = groups.first(index);
        if (std::ranges::any_of(previous, [&groups, index](const Group& other) noexcept { return other.name == groups[index].name; }))
        {
            return refuse(field::group_name, repeated_name, groups[index].id.view(), index);
        }
    }
    return accept();
}

} // namespace

bool is_valid_name(std::string_view text, std::size_t limit) noexcept
{
    return valid_name_bytes(text, limit);
}

bool is_valid_id(std::string_view text) noexcept
{
    return !text.empty() && text.size() <= max_id_bytes &&
           std::ranges::all_of(text,
                               [](char character) noexcept
                               {
                                   return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '_' ||
                                          character == '-' || character == '.';
                               });
}

SettingsCheck validate_settings(const Settings& settings) noexcept
{
    // The order is the order the standalone profile and plan validators used,
    // so a record with several faults reports the same one as before.
    if (auto check = check_scalars(settings); !check.ok())
    {
        return check;
    }
    if (auto check = check_channels(settings.channels.values()); !check.ok())
    {
        return check;
    }
    if (auto check = check_groups(settings.groups.values(), settings.channels.size()); !check.ok())
    {
        return check;
    }
    if (auto check = check_selection(settings); !check.ok())
    {
        return check;
    }
    return check_standalone(settings);
}

} // namespace modem_app::station
