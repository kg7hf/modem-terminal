/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"
#include "terminal/host_records.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace modem_app::terminal
{

// ============================================================================
// The HFLINK reception report, serialised and NOT sent. There is no network
// code here and there is not meant to be: this library turns one decoded
// complete sounding into the exact strings a post would carry, so they can be
// previewed and judged. Transport, publication policy, deduplication and the
// live/replay gate are the host's, in a separate slice.
//
// HFLINK reports carry the FRQ token followed by the exact integer frequency
// in hertz, padded to at least eight digits, for the portal to format for display.
//
//   [HH:MM:SS][FRQ <integer Hz>][TIS|TWS][origin][AL0]  BER nn SN nn|??
//   nick=<marker reporter>&shout=<encoded>&email=linker&send=&Submit=send
//
// SN uses measured SINAD when available. Otherwise it can carry the local ALE
// tone-band SNR estimate, rounded and bounded to 0..30. When both measurements
// are absent SN remains "??". The preview retains the estimate provenance;
// the wire grammar is unchanged. The operator chooses the network marker.
// ============================================================================

// Fixed storage matching the 16-byte ALE address fields; the 16th byte is the
// terminator. An array filled to the brim is rejected as truncated, never
// silently cut.
inline constexpr std::size_t hflink_address_bytes = 15U;

// Percent-encoding for application/x-www-form-urlencoded: unreserved pass,
// space becomes '+', everything else %XX uppercase.
[[nodiscard]] std::string hflink_form_encode(std::string_view text);

// Owned, bounded facts of ONE decoded reception, copied from the host; no
// pointers into module or GUI state.
struct HflinkReportFacts
{
    SessionStamp session{};               // reception identity
    std::uint64_t observation_sequence{}; // the module's own observation number
    AudioSourceKind source_kind{AudioSourceKind::file}; // live/file provenance
    bool complete_sounding{};             // full frame, origin complete, not mid-chain
    std::array<char, 16U> origin{};       // the station we heard
    std::array<char, 16U> reporter{};     // us
    std::array<char, 16U> marker{};       // network marker, operator's choice; may be empty
    bool invites_response{};              // TIS when true, TWS when false
    // The host EXPLICITLY provides the observation time: a missing one never
    // silently becomes midnight (a true midnight is valid with have_utc).
    bool have_utc{};
    std::uint32_t utc_hour{};
    std::uint32_t utc_minute{};
    std::uint32_t utc_second{};
    // The frequency the facts carry, and separately whether it is the REAL
    // confirmed observation frequency. A replay's declared metadata previews
    // with frequency_confirmed false; only a confirmed one can be eligible,
    // and nothing is inferred later.
    std::uint64_t frequency_hz{};
    bool frequency_confirmed{};
    std::optional<std::uint32_t> ber_code{};  // Measured A.5.4.2 code 0..30; 31 also denotes no measurement
    std::optional<std::uint32_t> sinad_db{};
    std::optional<double> estimated_snr_db{}; // separate passive ALE tone-band estimate
};

// The preview: what WOULD be posted, and whether it may be. `valid` is the
// formatting judgment (grammar-complete and honest); `eligible` additionally
// requires a live device source, a CONFIRMED observation frequency and a
// nonzero reception identity, so a file replay or an unanchored record can
// always be previewed but is never postable. The host's publication policy,
// dedup (by the carried session and sequence) and transport sit above this.
// The reason names the first failed rule exactly.
struct HflinkReportPreview
{
    bool valid{};
    bool eligible{};
    std::string reason{};
    std::string shout{};     // the report line
    std::string form_body{}; // the whole POST body, exactly as it would be sent
    bool sn_is_estimated{};  // local preview provenance, never a wire field
};

// Judges and formats one reception. Rejections are explicit, never silent:
// an empty or unterminated origin/reporter/marker, an incomplete sounding,
// a callsign outside the ALE set (letters, digits, slash), a marker with a
// non-printable byte, an unknown frequency, a missing or out-of-range UTC
// time, an unrecognised source kind, a missing or invalid BER measurement,
// sinad_db > 99, a nonfinite estimate, or the live form's own limits (marker + space + reporter
// over the 30-byte nick field, the line over the 240-byte shout field)
// produce valid == false with the exact reason and no strings. The form's
// lat/lon fields exist but are never sent: no location is inferred.
[[nodiscard]] HflinkReportPreview make_hflink_report(const HflinkReportFacts& facts);

} // namespace modem_app::terminal
