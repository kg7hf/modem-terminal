/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "hflink_observation.hpp"

#include "modem/m141/orderwire/ale_lqa.hpp"

#include <algorithm>
#include <cmath>

namespace modem_app::terminal
{
namespace
{

// A byte-bounded copy into a fixed field. An overlong source fills the field
// WITHOUT a terminator, which the formatter rejects as truncated upstream;
// nothing is silently cut to fit here.
template <std::size_t N> void copy_bounded(std::array<char, N>& field, std::string_view text) noexcept
{
    field = {};
    std::ranges::copy(text.substr(0, N), field.begin());
}

// The observation's fixed address, bounded by its own array. A full,
// unterminated array comes through whole, so the formatter still sees (and
// rejects) the upstream truncation instead of a shortened callsign.
template <std::size_t N> [[nodiscard]] std::string_view address_view(const std::array<char, N>& field) noexcept
{
    const auto end = std::ranges::find(field, '\0');
    return {field.data(), static_cast<std::size_t>(std::distance(field.begin(), end))};
}

} // namespace

HflinkReportFacts make_hflink_report_facts(const AleRxObservation& observation, const HflinkReportSettings& settings) noexcept
{
    HflinkReportFacts facts;

    // The whole reception identity, copied: dedup stays the host's.
    facts.session = observation.session;
    facts.observation_sequence = observation.sequence;
    facts.source_kind = observation.source_kind;

    // Only a WHOLE sounding reports: a complete origin, a TIS or TWAS
    // conclusion, and nothing truncated, broken or acquired mid-chain.
    const auto& frame = observation.frame;
    const bool conclusion_sound = frame && (frame->conclusion == ::modem_app::AleConclusion::tis || frame->conclusion == ::modem_app::AleConclusion::twas);
    facts.complete_sounding = observation.kind == AleRxObservationKind::sounding && frame && frame->origin_complete && conclusion_sound &&
                              !frame->truncated && !frame->chain_broken && !frame->acquired_mid_chain;
    facts.invites_response = frame && frame->conclusion == ::modem_app::AleConclusion::tis;

    copy_bounded(facts.origin, address_view(observation.origin_address));
    copy_bounded(facts.reporter, settings.reporter);
    copy_bounded(facts.marker, settings.marker);

    // The RECORDED observation timestamp, never "now". Absent (replay) stays
    // absent; the formatter then says so instead of inventing midnight.
    if (observation.observed_utc_unix_milliseconds)
    {
        const std::int64_t day_ms = 86'400'000;
        std::int64_t in_day = *observation.observed_utc_unix_milliseconds % day_ms;
        if (in_day < 0)
        {
            in_day += day_ms; // euclidean: pre-1970 stamps still name a time of day
        }
        const auto seconds = static_cast<std::uint32_t>(in_day / 1000);
        facts.have_utc = true;
        facts.utc_hour = seconds / 3600U;
        facts.utc_minute = (seconds / 60U) % 60U;
        facts.utc_second = seconds % 60U;
    }

    // Live uses the CONFIRMED frequency and needs a real capture; a replay
    // carries its declared metadata for preview and is never confirmed.
    if (observation.source_kind == AudioSourceKind::device)
    {
        facts.frequency_hz = observation.confirmed_frequency_hz.value_or(0U);
        facts.frequency_confirmed = observation.confirmed_frequency_hz.has_value() && observation.capture_tag != 0U;
    }
    else
    {
        facts.frequency_hz = observation.declared_frequency_hz.value_or(0U);
        facts.frequency_confirmed = false;
    }

    // The modem's OWN measurement through the existing core table; a peer's
    // LQA report is never read, and SINAD stays absent (we do not measure it).
    if (frame && frame->local_quality && frame->local_quality->word_count > 0U)
    {
        facts.ber_code = ::modem::m141::ale_lqa_ber_code_for_votes(frame->local_quality->mean_vote_disagreements);
    }
    if (frame && frame->estimated_snr && std::isfinite(frame->estimated_snr->db))
    {
        facts.estimated_snr_db = frame->estimated_snr->db;
    }
    return facts;
}

} // namespace modem_app::terminal
