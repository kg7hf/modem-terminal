/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "radio_control/icom/icom_civ.hpp"
#include "radio_control/radio.hpp"

namespace modem_app
{

// The words the operator reads for a radio-control state. The state itself, and the CI-V
// configuration, come from the radio-control library; this wording is the terminal's.
[[nodiscard]] inline const char* radio_control_description(radio_control::RadioControlState state) noexcept
{
    switch (state)
    {
    case radio_control::RadioControlState::disabled:
        return "CI-V disabled; manual/VOX keying.";
    case radio_control::RadioControlState::disconnected:
        return "IC-9100 configured; serial port opens on the first TX request.";
    case radio_control::RadioControlState::preparing:
        return "CI-V: preparing data input and checking TX acknowledgment.";
    case radio_control::RadioControlState::transmitting:
        return "CI-V: radio reports TX. Software TX limit: 5 minutes.";
    case radio_control::RadioControlState::restoring:
        return "CI-V: returning to RX and restoring data settings.";
    case radio_control::RadioControlState::receive:
        return "CI-V: radio reports RX; previous data settings restored.";
    case radio_control::RadioControlState::fault:
        return "CI-V operation failed. Inspect Modem/Terminal; Stop / Unkey before retry.";
    case radio_control::RadioControlState::unknown:
        return "WARNING: radio state unknown. Inhibit TX physically; try Stop / Unkey.";
    }

    return "Unknown radio-control state.";
}

} // namespace modem_app
