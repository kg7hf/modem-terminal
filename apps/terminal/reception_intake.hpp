/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "station_event_adapter.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace modem_app::terminal
{

// 50K view: the one place a station's Reception event becomes a row for the
// PC's heard-traffic consumers (the activity list, the local LQA history and
// automatic reporting). StationRuntime owns one and gives it every Reception
// event it reads, from a station on this PC or on a modem.
//
// Detailed view: three things happen here and nowhere else.
//   - The same producer, boot and sequence is taken once.
//   - The row's session stamp is one this PC issued. A station on this PC
//     names its input by such a stamp already, and its events carry it as
//     input_epoch. A modem counts its inputs itself (1, 2, 3 ...), and that
//     number means nothing among the PC's stamps: used as one, it can equal
//     the stamp of the saved receptions restored at start, or of any other PC
//     session, and a new reception would then be shown and handled as that
//     other thing. So each modem input (device, boot, input_epoch) gets one PC
//     stamp of its own, issued here. The modem's own number stays where it
//     belongs, in the event's meta.
//   - A first live delivery whose event holds no UTC gets the PC's receipt
//     time as its row time, marked as such. A recovered event never does.
//
// Plain-language view: every card gets a ticket from the PC's own roll. The
// modem's page number is kept on the card, but it is not the ticket.
//
// Context: the runtime's worker thread. Not thread-safe; no I/O. It issues
// identities (framework/identity.hpp) and reads no clock: the caller passes
// the PC's UTC.
class ReceptionIntake
{
public:
    // embedded: the station runs on a modem, so its input epochs are the modem's
    // own numbers. receipt_utc_ms: the PC's UTC now.
    // Returns the row, or nullopt for an event already taken, for another kind,
    // and for one with no producer identity.
    [[nodiscard]] std::optional<AdaptedStationReception> admit(const station::StationEvent& event, const ExchangeEventContext& context, std::string_view input_identity, bool embedded,
                                                               std::int64_t receipt_utc_ms);

private:
    struct EmbeddedInput
    {
        station::DeviceId device{};
        station::Token boot{};
        station::Token input_epoch{};
        SessionStamp stamp{};
    };

    [[nodiscard]] SessionStamp embedded_stamp(const station::EventMeta& meta, const station::DeviceId& device);

    std::uint64_t mPublication{};
    std::uint64_t mLastBoot{};
    std::uint64_t mLastSequence{};
    std::optional<EmbeddedInput> mEmbeddedInput{};
};

} // namespace modem_app::terminal
