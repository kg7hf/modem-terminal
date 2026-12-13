/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/diagnostics.hpp"
#include "terminal/module.hpp"

#include <cstdint>

namespace modem_app::terminal
{

// Fixed app-owned message identities for ALE receive observations, one per
// observation kind, so a log consumer can filter without parsing text. The
// 'AL' prefix keeps them out of the core's own ranges.
inline constexpr std::uint32_t ale_log_sounding_id = 0x414C0001U;
inline constexpr std::uint32_t ale_log_call_id = 0x414C0002U;
inline constexpr std::uint32_t ale_log_partial_frame_id = 0x414C0003U;
inline constexpr std::uint32_t ale_log_discontinuity_id = 0x414C0004U;

// One bounded, copied core diagnostic for one observed ALE receive event.
// Pure formatting: no Qt, no disk, no provider handles, and it never emits
// anything itself; the host owns delivery, sequence numbers and dedup, and
// supplies the monotonic control time. The record carries the observation's
// real session and sample position; what the modem did not report stays an
// honest unknown, and no station, frequency, quality or link success is ever
// invented. AMD/message payload text and raw audio are never logged; only
// the bounded origin/destination addresses and protocol facts are. The
// message text is null-terminated, with ".." marking a visible truncation.
[[nodiscard]] ::modem::common::DiagnosticRecord make_ale_log_record(const AleRxObservation& observation, std::uint64_t control_time_us) noexcept;

} // namespace modem_app::terminal
