/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// How one directed-exchange fact becomes a wire link-transition event, and back.
//
// 50K view: the station engine tells its host about each exchange step as an
// ExchangeNotice. A provider publishes that as a LinkTransition event, and the
// PC's exchange history reads the event back into the outcome it records. Both
// directions are here, side by side, so a change to one is a change to the
// other and the round trip is tested once.
//
// Detailed view: a transition names the phase before and after, the cause and
// whether the exchange has ended. The history's outcome is recovered from the
// event alone: a progress event into waiting_response is "request sent", one into
// linked is "linked", and an ended exchange is told apart by its cause and
// status (a protocol timeout with status ok is "no response", with a failure
// status it is a failed exchange that reached the peer). A link that ends by this
// station's unlink or by the peer's closure is an unlinked exchange; the cause
// tells which, and an exchange the peer ended before a link was up is cancelled.
// The detail sentence
// travels in the transition's diagnostic, unchanged. A peer's report is a
// separate PeerLqaEvent and has no transition.
//
// 5th-grade view: the station writes "what happened" on a card. This file is
// the rule for writing the card and the rule for reading it again.

#include "shared/station/station_engine.hpp"

#include <optional>

namespace modem_app::station
{

// The transition that publishes this notice, or none for a peer report, which
// is published as a PeerLqaEvent instead. The phases and the cause are those the
// engine reported; nothing is read from the detail sentence. A peer name that
// does not fit an address is left out, never cut.
[[nodiscard]] inline std::optional<LinkTransition> link_transition_for(const ExchangeNotice& notice, Token link_epoch) noexcept
{
    if (notice.outcome == ExchangeOutcome::peer_report_received)
    {
        return std::nullopt;
    }
    LinkTransition transition{};
    transition.exchange_id = notice.exchange_id;
    transition.link_epoch = link_epoch;
    transition.origin = notice.local_origin ? LinkOrigin::local : LinkOrigin::incoming;
    transition.old_phase = notice.old_phase;
    transition.new_phase = notice.new_phase;
    static_cast<void>(transition.peer.assign(notice.peer.view()));
    transition.own = notice.own;
    transition.confirmed_hz = notice.confirmed_hz;
    transition.lqa_requested = notice.lqa_requested;
    transition.local_ber_code = notice.local_ber_code;
    transition.diagnostic = notice.detail;
    transition.terminal = notice.end != ExchangeEnd::none;
    switch (notice.end)
    {
    case ExchangeEnd::none:
        break;
    case ExchangeEnd::response_timeout:
        transition.cause = LinkCause::protocol_timeout;
        break;
    case ExchangeEnd::acknowledgment_timeout:
        // The exchange reached the peer, so this is a failure, not no response.
        transition.cause = LinkCause::protocol_timeout;
        transition.status = Status::station_failure;
        break;
    case ExchangeEnd::hard_failure:
    case ExchangeEnd::station_fault:
        transition.cause = LinkCause::device_fault;
        transition.status = Status::station_failure;
        break;
    case ExchangeEnd::operator_stop:
        transition.cause = LinkCause::operator_stop;
        break;
    case ExchangeEnd::unlinked:
        transition.cause = LinkCause::local_unlink;
        break;
    case ExchangeEnd::peer_closed:
    case ExchangeEnd::ended_early:
        transition.cause = LinkCause::peer_closed;
        break;
    case ExchangeEnd::inactivity:
        transition.cause = LinkCause::inactivity;
        break;
    }
    return transition;
}

// The outcome a transition records in the exchange history, or none when the
// transition establishes no outcome the history displays. A move into
// waiting_response from calling is the call having played and unkeyed, and a move
// into linked is the link; any other intermediate move (a remote station's
// idle to calling, responding or retiring, say) proves neither and is only the
// source event. The event is kept either way.
[[nodiscard]] inline std::optional<ExchangeOutcome> outcome_of(const LinkTransition& transition) noexcept
{
    if (!transition.terminal)
    {
        if (transition.new_phase == LinkPhase::linked)
        {
            return ExchangeOutcome::linked;
        }
        if (transition.new_phase == LinkPhase::waiting_response && transition.old_phase == LinkPhase::calling)
        {
            return ExchangeOutcome::request_sent;
        }
        return std::nullopt;
    }
    switch (transition.cause)
    {
    case LinkCause::protocol_timeout:
        return transition.status == Status::ok ? ExchangeOutcome::no_response : ExchangeOutcome::failed;
    case LinkCause::device_fault:
        return ExchangeOutcome::failed;
    case LinkCause::completed:
    case LinkCause::local_unlink:
    case LinkCause::inactivity: // Only an established link has this ending.
        return ExchangeOutcome::unlinked;
    case LinkCause::peer_closed:
        return transition.old_phase == LinkPhase::linked ? ExchangeOutcome::unlinked : ExchangeOutcome::cancelled;
    case LinkCause::progress:
    case LinkCause::operator_stop:
    case LinkCause::controller_loss:
        break;
    }
    return ExchangeOutcome::cancelled;
}

} // namespace modem_app::station
