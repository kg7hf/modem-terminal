/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// How what the ALE receiver heard becomes the station's typed reception events.
//
// 50K view: the receiver reports each thing it heard as an observation: a sounding,
// a call, a partial frame, or a break in the audio. A station provider publishes
// each as a Reception event, with its AMD text, local quality and peer report as
// supplementary events that point back at it. This mapper belongs to the PC's local
// module, which is the only place that reads the receiver's observation type; the PC
// reads the events back in apps/terminal/station_event_adapter.*.
//
// Detailed view: the mapping is field for field. Words, commands, flags, the
// estimated SNR and the retained receive context travel as the event's own values and
// nothing is rebuilt from a later state. A value the event cannot hold is left out,
// never cut or clamped into a valid one: text that does not fit is dropped and the
// reception is flagged truncated, and a metric outside its valid range (a BER code
// above 30, a vote count above 48) is left absent. The observation's own
// time, which is when the receiver published it and not when the radio signal
// arrived, is not carried: the event says publication_only and has no UTC, and the
// PC adds its own receipt time. A break in the audio is a Reception of the
// discontinuity kind; the event stream's Gap kind names missing events and is not
// used for audio.
//
// 5th-grade view: the receiver hands in a note about what it heard. This file
// copies it onto the station's card without changing a word, and says so when
// something did not fit.

#include "shared/station/ale_contract.hpp"
#include "terminal/module.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <string_view>

