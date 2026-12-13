/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "hflink_observation.hpp"
#include "module_registry.hpp"
#include "reporting_panel_contract.hpp"

#include "terminal/http.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// ============================================================================
// HFLINK reporting, host side: a bounded window of previewed soundings and
// one request at a time. Only the serialized control worker reaches the port.
// Manual send chooses one existing eligible row; enabled automatic reporting
// queues only new eligible live soundings and submits from tick(). Ingest and
// settings changes never post. A row handed to the provider is never retried,
// and HTTP acceptance never claims that the report was published.
// ============================================================================

inline constexpr std::size_t reporting_row_capacity = 64U;

// The HTTP client as the service reaches it. The host binds it to one module
// and session in its registry; tests bind a fake.
class ReportingPort
{
public:
    [[nodiscard]] virtual ModuleResult<HttpTicket> submit(const HttpPostRequest& request) noexcept = 0;
    [[nodiscard]] virtual ModuleResult<std::optional<HttpCompletion>> poll() noexcept = 0;
    // Stops, drains and releases the client. Busy or failed is not a result:
    // the caller keeps the binding and retries.
    [[nodiscard]] virtual ModuleResult<HttpClientFinal> close() noexcept = 0;

protected:
    ~ReportingPort() = default;
};

enum class ReportState : std::uint8_t
{
    previewed,             // not eligible; the reason says why
    ready,                 // eligible, never attempted
    sending,               // handed to the client with a ticket
    http_accepted,         // a final 2xx status was read
    http_refused,          // a final non-2xx status was read
    not_sent,              // the client proved nothing reached the server
    cancelled_before_send, // stopped before anything was handed to the network
    unknown                // it may or may not have arrived
};

// Why an observation did or did not become a row. The first failed rule
// names itself.
enum class ReportingIngest : std::uint8_t
{
    added,
    not_a_sounding,    // admitted against the watermark, but only soundings report
    invalid_identity,  // session, generation or sequence is zero
    inactive_producer, // not the producer the host activated (or none is)
    stale              // at or below the active producer's admitted watermark
};

struct ReportingRowValue
{
    std::uint64_t id{};
    AleRxObservation observation{};
    HflinkReportPreview preview{};
    ReportState state{ReportState::previewed};
    bool attempted{};
    bool automatic_queued{};
    std::optional<HttpTicket> ticket{};
    std::optional<std::uint16_t> http_status{};
    std::string detail{};
};

struct ReportingCounters
{
    std::uint64_t accepted{};
    std::uint64_t refused{};
    std::uint64_t not_sent{};
    std::uint64_t cancelled{};
    std::uint64_t unknown{};
    std::uint64_t evicted{};
    std::uint64_t rejected_observations{};
    std::uint64_t automatic_skipped{}; // local refusal or bounded queue eviction, never HTTP rejection
};

enum class ReportingTransport : std::uint8_t
{
    absent,  // no network provider; the reason says why
    running, // bound and admitting
    closing, // a checked close is still owed: the binding stays
    closed   // closed for this run; saved automatic preference cannot reopen it
};

// The operator's queued Reporting commands, as the control worker takes
// them. Disable wins: once a close is queued, a send still waiting is
// discarded, and no new send is accepted for the rest of the run. A close
// the client could not finish yet stays owed and is retried.
class ReportingRequests
{
public:
    struct Next
    {
        bool close{};
        std::optional<std::uint64_t> send{};
    };

    [[nodiscard]] SettingsResult request_send(std::uint64_t id);
    void request_close() noexcept;
    // The worker's next step: the close, if one is queued or owed, else the
    // waiting send, if any.
    [[nodiscard]] Next take() noexcept;
    // The checked close's result; a failed close stays owed.
    void closed(bool ok) noexcept;

    // New work the worker has not taken yet.
    [[nodiscard]] bool fresh() const noexcept { return mSend.has_value() || (mClose && !mCloseTried); }
    // A close already tried and still to retry on the worker's tick.
    [[nodiscard]] bool owed() const noexcept { return mClose && mCloseTried; }

private:
    std::optional<std::uint64_t> mSend{};
    bool mClose{};
    bool mCloseTried{};
    bool mClosed{};
};

