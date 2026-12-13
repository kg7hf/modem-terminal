/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_event_adapter.hpp"

#include "shared/station/link_events.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <variant>

namespace modem_app::terminal
{
namespace
{

std::optional<StationExchangeOutcome> history_outcome(station::ExchangeOutcome outcome) noexcept
{
    switch (outcome)
    {
    case station::ExchangeOutcome::request_sent:
        return StationExchangeOutcome::request_sent;
    case station::ExchangeOutcome::linked:
        return StationExchangeOutcome::linked;
    case station::ExchangeOutcome::peer_report_received:
        return StationExchangeOutcome::peer_report_received;
    case station::ExchangeOutcome::no_response:
        return StationExchangeOutcome::no_response;
    case station::ExchangeOutcome::cancelled:
        return StationExchangeOutcome::cancelled;
    case station::ExchangeOutcome::failed:
        return StationExchangeOutcome::failed;
    case station::ExchangeOutcome::unlinked:
        return StationExchangeOutcome::unlinked;
    }
    return std::nullopt;
}

} // namespace

std::optional<AdaptedStationExchange> exchange_event_from(const station::StationEvent& event, const ExchangeEventContext& context, std::uint64_t publication_sequence)
{
    if (context.device.empty() || event.meta.boot == 0U || event.meta.sequence == 0U || publication_sequence == 0U)
    {
        return std::nullopt;
    }
    const auto* transition = std::get_if<station::LinkTransition>(&event.body);
    const auto* report = std::get_if<station::PeerLqaEvent>(&event.body);
    std::optional<StationExchangeOutcome> outcome{};
    std::uint64_t source_exchange{};
    if (transition != nullptr && event.meta.kind == station::EventKind::link_transition)
    {
        const auto classified = station::outcome_of(*transition);
        if (classified)
        {
            outcome = history_outcome(*classified);
        }
        source_exchange = transition->exchange_id;
    }
    else if (report != nullptr && event.meta.kind == station::EventKind::peer_lqa)
    {
        outcome = StationExchangeOutcome::peer_report_received;
        source_exchange = report->exchange_id;
    }
    else
    {
        return std::nullopt;
    }
    if (!outcome || source_exchange == 0U || source_exchange > std::numeric_limits<std::uint64_t>::max() - context.exchange_id_base)
    {
        return std::nullopt;
    }

    AdaptedStationExchange result{};
    result.identity = {context.device, event.meta.boot, event.meta.sequence};
    result.meta = event.meta;
    result.delivery = event.delivery;
    auto& exchange = result.exchange;
    exchange.sequence = publication_sequence;
    exchange.exchange_id = context.exchange_id_base + source_exchange;
    exchange.session = context.session;
    exchange.utc_ms = event.meta.utc ? event.meta.utc->unix_milliseconds : 0;
    exchange.outcome = *outcome;
    if (transition != nullptr)
    {
        exchange.own_address = transition->own.view();
        exchange.peer = transition->peer.view();
        exchange.confirmed_frequency_hz = transition->confirmed_hz;
        exchange.local_ber_code = transition->local_ber_code;
        exchange.local_origin = transition->origin == station::LinkOrigin::local;
        exchange.lqa_requested = transition->lqa_requested;
        exchange.detail = transition->diagnostic.view();
    }
    else
    {
        result.enrichment_only = true;
        exchange.peer = report->peer.view();
        exchange.peer_lqa = StationPeerLqa{report->report.ber_code, report->report.sinad_db, report->report.multipath_ms};
        // PeerLqaEvent carries neither own identity/direction/frequency nor local
        // measurements. Leave those absent/defaulted; this is enrichment only.
    }
    return result;
}

namespace
{

template <std::size_t N> void put_text(std::array<char, N>& target, std::string_view text) noexcept
{
    target = {};
    const auto count = std::min(text.size(), N - 1U);
    std::copy_n(text.begin(), count, target.begin());
}

AleCommandKind command_kind(station::ReceivedCommandKind kind) noexcept
{
    switch (kind)
    {
    case station::ReceivedCommandKind::amd:
        return AleCommandKind::amd;
    case station::ReceivedCommandKind::lqa:
        return AleCommandKind::lqa;
    case station::ReceivedCommandKind::unknown:
        break;
    }
    return AleCommandKind::unknown;
}

AleReceivedFrameDetails frame_from(const station::Reception& reception) noexcept
{
    AleReceivedFrameDetails frame{};
    frame.conclusion = static_cast<AleConclusion>(reception.conclusion);
    frame.origin_complete = (reception.flags & station::reception_origin_complete) != 0U;
    frame.destination_complete = (reception.flags & station::reception_destination_complete) != 0U;
    frame.chain_broken = (reception.flags & station::reception_chain_broken) != 0U;
    frame.truncated = (reception.flags & station::reception_truncated) != 0U;
    frame.acquired_mid_chain = (reception.flags & station::reception_acquired_mid_chain) != 0U;
    frame.invites_response = (reception.flags & station::reception_invites_response) != 0U;
    frame.group_call = (reception.flags & station::reception_group_call) != 0U;
    frame.first_sample = reception.first_sample ? reception.first_sample->sample_index : 0U;
    for (const auto word : reception.raw_words.values())
    {
        frame.raw_words[frame.raw_word_count++] = word;
    }
    frame.raw_words_omitted = reception.raw_words_omitted;
    for (const auto& source : reception.commands.values())
    {
        auto& command = frame.commands[frame.command_count++];
        command.kind = command_kind(source.kind);
        command.raw_word = source.raw_word;
        command.valid = source.valid;
        put_text(command.text, source.text.view());
        if (source.peer_lqa)
        {
            command.peer_lqa = AlePeerLqa{source.peer_lqa->report_requested, source.peer_lqa->ber_code, source.peer_lqa->sinad_db, source.peer_lqa->multipath_ms};
        }
    }
    if (reception.local_quality)
    {
        frame.local_quality = AleLocalQuality{reception.local_quality->mean_vote_disagreements, reception.local_quality->accepted_words};
    }
    if (reception.estimated_snr)
    {
        frame.estimated_snr = AleEstimatedSnr{reception.estimated_snr->db, reception.estimated_snr->signal_symbols, reception.estimated_snr->baseline_symbols};
    }
    return frame;
}

} // namespace

std::optional<AdaptedStationReception> reception_event_from(const station::StationEvent& event, const ExchangeEventContext& context, const ReceptionEventContext& reception_context,
                                                            std::uint64_t publication_sequence, std::optional<std::int64_t> receipt_utc_ms)
{
    const auto* reception = std::get_if<station::Reception>(&event.body);
    if (reception == nullptr || event.meta.kind != station::EventKind::reception || context.device.empty() || event.meta.boot == 0U || event.meta.sequence == 0U || publication_sequence == 0U)
    {
        return std::nullopt;
    }
    AdaptedStationReception result{};
    result.identity = {context.device, event.meta.boot, event.meta.sequence};
    result.meta = event.meta;
    result.delivery = event.delivery;
    auto& observation = result.observation;
    observation.session = reception_context.session.value_or(SessionStamp{event.meta.input_epoch, 1U});
    observation.kind = static_cast<AleRxObservationKind>(reception->observation_kind);
    // Only a live signal is device traffic; replayed and injected events are not.
    observation.source_kind = event.meta.source == station::Source::live ? AudioSourceKind::device : AudioSourceKind::file;
    observation.sequence = publication_sequence;
    observation.segment = event.meta.sample ? event.meta.sample->segment : 0U;
    observation.sample_index = event.meta.sample ? event.meta.sample->sample_index : 0U;
    put_text(observation.own_address, reception->own.view());
    put_text(observation.origin_address, reception->origin.view());
    put_text(observation.destination_address, reception->destination.view());
    put_text(observation.input_identity, reception_context.input_identity);
    put_text(observation.channel_identity, reception->channel_id.view());
    observation.declared_frequency_hz = reception->declared_hz;
    observation.confirmed_frequency_hz = reception->confirmed_hz;
    observation.capture_tag = event.meta.channel_generation;
    // A UTC the event holds is its own. Otherwise only a live first delivery gets the
    // PC's receipt time, and a recovered or replayed event gets none.
    if (event.meta.utc)
    {
        observation.observed_utc_unix_milliseconds = event.meta.utc->unix_milliseconds;
        observation.utc_basis = AleRxUtcBasis::event_utc;
        result.time_basis = ReceptionTimeBasis::event_utc;
    }
    else if (receipt_utc_ms)
    {
        observation.observed_utc_unix_milliseconds = receipt_utc_ms;
        observation.utc_basis = AleRxUtcBasis::pc_receipt;
        result.time_basis = ReceptionTimeBasis::pc_receipt;
    }
    if (reception->first_sample)
    {
        observation.frame = frame_from(*reception);
    }
    return result;
}

bool eligible_for_automatic_report(const station::StationEvent& event) noexcept
{
    return event.delivery == station::EventDelivery::live && event.meta.source == station::Source::live;
}

} // namespace modem_app::terminal
