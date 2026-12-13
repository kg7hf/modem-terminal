/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_panel_contract.hpp"
#include "recording_direction.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace modem_app::terminal
{

// The captured source and configured modem output are independently scoped.
// Only the paths for the requested directions are used.
struct RecordingStartRequest
{
    RecordingDirection direction{RecordingDirection::rx};
    AudioSourceStamp rx_source{};
    std::uint64_t tx_stream{};
    std::filesystem::path rx_path{};
    std::filesystem::path tx_path{};
};

struct RecordingPanelSnapshot
{
    std::uint64_t revision{};
    AudioSourceStamp rx_source{};
    std::string rx_source_name{};
    std::optional<AudioFormat> rx_format{};
    std::uint64_t tx_stream{};
    std::string tx_source_name{};
    std::optional<AudioFormat> tx_format{};
    // Each file owns its admitted format and final result, which remain
    // visible when the live Audio configuration changes.
    AudioRecordingSnapshot rx{};
    AudioRecordingSnapshot tx{};
    std::optional<std::filesystem::path> timing_path{};
    std::string timing_detail{};
    std::array<AudioActionState, 3U> start_actions{};
    AudioActionState stop{};
    bool collection_open{};
    RecordingDirection direction{RecordingDirection::rx};
    AudioActionState apply_settings{};
    std::string settings_warning{};

    [[nodiscard]] const AudioActionState& start(RecordingDirection selected) const noexcept { return start_actions[static_cast<std::size_t>(selected)]; }
};

// Commands admit a copied request; the outcome arrives in a later snapshot.
struct RecordingPanelCommands
{
    std::function<AudioActionResult(const RecordingStartRequest&)> start{};
    std::function<AudioActionResult()> stop{};
    std::function<AudioActionResult(RecordingDirection)> set_direction{};
};

} // namespace modem_app::terminal
