/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem_backend_store.hpp"
#include "modem_panel_contract.hpp"
#include "station_runtime.hpp"

namespace modem_app::terminal
{
// Pure presentation: copied provider state plus PC preferences, with no provider calls.
[[nodiscard]] ModemPanelSnapshot make_modem_panel(const std::optional<RemoteStationView>& remote, const ModemBackendSettings& saved,
                                                bool embedded, bool offered, std::string_view detail, std::string_view receive_fault);
// Retains the existing change-detection semantics; settings_error is published separately.
[[nodiscard]] std::string modem_panel_key(const ModemPanelSnapshot& panel);
} // namespace modem_app::terminal
