/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_exchange_history.hpp"
#include "shared/station/ale_contract.hpp"
#include "terminal/module.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace modem_app::terminal
{

// 50K view: one PC history adapter for local and remote ALE station events.
// It copies the station's event-time facts; it never reads current settings,
// a provider binding or a clock, and never posts a report or writes a file.
//
// Detailed view: producer identity and delivery provenance stay separate from
// the PC history's sequence/session/exchange namespace. The owner supplies a
// reserved exchange-id base and a publication sequence after producer dedup.
// A peer report can enrich a known exchange but cannot establish its direction
// or own address. The caller must join it to the same producer's exchange, or
// retain the raw report without creating an invented directed exchange.
//
// Plain-language view: copy what the station said onto a history card, keeping
// its original return address. An old card is still old after reconnecting.

struct StationEventIdentity
{
    station::DeviceId device{};
    station::Token boot{};
    std::uint64_t sequence{};
    friend constexpr bool operator==(const StationEventIdentity&, const StationEventIdentity&) noexcept = default;
};

struct ExchangeEventContext
{
    station::DeviceId device{};       // Identity of the producer that supplied the event.
    SessionStamp session{};           // PC-owned history session, not a substitute for producer identity.
    std::uint64_t exchange_id_base{}; // Reserved by the PC for this producer's exchange-id namespace.
};

struct AdaptedStationExchange
{
    StationEventIdentity identity{};
    station::EventMeta meta{}; // Full event-time/UTC/source provenance, including unknowns.
    station::EventDelivery delivery{station::EventDelivery::recovered};
    StationExchangeEvent exchange{};
    bool enrichment_only{}; // Peer report: join an existing identified exchange, never invent direction.
};

// Copies a directed LinkTransition outcome or an admitted exchange's PeerLqaEvent.
// Parameters: event is borrowed only during this call; context supplies its
// producer and reserved PC namespace; publication_sequence is a nonzero PC
// sequence assigned after producer dedup, independently of event.meta.sequence.
// Returns an owned value, or nullopt for non-outcome progress, unrelated/mismatched
// kinds, empty producer identity, zero boot/event/publication/exchange identity,
// or exchange-id addition overflow. Missing UTC maps to the legacy zero sentinel;
// all UTC provenance remains in meta. No current-PC time is substituted.
// Context/lifetime: PC control owner, not a sample callback or ISR. Legacy strings
// allocate; inputs may be released after return. This function performs no dedup,
// persistence or I/O. A recovered result is history/display only.
// Example: if (auto row = exchange_event_from(event, context, next_sequence))
//              consume_history(*row); // honor enrichment_only and retain identity
[[nodiscard]] std::optional<AdaptedStationExchange> exchange_event_from(const station::StationEvent& event, const ExchangeEventContext& context, std::uint64_t publication_sequence);

// Where the time on a reception row came from. The station's event says when the
// receiver published it, never when the radio signal arrived, so the row carries
// either a UTC the event itself held or the PC's own receipt time, and says which.
enum class ReceptionTimeBasis : std::uint8_t
{
    event_utc,  // The event held a UTC of its own.
    pc_receipt, // The PC stamped the first live delivery. It is not the time of the signal.
    unknown     // Neither: nothing is invented, and the row has no time.
};

struct ReceptionEventContext
{
    // The input's name as the operator sees it; the station's events do not carry it.
    std::string_view input_identity{};
    // The PC's stamp for the input that heard it, when the event's own input
    // number is not one (a modem's: see reception_intake.hpp). Unset for a
    // station on this PC, whose input_epoch is the PC's stamp already.
    std::optional<SessionStamp> session{};
};

struct AdaptedStationReception
{
    StationEventIdentity identity{};
    station::EventMeta meta{};
    station::EventDelivery delivery{station::EventDelivery::recovered};
    AleRxObservation observation{};
    ReceptionTimeBasis time_basis{ReceptionTimeBasis::unknown};
};

// Reads one Reception event back into the observation the PC's heard-traffic
// consumers read, with the PC's own sequence and, when the event held no UTC, the
// receipt time the caller captured once at the first live delivery. Only a Reception
// event gives a row: the AMD, quality and peer-report events point back at it and
// add nothing of their own. Returns nullopt for any other kind and for an event
// with no producer identity.
// Pure: it reads no clock and performs no I/O; the caller dedups and passes the
// receipt time only for a first live delivery, never for a recovered event.
[[nodiscard]] std::optional<AdaptedStationReception> reception_event_from(const station::StationEvent& event, const ExchangeEventContext& context, const ReceptionEventContext& reception,
                                                                          std::uint64_t publication_sequence, std::optional<std::int64_t> receipt_utc_ms);

// Provenance prerequisite for automatic reporting: live delivery AND live signal
// source. This does not judge reception completeness, report policy or HFLINK
// payload eligibility; those remain the reporting consumer's checks. Recovered,
// replay and injected events never pass. Pure, nonblocking and allocation-free.
// Example: if (eligible_for_automatic_report(event)) evaluate_reception(event);
[[nodiscard]] bool eligible_for_automatic_report(const station::StationEvent& event) noexcept;

} // namespace modem_app::terminal