class ReportingService
{
public:
    // The endpoint is fixed by the host: the production endpoint in the
    // terminal, a loopback address in tests. The operator cannot change it.
    explicit ReportingService(std::string endpoint);

    // The host activates the ONE producer explicitly when the actual ALE
    // source changes. Re-beginning the SAME producer keeps its watermark, so a
    // route rebound on the same capture cannot re-add old observations; a new
    // producer starts its own sequence and a late arrival from the old one is
    // refused. The watermark is independent of the rows, so evicting a row
    // never lets its observation back in.
    void begin_producer(SessionStamp producer) noexcept;
    [[nodiscard]] ReportingIngest ingest(const AleRxObservation& observation);

    // Applies validated preferences. Rows never attempted are rendered again;
    // a row whose body or eligibility changed gets a FRESH id, so a click on
    // the old preview is refused. An attempted row never changes.
    void apply_settings(const ReportingSettingsDraft& settings);

    // The binding is set once, at startup, before any port is held: a held
    // port, running or still owed its checked close, is never replaced or
    // dropped (its tickets would no longer mean anything). Either call then
    // answers invalid and the existing binding stays.
    [[nodiscard]] ModuleStatus transport_absent(std::string reason);
    [[nodiscard]] ModuleStatus transport_bound(ReportingPort& port) noexcept;

    // The one explicit send. Admission is serialized and revalidates the row
    // id, that it was never attempted, its eligibility and exact body under
    // the current settings, the transport and capacity. A refusal leaves the
    // row without a ticket and is a LOCAL refusal, never an HTTP one. A manual
    // attempt also consumes any automatic candidate, even on local refusal.
    [[nodiscard]] SettingsResult send(std::uint64_t id);

    // Polls one existing ticket and returns, or submits at most one queued
    // automatic row. A local refusal consumes that automatic attempt.
    void tick();

    // Stops reporting for this run: the port is closed and released only once
    // the checked close succeeds. Busy keeps the binding and the ticket; call
    // again. Only after a successful close is the client's final completion
    // consumed, or a missing outcome recorded as unknown.
    [[nodiscard]] ModuleStatus close();

    [[nodiscard]] const std::vector<ReportingRowValue>& rows() const noexcept { return mRows; }
    [[nodiscard]] const ReportingCounters& counters() const noexcept { return mCounters; }
    [[nodiscard]] ReportingTransport transport() const noexcept { return mTransport; }
    // True while one report is handed to the client and its outcome is unread.
    [[nodiscard]] bool sending() const noexcept { return outgoing() != nullptr; }
    // Runnable automatic work only; an unread ticket owns the next tick.
    [[nodiscard]] bool automatic_pending() const noexcept;
    [[nodiscard]] const ReportingSettingsDraft& settings() const noexcept { return mSettings; }
    [[nodiscard]] std::uint64_t revision() const noexcept { return mRevision; }

    // A value copy for the Reporting tab.
    [[nodiscard]] ReportingPanelSnapshot panel() const;

private:
    [[nodiscard]] HflinkReportPreview render(const AleRxObservation& observation) const;
    void settle(ReportingRowValue& row, const HttpCompletion& completion);
    void settle_missing(ReportingRowValue& row, std::string_view why);
    [[nodiscard]] ReportingRowValue* outgoing() noexcept;
    [[nodiscard]] const ReportingRowValue* outgoing() const noexcept;
    void make_room();
    void clear_automatic(std::string_view reason);

    std::string mEndpoint{};
    ReportingSettingsDraft mSettings{};
    std::vector<ReportingRowValue> mRows{};
    std::optional<SessionStamp> mProducer{};
    std::uint64_t mWatermark{};
    std::uint64_t mNextId{1U};
    std::uint64_t mRevision{1U};
    ReportingCounters mCounters{};
    ReportingTransport mTransport{ReportingTransport::absent};
    std::string mTransportReason{"The network provider is not installed."};
    ReportingPort* mPort{};
    std::string mLastError{};
};

} // namespace modem_app::terminal
