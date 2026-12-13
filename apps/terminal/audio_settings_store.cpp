/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_settings_store.hpp"

#include "platform/file_io.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace modem_app::terminal
{
namespace
{

constexpr std::string_view version{"audio-settings-3"};
constexpr std::string_view legacy_version_2{"audio-settings-2"};
constexpr std::string_view legacy_version_1{"audio-settings-1"};
constexpr std::size_t maximum_settings_bytes = 4096U;

template <typename Enum> bool enum_value(std::istream& input, Enum& value, Enum last)
{
    unsigned int number{};
    if (!(input >> number) || number > static_cast<unsigned int>(last))
    {
        return false;
    }
    value = static_cast<Enum>(number);
    return true;
}

bool valid_device(const AudioDeviceId& device) noexcept
{
    const auto end = std::ranges::find(device.value, '\0');
    return end != device.value.begin() && end != device.value.end() &&
           std::all_of(end, device.value.end(), [](char byte) { return byte == '\0'; });
}

bool valid_format(const AudioFormat& format) noexcept
{
    if (format.sample_rate_hz == 0U || format.channels == 0U || format.channels > audio_max_channels ||
        format.byte_order > AudioByteOrder::big_endian || format.bit_alignment > AudioBitAlignment::most_significant ||
        format.encoding > AudioEncoding::ieee_float || format.valid_bits == 0U || format.valid_bits > format.container_bits)
    {
        return false;
    }
    const auto container = format.container_bits;
    const bool allowed_width = format.encoding == AudioEncoding::ieee_float
        ? ((container == 32U || container == 64U) && format.valid_bits == container)
        : (container == 8U || container == 16U || container == 24U || container == 32U);
    const auto channel_end = format.channel_order.begin() + format.channels;
    return allowed_width &&
           std::all_of(format.channel_order.begin(), channel_end, [](AudioChannel channel) { return channel <= AudioChannel::side_right; }) &&
           std::all_of(channel_end, format.channel_order.end(), [](AudioChannel channel) { return channel == AudioChannel::unspecified; });
}

bool read_endpoint(std::istream& input, std::optional<AudioEndpointSelection>& selection)
{
    unsigned int present{};
    if (!(input >> present) || present > 1U)
    {
        return false;
    }
    if (present == 0U)
    {
        return true;
    }

    std::string device;
    AudioEndpointSelection endpoint;
    auto& format = endpoint.format;
    unsigned int container{}, bits{}, channels{};
    unsigned long long rate{};
    if (!(input >> std::quoted(device) >> rate) || device.size() >= endpoint.device.value.size() ||
        rate > std::numeric_limits<std::uint32_t>::max() ||
        !enum_value(input, format.encoding, AudioEncoding::ieee_float) || !enum_value(input, format.byte_order, AudioByteOrder::big_endian) ||
        !(input >> container >> bits) || container > 64U || bits > 64U ||
        !enum_value(input, format.bit_alignment, AudioBitAlignment::most_significant) ||
        !(input >> channels) || channels > audio_max_channels)
    {
        return false;
    }
    std::ranges::copy(device, endpoint.device.value.begin());
    format.sample_rate_hz = static_cast<std::uint32_t>(rate);
    format.container_bits = static_cast<std::uint8_t>(container);
    format.valid_bits = static_cast<std::uint8_t>(bits);
    format.channels = static_cast<std::uint8_t>(channels);
    for (auto& channel : format.channel_order)
    {
        if (!enum_value(input, channel, AudioChannel::side_right))
        {
            return false;
        }
    }
    selection = endpoint;
    return true;
}

bool read_level(std::istream& input, std::optional<AudioLevelSetting>& level)
{
    unsigned int present{};
    if (!(input >> present) || present > 1U)
    {
        return false;
    }
    if (present != 0U)
    {
        AudioLevelSetting setting;
        if (!enum_value(input, setting.unit, AudioLevelUnit::percent) || !(input >> setting.value))
        {
            return false;
        }
        level = setting;
    }
    return true;
}

void write_endpoint(std::ostream& output, const std::optional<AudioEndpointSelection>& selection)
{
    if (!selection)
    {
        output << "0\n";
        return;
    }
    const auto& format = selection->format;
    output << "1 " << std::quoted(selection->device.value.data()) << ' ' << format.sample_rate_hz << ' '
           << static_cast<unsigned int>(format.encoding) << ' ' << static_cast<unsigned int>(format.byte_order) << ' '
           << static_cast<unsigned int>(format.container_bits) << ' ' << static_cast<unsigned int>(format.valid_bits) << ' '
           << static_cast<unsigned int>(format.bit_alignment) << ' ' << static_cast<unsigned int>(format.channels);
    for (const auto channel : format.channel_order)
    {
        output << ' ' << static_cast<unsigned int>(channel);
    }
    output << '\n';
}

void write_level(std::ostream& output, const std::optional<AudioLevelSetting>& level)
{
    if (level)
    {
        output << "1 " << static_cast<unsigned int>(level->unit) << ' ' << level->value << '\n';
    }
    else
    {
        output << "0\n";
    }
}

} // namespace

bool valid_audio_settings(const AudioSettingsDraft& draft) noexcept
{
    const auto valid_level = [](const std::optional<AudioLevelSetting>& level)
    {
        return !level || (level->unit <= AudioLevelUnit::percent && std::isfinite(level->value) &&
                          (level->unit != AudioLevelUnit::percent || (level->value >= 0.0 && level->value <= 100.0)));
    };
    for (const auto* selection : {&draft.capture, &draft.playback, &draft.monitor})
    {
        if (*selection && (!valid_device((*selection)->device) || !valid_format((*selection)->format)))
        {
            return false;
        }
    }
    return (draft.source_kind == AudioSourceKind::file || (draft.source_kind == AudioSourceKind::device && draft.capture)) &&
           (!draft.capture_level || draft.capture) && (!draft.playback_level || draft.playback) &&
           valid_level(draft.capture_level) && valid_level(draft.playback_level) &&
           (!draft.playback || !draft.monitor || draft.playback->device != draft.monitor->device || draft.playback->format == draft.monitor->format);
}

ModuleResult<StoredAudioSettings> load_audio_settings(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return std::unexpected(ModuleStatus::empty);
    }
    std::error_code error;
    if (!std::filesystem::exists(path, error))
    {
        return std::unexpected(error ? ModuleStatus::failed : ModuleStatus::empty);
    }
    std::array<char, maximum_settings_bytes> buffer{};
    const auto loaded = read_text_file(path, buffer);
    if (!loaded)
    {
        return std::unexpected(ModuleStatus::failed);
    }
    std::istringstream input(std::string(buffer.data(), loaded.value()));
    input.imbue(std::locale::classic());
    std::string header;
    StoredAudioSettings stored;
    auto& draft = stored.settings;
    unsigned int monitor_volume{100U};
    unsigned int monitor_muted{0U};
    if (!(input >> header) || (header != version && header != legacy_version_2 && header != legacy_version_1) ||
        !enum_value(input, draft.source_kind, AudioSourceKind::device) ||
        !read_endpoint(input, draft.capture) || !read_endpoint(input, draft.playback) || !read_endpoint(input, draft.monitor) ||
        !read_level(input, draft.capture_level) || !read_level(input, draft.playback_level) ||
        (header != legacy_version_1 && (!(input >> stored.levels.rx >> stored.levels.tx) || stored.levels.rx > 10000U || stored.levels.tx > 10000U)) ||
        (header == version && (!(input >> monitor_volume >> monitor_muted) || monitor_volume > 100U || monitor_muted > 1U)) ||
        (input >> std::ws).peek() != std::char_traits<char>::eof() || !valid_audio_settings(draft))
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    stored.monitor.volume_percent = static_cast<std::uint8_t>(monitor_volume);
    stored.monitor.muted = monitor_muted != 0U;
    return stored;
}

ModuleStatus save_audio_settings(const std::filesystem::path& path, const AudioSettingsDraft& draft, AudioSoftwareLevels levels, AudioMonitorPreferences monitor)
{
    if (!valid_audio_settings(draft) || levels.rx > 10000U || levels.tx > 10000U || monitor.volume_percent > 100U)
    {
        return ModuleStatus::invalid;
    }
    if (path.empty())
    {
        return ModuleStatus::ok;
    }
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(std::numeric_limits<double>::max_digits10);
    output << version << '\n' << static_cast<unsigned int>(draft.source_kind) << '\n';
    write_endpoint(output, draft.capture);
    write_endpoint(output, draft.playback);
    write_endpoint(output, draft.monitor);
    write_level(output, draft.capture_level);
    write_level(output, draft.playback_level);
    output << levels.rx << ' ' << levels.tx << '\n';
    output << static_cast<unsigned int>(monitor.volume_percent) << ' ' << (monitor.muted ? 1U : 0U) << '\n';
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const auto text = output.str();
    return !error && text.size() < maximum_settings_bytes && write_text_file_atomic(path, text).is_ok()
        ? ModuleStatus::ok : ModuleStatus::failed;
}

} // namespace modem_app::terminal
