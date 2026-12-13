/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Each portable engine header is included first in a translation unit of its
// own kind here, so it cannot lean on an include that some other file happened
// to bring in. The checks below are what lets a host give the engine its
// storage and lets an embedded build place it without a heap.
#include "shared/station/settings_validator.hpp"

#include "shared/station/station_engine.hpp"

#include "modem/m141/modulation/ale_tx_render.hpp"

#include <type_traits>

namespace modem_app::station
{

// The engine is one owner's object: it is neither copied nor moved.
static_assert(!std::is_copy_constructible_v<Engine>);
static_assert(!std::is_move_constructible_v<Engine>);
static_assert(std::is_nothrow_destructible_v<Engine>);

// What the engine shows and hears is a plain value a host can queue.
static_assert(std::is_trivially_copyable_v<EngineView>);
static_assert(std::is_trivially_copyable_v<ExchangeNotice>);
static_assert(std::is_trivially_copyable_v<CommandResult>);
static_assert(std::is_trivially_copyable_v<SettingsCheck>);

// The transmit storage is plain spans: the caller owns the memory.
static_assert(std::is_trivially_copyable_v<::modem::m141::AleTxStorage>);
static_assert(::modem::m141::ale_tx_max_samples == ::modem::m141::ale_tx_max_symbols * ::modem::m141::ale_samples_per_symbol);

} // namespace modem_app::station
