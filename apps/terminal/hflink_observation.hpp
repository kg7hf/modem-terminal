/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/reporting/hflink_report.hpp"
#include "terminal/module.hpp"

#include <string_view>

namespace modem_app::terminal
{

// The operator's reporting identity, copied from settings by the host; the
// mapper itself reads no settings store and no current radio state.
struct HflinkReportSettings
{
    std::string_view reporter{};
    std::string_view marker{};
};

// Maps ONE public ALE receive observation to the HFLINK report facts, purely:
// no sockets, no queue, no GUI, no clock. Everything in the result is what
// the observation and the given settings actually carry.
//
// - The whole reception identity is copied (session with generation, the
//   module's observation sequence, the source kind): dedup stays the host's.
// - complete_sounding is true only for a sounding whose frame is whole: a
//   complete origin, a TIS or TWAS conclusion, and no truncation, broken
//   chain or mid-chain acquisition. Calls and partials never report.
// - The UTC time is the RECORDED observation timestamp, never "now": absent
//   (as on replay) stays absent, so the formatter rejects it honestly.
// - Live (device) uses the CONFIRMED frequency and requires a nonzero
//   capture tag for frequency_confirmed; a file replay carries its declared
//   metadata for preview and is never confirmed.
// - Quality maps the modem's OWN vote figure through the existing core
//   table (ale_lqa_ber_code_for_votes) only when words were measured; a
//   peer's LQA report is never read, and SINAD is always absent.
// - The reporter and marker are byte-bounded copies; an overlong value
//   leaves its field unterminated, which the formatter rejects as truncated
//   rather than anything being silently cut here.
[[nodiscard]] HflinkReportFacts make_hflink_report_facts(const AleRxObservation& observation, const HflinkReportSettings& settings) noexcept;

} // namespace modem_app::terminal