namespace modem_app::station
{

// What one observation gives the station to publish.
struct ReceptionFacts
{
    Reception reception{};
    std::optional<SamplePosition> sample{};
    Token input_epoch{};
    Token channel_generation{};
    Source source{Source::live};
    std::optional<LocalQualityEvent> quality{};
    BoundedList<AmdReceived, max_received_commands> amd{};
    BoundedList<PeerLqaEvent, max_received_commands> peer_reports{};
};

namespace reception_detail
{

template <std::size_t N> [[nodiscard]] std::string_view text_of(const std::array<char, N>& characters) noexcept
{
    const auto end = std::ranges::find(characters, '\0');
    return std::string_view{characters.data(), static_cast<std::size_t>(end - characters.begin())};
}

// Copies text that fits and reports whether it did. A text that does not fit is
// dropped, never cut, and the caller flags the reception.
template <typename Bounded> [[nodiscard]] bool assign_if_fits(Bounded& target, std::string_view text) noexcept
{
    if (target.assign(text))
    {
        return true;
    }
    target.clear();
    return false;
}

// A metric within its valid range, or nothing: an out-of-range value is not made valid.
[[nodiscard]] inline std::optional<std::uint8_t> in_range(std::optional<std::uint32_t> value, std::uint32_t limit) noexcept
{
    if (!value || *value > limit)
    {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(*value);
}

[[nodiscard]] inline PeerLqa peer_report_of(const AlePeerLqa& report) noexcept
{
    PeerLqa out{};
    out.report_requested = report.report_requested;
    out.ber_code = in_range(report.ber_code, 30U);
    out.sinad_db = in_range(report.sinad_db, 30U);
    out.multipath_ms = in_range(report.multipath_ms, 6U);
    return out;
}

[[nodiscard]] inline std::uint16_t flags_of(const AleReceivedFrameDetails& frame) noexcept
{
    return static_cast<std::uint16_t>((frame.origin_complete ? reception_origin_complete : 0U) | (frame.destination_complete ? reception_destination_complete : 0U) |
                                      (frame.chain_broken ? reception_chain_broken : 0U) | (frame.truncated ? reception_truncated : 0U) |
                                      (frame.acquired_mid_chain ? reception_acquired_mid_chain : 0U) | (frame.invites_response ? reception_invites_response : 0U) |
                                      (frame.group_call ? reception_group_call : 0U));
}

inline void fill_commands(const AleReceivedFrameDetails& frame, ReceptionFacts& facts) noexcept
{
    const auto count = std::min(frame.command_count, frame.commands.size());
    for (std::size_t index = 0U; index < count; ++index)
    {
        const auto& source = frame.commands[index];
        ReceivedCommand command{};
        command.kind = static_cast<ReceivedCommandKind>(source.kind);
        command.raw_word = source.raw_word;
        command.valid = source.valid;
        if (!assign_if_fits(command.text, text_of(source.text)))
        {
            facts.reception.flags = static_cast<std::uint16_t>(facts.reception.flags | reception_truncated);
        }
        if (source.peer_lqa)
        {
            command.peer_lqa = peer_report_of(*source.peer_lqa);
        }
        static_cast<void>(facts.reception.commands.push_back(command));
    }
}

} // namespace reception_detail

// Maps one observation to the Reception event and the supplementary events that
// refer to it. The supplementary events carry reception_sequence zero here; the
// provider sets it to the sequence it gives the Reception event.
[[nodiscard]] inline ReceptionFacts reception_facts_from(const terminal::AleRxObservation& observation) noexcept
{
    using namespace reception_detail;
    ReceptionFacts facts{};
    auto& reception = facts.reception;
    reception.observation_kind = static_cast<ObservationKind>(observation.kind);
    bool fitted = assign_if_fits(reception.own, text_of(observation.own_address));
    fitted = assign_if_fits(reception.origin, text_of(observation.origin_address)) && fitted;
    fitted = assign_if_fits(reception.destination, text_of(observation.destination_address)) && fitted;
    fitted = assign_if_fits(reception.channel_id, text_of(observation.channel_identity)) && fitted;
    const std::uint16_t overflow = fitted ? std::uint16_t{0U} : reception_truncated;
    reception.declared_hz = observation.declared_frequency_hz;
    reception.confirmed_hz = observation.confirmed_frequency_hz;
    facts.sample = SamplePosition{observation.segment, observation.sample_index};
    facts.input_epoch = observation.session.session;
    facts.channel_generation = observation.capture_tag;
    facts.source = observation.source_kind == terminal::AudioSourceKind::file ? Source::replay : Source::live;

    if (observation.frame)
    {
        const auto& frame = *observation.frame;
        reception.conclusion = static_cast<Conclusion>(frame.conclusion);
        reception.flags = static_cast<std::uint16_t>(flags_of(frame) | overflow);
        reception.first_sample = SamplePosition{observation.segment, frame.first_sample};
        const auto words = std::min(frame.raw_word_count, frame.raw_words.size());
        for (std::size_t index = 0U; index < words; ++index)
        {
            static_cast<void>(reception.raw_words.push_back(frame.raw_words[index]));
        }
        reception.raw_words_omitted = static_cast<std::uint32_t>(frame.raw_words_omitted);
        fill_commands(frame, facts);
        if (frame.local_quality && frame.local_quality->word_count != 0U && frame.local_quality->mean_vote_disagreements <= 48U &&
            frame.local_quality->word_count <= std::numeric_limits<std::uint32_t>::max())
        {
            reception.local_quality = LocalQuality{static_cast<std::uint8_t>(frame.local_quality->mean_vote_disagreements), static_cast<std::uint32_t>(frame.local_quality->word_count)};
        }
        if (frame.estimated_snr)
        {
            reception.estimated_snr =
                EstimatedSnr{frame.estimated_snr->db, static_cast<std::uint32_t>(frame.estimated_snr->signal_symbols), static_cast<std::uint32_t>(frame.estimated_snr->minimum_baseline_symbols)};
        }
    }

    reception.flags = static_cast<std::uint16_t>(reception.flags | overflow);

    // The supplementary facts point back at the reception and add no row of their own.
    for (std::size_t index = 0U; index < reception.commands.size(); ++index)
    {
        const auto& command = reception.commands.values()[index];
        if (command.kind == ReceivedCommandKind::amd && command.valid)
        {
            AmdReceived amd{};
            amd.command_index = static_cast<std::uint8_t>(index);
            amd.origin = reception.origin;
            amd.destination = reception.destination;
            amd.text = command.text;
            amd.complete = (reception.flags & reception_destination_complete) != 0U;
            static_cast<void>(facts.amd.push_back(amd));
        }
        if (command.peer_lqa)
        {
            PeerLqaEvent report{};
            report.peer = reception.origin;
            report.report = *command.peer_lqa;
            static_cast<void>(facts.peer_reports.push_back(report));
        }
    }
    if (reception.local_quality || reception.estimated_snr)
    {
        LocalQualityEvent quality{};
        quality.peer = reception.origin;
        quality.confirmed_hz = reception.confirmed_hz.value_or(0U);
        quality.quality = reception.local_quality;
        quality.snr = reception.estimated_snr;
        facts.quality = quality;
    }
    return facts;
}

} // namespace modem_app::station
