/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdint>

namespace modem_app::terminal
{

enum class RecordingDirection : std::uint8_t
{
    rx,
    tx,
    both
};

[[nodiscard]] constexpr bool valid_recording_direction(RecordingDirection direction) noexcept
{
    return direction == RecordingDirection::rx || direction == RecordingDirection::tx || direction == RecordingDirection::both;
}

[[nodiscard]] constexpr bool records_rx(RecordingDirection direction) noexcept
{
    return direction == RecordingDirection::rx || direction == RecordingDirection::both;
}

[[nodiscard]] constexpr bool records_tx(RecordingDirection direction) noexcept
{
    return direction == RecordingDirection::tx || direction == RecordingDirection::both;
}

} // namespace modem_app::terminal
