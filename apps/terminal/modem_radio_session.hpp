/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The radio an embedded modem drives, as modem-terminal follows it: when the
// modem's radio records are read, when a setup may be sent, and what is known
// of a setup that was sent.
//
// 50K view: an embedded modem owns its radio. It lists the radios its firmware
// can drive, keeps one saved setup, and reports what it bound. This class
// settles when those records are asked for and whether the operator's setup
// may go to the modem now, and it keeps what the modem answered as the modem
// gave it. It opens no port and talks to no radio: the PC's own radio module
// has no part in it.
//
// Detailed view: a state machine with no I/O of its own, as SettingsSync is.
// The station runtime tells it each turn how the modem's session stands and
// sends the one request it returns. The records are read once when a session
// that lists ReadRadio begins, after a config_change the modem publishes in
// this session, after every final answer to an ApplyRadio, and when the
// operator asks. Reads are coalesced: one is outstanding at a time and any
// number of reasons while it is out make one more. After a setup the modem
// saved, the binding is read again four more times, 1, 2, 4 and 8 seconds
// apart, whatever those reads show. The modem publishes nothing when its
// radio service has acted on the setup, and a binding does not say which
// setup it came from, so a binding that looks finished may be the one from
// before. Then the reads stop until something above asks again. Nothing is
// read on a timer otherwise, so a connection at rest carries no radio traffic.
//
// Every session of the modem (a new connection, a move of the station, a
// restart of the modem's station) is a new edit scope. The records of the
// earlier scope are dropped, results that belong to it are ignored, and a
// setup drawn up on it is refused here and never sent. A setup is sent only
// when the modem lists ApplyRadio, its records are held, it said a radio
// change is admitted now, and the setup passes the modem's own catalog rules
// (station::check_radio_setup). The answers are kept apart: accepted is not
// saved, saved is not a radio connected, and no answer is an unknown outcome
// that the next read settles.
//
// 5th-grade view: the radio belongs to the box on the cable. This is the
// clerk who asks the box what radios it can work and which one it is using,
// hands it the operator's choice only when the box says it can take one, and
// writes down exactly what the box answered.

#include "shared/station/ale_contract.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace modem_app::terminal
{

// How the modem's session stands this turn, from the station provider.
struct ModemRadioLink
{
    bool connected{};               // The session is up and the modem's state has been read.
    station::Binding binding{};     // The provider's binding: a new one for every session.
    station::Token station_epoch{}; // The modem's station epoch, which an ApplyRadio carries.
    bool can_read{};                // The modem lists ReadRadio.
    bool can_apply{};               // The modem lists ApplyRadio.
};

enum class ModemRadioAvailability : std::uint8_t
{
    not_connected, // There is no modem session.
    not_offered,   // The modem lists no radio operations: older firmware, or no radio service.
    reading,       // The first read of this session has not finished.
    known,         // The modem's radio records are held.
    unreadable     // The first read of this session failed; read_fault says why.
};

enum class ModemRadioApplyPhase : std::uint8_t
{
    none,      // Nothing was asked in this session.
    refused,   // Not sent, or rejected by the modem: nothing changed.
    sending,   // On its way; the modem has not answered.
    accepted,  // The modem took it and is saving it.
    completed, // Saved, and handed to the modem's radio service. It does not say a radio is connected.
    failed,    // Accepted, then not saved.
    unknown    // No answer: it may or may not be saved.
};

struct ModemRadioView
{
    std::uint64_t revision{}; // Moves whenever anything below changed.
    ModemRadioAvailability availability{ModemRadioAvailability::not_connected};
    bool have_info{};
    station::RadioInfo info{};   // The modem's records as last read; meaningful with have_info.
    std::uint64_t info_serial{}; // Moves with every read that brought records.
    std::uint64_t edit_scope{};  // The session these records belong to.
    bool reading{};              // A read is due or outstanding.
    std::string read_fault{};    // Why the last read brought nothing; empty when it did.
    bool can_apply{};            // A setup that passes the catalog would be sent now.
    std::string apply_blocked{}; // Why not, in words; empty when can_apply.
    ModemRadioApplyPhase apply_phase{ModemRadioApplyPhase::none};
    std::string apply_message{}; // What became of the last setup, in words.
    station::BoundedList<station::FieldError, station::max_field_errors> apply_errors{};
};

// The one request to send now.
struct ModemRadioStep
{
    enum class Kind : std::uint8_t
    {
        none,
        read,
        apply
    };
    Kind kind{Kind::none};
    station::RadioSetup setup{}; // For apply.
};

// The words for a modem that lists no radio operations.
[[nodiscard]] std::string_view modem_radio_not_offered_text() noexcept;

class ModemRadioSession final
{
public:
    // Before any session: nothing may be applied, and the view says to connect.
    ModemRadioSession();

    // Called every turn with how the session stands. Returns the one request to
    // send now, if any; the caller answers with sent() or not_sent() before the
    // next turn.
    [[nodiscard]] ModemRadioStep observe(const ModemRadioLink& link, std::uint64_t now_ms);
    void sent(ModemRadioStep::Kind kind, std::uint64_t correlation);
    void not_sent(ModemRadioStep::Kind kind, std::string_view reason, std::uint64_t now_ms);
    // Any command result the provider published. One that is not an answer to
    // this session's own request in the present scope changes nothing.
    void result(const station::StationCommandResult& result, std::uint64_t now_ms);
    // The modem published a config_change in this session.
    void config_changed() noexcept;
    // The operator asked to see the records afresh, or opened the Radio page.
    void refresh() noexcept;
    // The operator's setup, drawn up on the records of edit_scope. Returns
    // empty when it will be sent, else the reason it was refused; a refused
    // setup is never sent.
    [[nodiscard]] std::string apply(const station::RadioSetup& setup, std::uint64_t edit_scope);

    [[nodiscard]] const ModemRadioView& view() const noexcept { return mView; }

private:
    void enter(const ModemRadioLink& link);
    void leave();
    void touch();
    void refuse(std::string reason);
    void take_read(const station::StationCommandResult& result);
    void take_apply(const station::StationCommandResult& result, std::uint64_t now_ms);
    void settle_follow_ups(std::uint64_t now_ms);
    [[nodiscard]] std::string blocked() const;

    ModemRadioView mView{};
    bool mBound{}; // A session is being followed.
    ModemRadioLink mLink{};
    bool mDirty{};                 // A read is due.
    std::uint64_t mNotBefore{};    // A refused request is not asked again before this.
    ModemRadioStep::Kind mAsked{}; // What observe() last returned, until sent() or not_sent().
    std::optional<std::uint64_t> mReadCorrelation{};
    std::optional<std::uint64_t> mApplyCorrelation{};
    std::optional<station::RadioSetup> mPendingApply{}; // Admitted here, not yet sent.
    unsigned mFollowUps{};                              // Reads still owed after a saved setup.
    std::uint64_t mFollowUpDue{};
    std::uint64_t mFollowUpDelay{};
};

} // namespace modem_app::terminal
