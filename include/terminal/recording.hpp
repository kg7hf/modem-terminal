/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"

#include <string_view>

namespace modem_app::terminal
{

struct RecordingProgress
{
    std::uint64_t committed_frames{};
    ModuleStatus fault{ModuleStatus::ok};
};

// A single active Audio subscription. Configuration is inert and rejects
// unsupported representations. Start acquires a new file without replacing
// an existing file. Submit copies an entire contiguous block or returns busy
// without accepting any of it. Stop closes admission, drains accepted blocks
// and finalizes the file. The host ends this recording at a source gap and
// reports the finalized prefix as partial.
class Recording
{
public:
    [[nodiscard]] virtual ModuleStatus configure(std::string_view absolute_utf8_path, AudioSourceStamp source, const AudioFormat& format) noexcept = 0;
    [[nodiscard]] virtual ModuleStatus submit(const AudioBlockInfo& block, std::span<const std::byte> bytes) noexcept = 0;
    [[nodiscard]] virtual RecordingProgress progress() const noexcept = 0;

protected:
    ~Recording() = default;
};

} // namespace modem_app::terminal
