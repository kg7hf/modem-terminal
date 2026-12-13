/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/reporting/hflink_report.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace modem_app::terminal
{
namespace
{

// A bounded view of a fixed address array. The LAST byte must be the
// terminator: a field filled to the brim was truncated upstream, and a
// truncated callsign must be rejected, never posted shortened.
template <std::size_t N> [[nodiscard]] std::optional<std::string_view> bounded_text(const std::array<char, N>& field) noexcept
{
    if (field.back() != '\0')
    {
        return std::nullopt;
    }
    const auto end = std::ranges::find(field, '\0');
    return std::string_view{field.data(), static_cast<std::size_t>(std::distance(field.begin(), end))};
}

[[nodiscard]] HflinkReportPreview rejected(std::string reason)
{
    HflinkReportPreview preview;
    preview.reason = std::move(reason);
    return preview;
}

// The ALE callsign set the report grammar can carry safely: uppercase
// letters, digits and the slash. Brackets, spaces and control bytes could
// alter the bracketed grammar, so they reject the report instead.
[[nodiscard]] bool valid_callsign(std::string_view text) noexcept
{
    return std::ranges::all_of(text, [](char byte)
                               { return (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '/'; });
}

// The marker is operator text: any printable ASCII, form-encoded later; a
// CR, LF, NUL or other control byte rejects it.
[[nodiscard]] bool valid_marker(std::string_view text) noexcept
{
    return std::ranges::all_of(text, [](char byte) { return static_cast<unsigned char>(byte) >= 0x20U && static_cast<unsigned char>(byte) <= 0x7EU; });
}

} // namespace

std::string hflink_form_encode(std::string_view text)
{
    static constexpr std::array<char, 16U> hex{'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
    std::string out;
    out.reserve(text.size());
    for (const char character : text)
    {
        const auto value = static_cast<unsigned char>(character);
        const bool unreserved = (value >= '0' && value <= '9') || (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') ||
                                value == '-' || value == '_' || value == '.' || value == '~';
        if (unreserved)
        {
            out.push_back(character);
        }
        else if (value == ' ')
        {
            out.push_back('+');
        }
        else
        {
            out.push_back('%');
            out.push_back(hex[(value >> 4U) & 0x0FU]);
            out.push_back(hex[value & 0x0FU]);
        }
    }
    return out;
}

HflinkReportPreview make_hflink_report(const HflinkReportFacts& facts)
{
    // Every rejection is explicit and names the first failed rule; nothing
    // is silently truncated, defaulted or invented.
    const auto origin = bounded_text(facts.origin);
    const auto reporter = bounded_text(facts.reporter);
    const auto marker = bounded_text(facts.marker);
    if (!origin || !reporter || !marker)
    {
        return rejected("an address field is unterminated: the callsign was truncated upstream and cannot be posted shortened");
    }
    if (!facts.complete_sounding)
    {
        return rejected("the sounding is incomplete (partial frame or mid-chain acquisition); only a complete sounding is reportable");
    }
    if (origin->empty())
    {
        return rejected("no complete origin callsign was heard; a report with a blank station is not posted");
    }
    if (reporter->empty())
    {
        return rejected("no reporter callsign is configured; a report must say who heard it");
    }
    if (!valid_callsign(*origin) || !valid_callsign(*reporter))
    {
        return rejected("a callsign carries characters outside the ALE set (letters, digits, slash); it cannot enter the report grammar");
    }
    if (!valid_marker(*marker))
    {
        return rejected("the network marker carries a non-printable byte");
    }
    if (facts.source_kind != AudioSourceKind::device && facts.source_kind != AudioSourceKind::file)
    {
        // A malformed kind is never reinterpreted, least of all as live.
        return rejected("the source kind is not recognised; provenance must be live or file");
    }
    if (facts.frequency_hz == 0U)
    {
        return rejected("no frequency is known; a report never carries a guessed frequency");
    }
    if (!facts.have_utc)
    {
        return rejected("no observation time was provided; a missing time never becomes midnight");
    }
    if (facts.utc_hour > 23U || facts.utc_minute > 59U || facts.utc_second > 59U)
    {
        return rejected("the observation time is out of range; a report never carries an invented time");
    }
    const auto ber_code = facts.ber_code.value_or(31U);
    if (ber_code > 31U)
    {
        return rejected("the BER code is outside the A.5.4.2 range 0..31");
    }
    if (ber_code == 31U)
    {
        return rejected("no local BER measurement is available");
    }
    if (facts.sinad_db && *facts.sinad_db > 99U)
    {
        return rejected("the SINAD does not fit the two-digit wire field");
    }
    if (facts.estimated_snr_db && !std::isfinite(*facts.estimated_snr_db))
    {
        return rejected("the estimated SNR is not finite");
    }
    // The live form's own limits (GET-verified 2026-11-23): nick is marker,
    // one space and reporter COMBINED in 30 bytes, the shout in 240. Over
    // either limit the report is rejected whole, never silently shortened.
    const std::size_t nick_bytes = marker->size() + (marker->empty() ? 0U : 1U) + reporter->size();
    if (nick_bytes > 30U)
    {
        return rejected("the marker and reporter together exceed the form's 30-byte nick field");
    }

    HflinkReportPreview preview;
    preview.valid = true;

    // The FRQ field carries the exact observation frequency in integer hertz.
    // [AL0] is emitted as the grammar's literal. HFLINK carries the
    // measured A.5.4.2 BER code directly, with lower values indicating better reception.
    // Measured SINAD supplies SN first. When it is absent, the optional
    // local tone-band estimate supplies a rounded value in the wire's 0..30
    // range. No measurement leaves the original "??" token.
    auto sn_db = facts.sinad_db;
    const bool estimated = !sn_db && facts.estimated_snr_db.has_value();
    if (estimated)
    {
        sn_db = static_cast<std::uint32_t>(std::round(std::clamp(*facts.estimated_snr_db, 0.0, 30.0)));
    }
    std::array<char, 24U> sn{};
    if (sn_db)
    {
        static_cast<void>(std::snprintf(sn.data(), sn.size(), "%02u", static_cast<unsigned>(*sn_db)));
    }
    else
    {
        static_cast<void>(std::snprintf(sn.data(), sn.size(), "??"));
    }
    std::array<char, 160U> line{};
    const int line_size = std::snprintf(line.data(), line.size(), "[%02u:%02u:%02u][FRQ %08llu][%s][%.*s][AL0]  BER %02u SN %s",
                                        static_cast<unsigned>(facts.utc_hour), static_cast<unsigned>(facts.utc_minute),
                                        static_cast<unsigned>(facts.utc_second),
                                        static_cast<unsigned long long>(facts.frequency_hz),
                                        facts.invites_response ? "TIS" : "TWS", static_cast<int>(origin->size()), origin->data(),
                                        static_cast<unsigned>(ber_code), sn.data());
    if (line_size < 0 || static_cast<std::size_t>(line_size) >= line.size())
    {
        return rejected("the canonical report line could not be formatted");
    }
    preview.shout.assign(line.data(), static_cast<std::size_t>(line_size));
    preview.sn_is_estimated = estimated;
    if (preview.shout.size() > 240U)
    {
        return rejected("the report line exceeds the form's 240-byte shout field");
    }

    // The whole form body, exactly as a POST would carry it. Produced to be
    // READ: there is no transport in this library.
    std::string nick{*marker};
    if (!nick.empty())
    {
        nick.push_back(' ');
    }
    nick.append(*reporter);
    preview.form_body = "nick=";
    preview.form_body.append(hflink_form_encode(nick));
    preview.form_body.append("&shout=");
    preview.form_body.append(hflink_form_encode(preview.shout));
    preview.form_body.append("&email=linker&send=&Submit=send");

    // Eligibility is SEPARATE from formatting: a file replay, a declared
    // (unconfirmed) frequency or a record with no real reception identity
    // previews the identical strings but is never postable. The host's
    // publication policy, dedup (by the carried session and sequence) and
    // transport sit above this and are not here.
    if (facts.source_kind != AudioSourceKind::device)
    {
        preview.reason = "replay source: preview only, never posted";
    }
    else if (!facts.frequency_confirmed)
    {
        preview.reason = "the frequency is declared metadata, not a confirmed observation: preview only";
    }
    else if (facts.session.session == 0U || facts.session.generation == 0U || facts.observation_sequence == 0U)
    {
        // The full dedup identity the host publishes by: session, generation
        // and the module's observation number, all real and nonzero.
        preview.reason = "no real reception identity: preview only";
    }
    else
    {
        preview.eligible = true;
    }
    return preview;
}

} // namespace modem_app::terminal
