/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_station_panel_contract.hpp"

#include "terminal/host_records.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// ============================================================================
// V1-02: durable directional LQA and call/exchange history. A bounded local
// model of DIRECTED exchanges - who called whom, on which confirmed
// frequency, when, and how it actually ended - with the peer's own LQA
// report attached only when the link carried one (a coincident sounding is
// not a directed reply and never appears here; soundings live in the local
// LQA history). Restored rows are display-only: they never re-enter the
// protocol, never trigger HFLINK, never fabricate a measurement, and are
// never treated as fresh reception. No generic database framework - the
// same bounded versioned text codec every store here uses.
// ============================================================================

// How one directed exchange stands. request_sent and peer_report_received
// are progress; the rest are terminal. A timeout is NO RESPONSE, an operator
// stop is CANCELLED, and an infrastructure error is FAILED - distinguishable
// because the runtime classifies them from the protocol's own abort reasons,
// never guessed from silence.
enum class StationExchangeOutcome : std::uint8_t
{
    request_sent,
    linked,
    peer_report_received,
    no_response,
    cancelled,
    failed,
    unlinked
};

// One observation-side event the station runtime publishes at its existing
// link-transition and abort-classification sites. The sequence is monotonic
// for poll dedup; utc_ms zero means the time was unknown (never invented).
struct StationExchangeEvent
{
    std::uint64_t sequence{};
    // The runtime's OWN identity for the exchange/request this event belongs
    // to, separate from the publication sequence: repeated calls to the same
    // peer stay separate records, and a later unsolicited report can never
    // be attributed to an earlier call. Zero is invalid.
    std::uint64_t exchange_id{};
    SessionStamp session{};
    std::int64_t utc_ms{};
    // Both identities at EVENT time: saved history survives a later edit of
    // the station's own address.
    std::string own_address;
    std::string peer;
    // EVENT-TIME values, captured by the runtime when it emitted the event:
    // history is never reconstructed from current snapshot values after a
    // retune, and a missing value stays absent.
    std::optional<std::uint64_t> confirmed_frequency_hz;
    std::optional<double> local_snr_db;        // signed estimated SNR at event time
    std::optional<std::uint8_t> local_ber_code; // true A.5.4.2 code at event time
    bool local_origin{}; // true: we called; false: the peer called us
    bool lqa_requested{};
    StationExchangeOutcome outcome{StationExchangeOutcome::request_sent};
    std::optional<StationPeerLqa> peer_lqa; // only with peer_report_received
    // Carries the finer truth when outcomes share a bucket: a response
    // timeout and an ACK timeout both say so here.
    std::string detail;
};

// One folded exchange: opened by request_sent, updated by progress, closed
// by a terminal outcome. Unknowns stay visibly unknown: a missing frequency,
// time or report is absent, never defaulted.
struct ExchangeRecord
{
    std::uint64_t exchange_id{}; // the runtime's identity, never the sequence
    std::string own_address;     // who WE were at event time
    std::string peer;
    std::optional<std::uint64_t> confirmed_frequency_hz; // at event time
    std::int64_t started_utc_ms{}; // 0 = unknown
    std::int64_t last_utc_ms{};    // 0 = unknown
    bool local_origin{};
    bool lqa_requested{};
    StationExchangeOutcome outcome{StationExchangeOutcome::request_sent};
    std::optional<double> local_snr_db;         // event-time local estimate
    std::optional<std::uint8_t> local_ber_code; // event-time true code
    std::optional<StationPeerLqa> peer_report;
    std::int64_t peer_report_utc_ms{}; // 0 = unknown/none
    std::string detail;
    // Visible evidence states, never a fabricated finished outcome: a record
    // still open when its events stopped (superseded, evicted ring, restart)
    // says so instead of claiming a terminal result.
    bool evidence_incomplete{};
    // True for rows loaded from disk: display-only history from an earlier
    // run, never fresh reception and never a protocol input.
    bool restored{};
};

enum class ExchangeAdmission : std::uint8_t
{
    recorded,
    duplicate, // at or below the admitted event watermark
    invalid    // zero exchange identity, no peer, or an unknown outcome byte
};

// What actually happened to the history ON DISK - queued, written, failed,
// load-failed - so no onscreen row ever implies durability it does not have.
enum class ExchangePersistPhase : std::uint8_t
{
    disabled,    // no path configured
    loaded,      // restored (or empty) and nothing waiting
    load_failed, // the saved file was rejected or unreadable; it is PRESERVED
                 // unchanged and no save will overwrite it this run
    queued,      // newer history exists in memory than on disk
    written,     // the latest history reached disk
    write_failed // bounded retries exhausted; the queued state remains visible
};

struct ExchangePersistence
{
    ExchangePersistPhase phase{ExchangePersistPhase::disabled};
    std::string detail{};
    std::uint64_t written{};
    std::uint64_t failed_writes{};
};

struct ExchangeHistorySnapshot
{
    // Newest exchange first; value copies only.
    std::vector<ExchangeRecord> exchanges{};
    std::uint64_t evictions{};
    std::uint64_t rejected{};
    ExchangePersistence persistence{};
};

inline constexpr std::size_t exchange_history_capacity = 128U;

// The codec as free functions, so the asynchronous writer can serialize a
// COPIED record set off the control thread; the members delegate here.
[[nodiscard]] ModuleStatus save_exchange_history(const std::filesystem::path& path, std::span<const ExchangeRecord> records);

class AleExchangeHistory
{
public:
    // Folds one published event, keyed on the runtime's exchange_id - never
    // on peer or sequence, so repeated calls to one peer stay separate and
    // an unsolicited report (its own id) never attaches to a prior call.
    // The owned transition path feeds this BEFORE any UI-snapshot eviction;
    // UI polling is a reader, not what makes history durable. Repeats at or
    // below the sequence watermark are duplicates; an event for an id whose
    // record is absent opens one (history survives a restart mid-link, the
    // gap marked as incomplete evidence rather than invented).
    [[nodiscard]] ExchangeAdmission admit(const StationExchangeEvent& event);

    [[nodiscard]] ExchangeHistorySnapshot snapshot() const;

    // Persistence over the house codec (ale-exchange-history-1, atomic
    // writer): a missing file or empty path loads as empty; a malformed or
    // oversized file is ModuleStatus::invalid with the file preserved
    // unchanged; loading marks every row restored and never touches the
    // event watermark, so replayed history cannot shadow live events.
    [[nodiscard]] ModuleStatus load(const std::filesystem::path& path);
    [[nodiscard]] ModuleStatus save(const std::filesystem::path& path) const;

    // The largest exchange identity in the history, restored rows included:
    // a new run seeds its identities ABOVE this, so saved ids never collide
    // across restarts and {id, restored} stays a unique display key.
    [[nodiscard]] std::uint64_t highest_exchange_id() const noexcept;

    // The storage-order copy the asynchronous writer serializes.
    [[nodiscard]] std::vector<ExchangeRecord> records_oldest_first() const { return mExchanges; }

    void reset() noexcept;

private:
    [[nodiscard]] ExchangeRecord* find(std::uint64_t exchange_id);
    void append(ExchangeRecord record);

    std::vector<ExchangeRecord> mExchanges; // oldest first, bounded
    std::uint64_t mWatermark{};
    std::uint64_t mEvictions{};
    std::uint64_t mRejected{};
};

} // namespace modem_app::terminal
