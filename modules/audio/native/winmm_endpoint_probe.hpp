/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "capability_filter.hpp"

namespace modem_modules
{

namespace winmm_detail
{

// Compare the selected endpoint's read-only DeviceFormat property to the
// canonical candidate used by the WinMM provider.
[[nodiscard]] capability::ProbeAnswer match_configured_shared_format(std::span<const std::byte> blob, const modem_app::terminal::AudioFormat& format) noexcept;

} // namespace winmm_detail

// QUERY-ONLY endpoint capability probe for the Windows provider: it answers
// whether the AUDIO ENDPOINT itself supports a format, which the permissive
// WinMM QUERY cannot (the shared-mode engine accepts nearly anything and
// converts). The WinMM device maps to its MMDevice endpoint through the
// documented driver query, and the exclusive-mode IsFormatSupported asks the
// driver with no engine in the path. When exclusive queries are disabled by
// Windows policy, only the configured shared endpoint format can qualify.
// The audio client is only activated,
// never Initialize, never Start - no stream exists and no lock is taken.
//
// COM discipline: each call initializes COM multithreaded, tolerates an
// existing different apartment (RPC_E_CHANGED_MODE proceeds without owning),
// uninitializes only its OWN successful initialization, and shares no COM
// object across calls or threads.
class WinmmEndpointProbe final
{
public:
    WinmmEndpointProbe() noexcept = default;

    // default_device selects the default endpoint for the direction (the
    // explicit wave-mapper choice); otherwise winmm_device_id names the
    // device whose endpoint is queried. Failed means the capability bridge
    // itself broke: the caller answers unavailable, never a permissive list.
    [[nodiscard]] capability::ProbeAnswer supports(AudioDirection direction, bool default_device, std::uint32_t winmm_device_id, const modem_app::terminal::AudioFormat& format) noexcept;
};

} // namespace modem_modules
