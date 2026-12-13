/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_panel_contract.hpp"

namespace modem_app::terminal
{

// Software levels belong to the host, not to a Settings dialog draft.
// Saving an older device draft must retain the latest applied levels.
struct AudioSoftwareLevels
{
    std::uint32_t rx{10000U};
    std::uint32_t tx{10000U};
};
// The host persists monitor volume and mute. Loading these values leaves
// monitor transport idle.
struct AudioMonitorPreferences
{
    std::uint8_t volume_percent{100U};
    bool muted{};
};
struct StoredAudioSettings
{
    AudioSettingsDraft settings{};
    AudioSoftwareLevels levels{};
    AudioMonitorPreferences monitor{};
};

// Device support is checked before Apply and again before native Start.
// Version 1 defaults RX/TX to unity. Versions 1 and 2 default the monitor to
// 100 percent and unmuted. Loading preserves the existing file.
[[nodiscard]] bool valid_audio_settings(const AudioSettingsDraft& draft) noexcept;
[[nodiscard]] ModuleResult<StoredAudioSettings> load_audio_settings(const std::filesystem::path& path);
[[nodiscard]] ModuleStatus save_audio_settings(const std::filesystem::path& path, const AudioSettingsDraft& draft, AudioSoftwareLevels levels = {},
                                               AudioMonitorPreferences monitor = {});

} // namespace modem_app::terminal
