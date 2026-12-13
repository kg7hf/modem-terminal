/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_settings_store.hpp"

#include "platform/file_io.hpp"

#include <array>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

constexpr std::string_view rx_settings = "modem-terminal recording v1\nrx\n";
constexpr std::string_view tx_settings = "modem-terminal recording v1\ntx\n";
constexpr std::string_view both_settings = "modem-terminal recording v1\nboth\n";

} // namespace

ModuleResult<RecordingDirection> load_recording_direction(const std::filesystem::path& path) noexcept
{
    if (path.empty())
    {
        return RecordingDirection::rx;
    }
    std::error_code error;
    const bool present = std::filesystem::exists(path, error);
    if (error)
    {
        return std::unexpected(ModuleStatus::failed);
    }
    if (!present)
    {
        return RecordingDirection::rx;
    }

    std::array<char, 64U> bytes{};
    const auto read = read_text_file(path, bytes);
    if (!read)
    {
        return std::unexpected(ModuleStatus::failed);
    }
    const std::string_view content{bytes.data(), read.value()};
    if (content == rx_settings)
    {
        return RecordingDirection::rx;
    }
    if (content == tx_settings)
    {
        return RecordingDirection::tx;
    }
    if (content == both_settings)
    {
        return RecordingDirection::both;
    }
    return std::unexpected(ModuleStatus::invalid);
}

ModuleStatus save_recording_direction(const std::filesystem::path& path, RecordingDirection direction) noexcept
{
    if (!valid_recording_direction(direction))
    {
        return ModuleStatus::invalid;
    }
    if (path.empty())
    {
        return ModuleStatus::ok;
    }
    if (path.has_parent_path())
    {
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
        {
            return ModuleStatus::failed;
        }
    }
    const auto content = direction == RecordingDirection::both ? both_settings : (direction == RecordingDirection::tx ? tx_settings : rx_settings);
    return write_text_file_atomic(path, content).is_ok() ? ModuleStatus::ok : ModuleStatus::failed;
}

} // namespace modem_app::terminal
