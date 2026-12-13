/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/amd_presets.hpp"

#include "shared/station/operator_tool_text.hpp"

#include "modem/m141/orderwire/ale_orderwire.hpp"
#include "platform/file_io.hpp"

#include <algorithm>
#include <array>
#include <iomanip>
#include <locale>
#include <sstream>

namespace modem_app::terminal
{
namespace
{

constexpr std::string_view version{"amd-presets-1"};
// 32 presets of a 63-byte quoted name and 90-character quoted text fit even
// when every byte needs a backslash escape; anything larger is not a presets
// file.
constexpr std::size_t maximum_presets_bytes = 16384U;

[[nodiscard]] bool valid_preset_name(const std::string& name) noexcept
{
    const bool blank = std::ranges::all_of(name, [](char byte) { return byte == ' '; });
    return !name.empty() && !blank && name.size() <= amd_preset_name_bytes &&
           detail::valid_operator_tool_text(name);
}

} // namespace

::modem::common::Status validate_amd_presets(std::span<const AmdPreset> presets) noexcept
{
    using ::modem::common::Status;
    using ::modem::common::StatusCode;
    if (presets.size() > amd_preset_capacity)
    {
        return {StatusCode::invalid_argument, "too many presets: the application limit is 32"};
    }
    for (std::size_t index = 0U; index < presets.size(); ++index)
    {
        const auto& preset = presets[index];
        if (!valid_preset_name(preset.name))
        {
            return {StatusCode::invalid_argument, "a preset name must be non-blank, at most 63 UTF-8 bytes, with no control characters"};
        }
        // The exact core validator decides the text; the empty check is the
        // 1..90 lower bound (the validator itself accepts empty).
        if (preset.text.empty() || !::modem::m141::ale_amd_text_valid(preset.text))
        {
            return {StatusCode::invalid_argument, "a preset text must be 1..90 characters from the AMD set (ASCII 0x20..0x5F, no lowercase)"};
        }
        for (std::size_t earlier = 0U; earlier < index; ++earlier)
        {
            if (presets[earlier].name == preset.name)
            {
                return {StatusCode::invalid_argument, "preset names must be unique"};
            }
        }
    }
    return Status::success();
}

::modem::common::Result<AmdPresets> load_amd_presets(const std::filesystem::path& path) noexcept
{
    // A missing file or an empty path is an empty list, never an error; a
    // filesystem error asking is an error, never a silently emptied list.
    std::error_code error;
    const bool present = std::filesystem::exists(path, error);
    if (error)
    {
        return ::modem::common::Status{::modem::common::StatusCode::io_error, "the AMD presets file could not be read"};
    }
    if (path.empty() || !present)
    {
        return AmdPresets{};
    }
    std::array<char, maximum_presets_bytes> buffer{};
    const auto loaded = read_text_file(path, buffer);
    if (!loaded)
    {
        return ::modem::common::Status{::modem::common::StatusCode::io_error, "the AMD presets file could not be read"};
    }
    std::istringstream input(std::string(buffer.data(), loaded.value()));
    input.imbue(std::locale::classic());
    std::string header;
    std::size_t count{};
    AmdPresets presets;
    const ::modem::common::Status malformed{::modem::common::StatusCode::invalid_configuration,
                                            "the AMD presets file is malformed; it was preserved unchanged"};
    if (!(input >> header) || header != version || !(input >> count) || count > amd_preset_capacity)
    {
        return malformed;
    }
    presets.reserve(count);
    for (std::size_t index = 0U; index < count; ++index)
    {
        AmdPreset preset;
        if (!(input >> std::quoted(preset.name) >> std::quoted(preset.text)))
        {
            return malformed;
        }
        presets.push_back(std::move(preset));
    }
    if ((input >> std::ws).peek() != std::char_traits<char>::eof() || !validate_amd_presets(presets).is_ok())
    {
        return malformed;
    }
    return presets;
}

::modem::common::Status save_amd_presets(const std::filesystem::path& path, std::span<const AmdPreset> presets) noexcept
{
    if (const auto validation = validate_amd_presets(presets); !validation.is_ok())
    {
        return validation; // one validation, one reason; nothing was written
    }
    if (path.empty())
    {
        return ::modem::common::Status::success();
    }
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << version << '\n' << presets.size() << '\n';
    for (const auto& preset : presets)
    {
        output << std::quoted(preset.name) << ' ' << std::quoted(preset.text) << '\n';
    }
    std::error_code error;
    if (path.has_parent_path())
    {
        // A bare configuration filename is valid and needs no directory.
        std::filesystem::create_directories(path.parent_path(), error);
    }
    const auto text = output.str();
    if (error || text.size() >= maximum_presets_bytes)
    {
        return {::modem::common::StatusCode::io_error, "the AMD presets file could not be written"};
    }
    return write_text_file_atomic(path, text);
}

} // namespace modem_app::terminal
