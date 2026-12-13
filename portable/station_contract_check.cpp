/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Each portable header is included first in a translation unit of its own
// kind here, so it cannot lean on an include that some other file happened
// to bring in. The properties checked below are what lets a provider or an
// endpoint copy these records into fixed queue slots.
#include "shared/station/ale_result_reservations.hpp"

#include "shared/station/ale_contract.hpp"

#include <type_traits>

namespace modem_app::station
{

static_assert(std::is_trivially_copyable_v<Settings>);
static_assert(std::is_trivially_copyable_v<StationRequest>);
static_assert(std::is_trivially_copyable_v<StationCommandResult>);
static_assert(std::is_trivially_copyable_v<Snapshot>);
static_assert(std::is_trivially_copyable_v<StationEvent>);
static_assert(std::is_trivially_copyable_v<ProviderInfo>);
static_assert(std::is_trivially_copyable_v<RadioInfo>);
static_assert(std::is_trivially_copyable_v<ProviderLifecycle>);
static_assert(std::is_nothrow_default_constructible_v<ResultReservations>);

// The ledger is small enough to sit beside any station owner.
static_assert(sizeof(ResultReservations) <= 256U);

} // namespace modem_app::station
