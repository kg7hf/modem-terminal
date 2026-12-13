/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reporting_service.hpp"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>

namespace modem_app::terminal
{
namespace
{

constexpr std::string_view form_content_type = "application/x-www-form-urlencoded";

[[nodiscard]] std::string fixed_text(const char* text, std::size_t capacity)
{
    const auto* end = std::find(text, text + capacity, '\0');
    return {text, end};
}

[[nodiscard]] std::string local_refusal(ModuleStatus status)
{
    switch (status)
    {
    case ModuleStatus::busy:
        return "The network provider is busy. Nothing was sent.";
    case ModuleStatus::unavailable:
        return "The network provider is not running. Nothing was sent.";
    case ModuleStatus::stale:
        return "The network provider was replaced. Nothing was sent.";
    case ModuleStatus::invalid:
        return "The network provider refused the request before sending it.";
    default:
        return "The network provider could not take the request. Nothing was sent.";
    }
}

[[nodiscard]] std::string state_text(const ReportingRowValue& row)
{
    switch (row.state)
    {
    case ReportState::previewed:
        return "Not eligible";
    case ReportState::ready:
        return row.automatic_queued ? "Queued automatically" : "Ready to send";
    case ReportState::sending:
        return "Sending";
    case ReportState::http_accepted:
        return "HTTP accepted (" + std::to_string(row.http_status.value_or(0U)) + ")";
    case ReportState::http_refused:
        return "HTTP refused (" + std::to_string(row.http_status.value_or(0U)) + ")";
    case ReportState::not_sent:
        return "Not sent";
    case ReportState::cancelled_before_send:
        return "Cancelled before sending";
    case ReportState::unknown:
        return "Outcome unknown";
    }
    return "Outcome unknown";
}

} // namespace

SettingsResult ReportingRequests::request_send(std::uint64_t id)
{
    if (mClose || mClosed)
    {
        return {false, "Reporting is stopping for this run."};
    }
    if (mSend)
    {
        return {false, "A send is already waiting for the network provider."};
    }
    mSend = id;
    return {true, {}};
}

void ReportingRequests::request_close() noexcept
{
    // A send not yet handed to the client is discarded, never submitted.
    mSend.reset();
    if (!mClosed)
    {
        mClose = true;
    }
}

ReportingRequests::Next ReportingRequests::take() noexcept
{
    if (mClose)
    {
        mCloseTried = true;
        return {true, std::nullopt};
    }
    return {false, std::exchange(mSend, std::nullopt)};
}

void ReportingRequests::closed(bool ok) noexcept
{
    if (ok)
    {
        mClose = false;
        mCloseTried = false;
        mClosed = true;
    }
}

ReportingService::ReportingService(std::string endpoint) : mEndpoint{std::move(endpoint)} {}

void ReportingService::begin_producer(SessionStamp producer) noexcept
{
    if (!mProducer || !(*mProducer == producer))
    {
        mProducer = producer;
        mWatermark = 0U;
    }
}

ReportingIngest ReportingService::ingest(const AleRxObservation& observation)
{
    const auto& stamp = observation.session;
    if (stamp.session == 0U || stamp.generation == 0U || observation.sequence == 0U)
    {
        ++mCounters.rejected_observations;
        return ReportingIngest::invalid_identity;
    }
    if (!mProducer || !(*mProducer == stamp))
    {
        ++mCounters.rejected_observations;
        return ReportingIngest::inactive_producer;
    }
    if (observation.sequence <= mWatermark)
    {
        ++mCounters.rejected_observations;
        return ReportingIngest::stale;
    }
    mWatermark = observation.sequence;
    if (observation.kind != AleRxObservationKind::sounding)
    {
        return ReportingIngest::not_a_sounding;
    }
    make_room();
    ReportingRowValue row{};
    row.id = mNextId++;
    row.observation = observation;
    row.preview = render(observation);
    row.state = row.preview.eligible ? ReportState::ready : ReportState::previewed;
    row.automatic_queued = mSettings.automatic_send && row.preview.eligible && mTransport == ReportingTransport::running;
    row.detail = row.preview.eligible ? std::string{} : row.preview.reason;
    if (mSettings.automatic_send && row.preview.eligible && mTransport == ReportingTransport::absent)
    {
        row.detail = "Automatic send skipped: " + mTransportReason;
        ++mCounters.automatic_skipped;
    }
    mRows.push_back(std::move(row));
    ++mRevision;
    return ReportingIngest::added;
}

void ReportingService::apply_settings(const ReportingSettingsDraft& settings)
{
    if (!settings.automatic_send || settings.reporter != mSettings.reporter || settings.marker != mSettings.marker)
    {
        clear_automatic("Automatic send cancelled after the reporting settings changed; manual Send remains available.");
    }
    mSettings = settings;
    for (auto& row : mRows)
    {
        if (row.attempted)
        {
            continue; // what was handed to the network never changes
        }
        auto fresh = render(row.observation);
        if (fresh.form_body != row.preview.form_body || fresh.eligible != row.preview.eligible || fresh.reason != row.preview.reason)
        {
            row.id = mNextId++;
            row.preview = std::move(fresh);
            row.state = row.preview.eligible ? ReportState::ready : ReportState::previewed;
            row.detail = row.preview.eligible ? std::string{} : row.preview.reason;
        }
    }
    ++mRevision;
}

ModuleStatus ReportingService::transport_absent(std::string reason)
{
    if (mPort != nullptr || mTransport != ReportingTransport::absent)
    {
        return ModuleStatus::invalid;
    }
    mTransportReason = std::move(reason);
    ++mRevision;
    return ModuleStatus::ok;
}

ModuleStatus ReportingService::transport_bound(ReportingPort& port) noexcept
{
    if (mPort != nullptr || mTransport != ReportingTransport::absent)
    {
        return ModuleStatus::invalid;
    }
    mPort = &port;
    mTransport = ReportingTransport::running;
    mTransportReason.clear();
    ++mRevision;
    return ModuleStatus::ok;
}

SettingsResult ReportingService::send(std::uint64_t id)
{
    ReportingRowValue* consumed_automatic = nullptr;
    const auto refuse = [this, &consumed_automatic](std::string reason) -> SettingsResult
    {
        mLastError = reason;
        if (consumed_automatic != nullptr)
        {
            consumed_automatic->detail = "Automatic send cancelled after manual Send was refused: " + reason;
            ++mCounters.automatic_skipped;
        }
        ++mRevision;
        return {false, std::move(reason)};
    };
    const auto found = std::ranges::find(mRows, id, &ReportingRowValue::id);
    if (found == mRows.end())
    {
        return refuse("That preview was replaced or removed. Select the current row.");
    }
    auto& row = *found;
    if (row.automatic_queued)
    {
        // Explicit Send supersedes automatic admission even if it is refused locally.
        row.automatic_queued = false;
        consumed_automatic = &row;
        ++mRevision;
    }
    if (row.attempted)
    {
        return refuse("This report was already handed to the network. A report is never sent twice.");
    }
    if (row.state != ReportState::ready)
    {
        return refuse("This report is not eligible: " + row.preview.reason);
    }
    // The preferences may have changed since the preview was drawn: what is
    // sent must be exactly what the operator saw, and still eligible.
    const auto fresh = render(row.observation);
    if (!fresh.eligible)
    {
        return refuse("This report is no longer eligible: " + fresh.reason);
    }
    if (fresh.form_body != row.preview.form_body)
    {
        return refuse("The preview changed. Select the current row.");
    }
    if (mTransport == ReportingTransport::absent)
    {
        return refuse(mTransportReason);
    }
    if (mTransport != ReportingTransport::running || mPort == nullptr)
    {
        return refuse("Reporting is stopped for this run.");
    }
    if (outgoing() != nullptr)
    {
        return refuse("Another report is being sent.");
    }
    HttpPostRequest request{};
    const auto& body = row.preview.form_body;
    if (mEndpoint.empty() || mEndpoint.size() >= request.url.size() || body.size() > request.body.size())
    {
        return refuse("The report does not fit one request. Nothing was sent.");
    }
    std::ranges::copy(mEndpoint, request.url.begin());
    std::ranges::copy(form_content_type, request.content_type.begin());
    std::ranges::transform(body, request.body.begin(), [](char value) { return static_cast<std::byte>(value); });
    request.body_size = body.size();

    const auto ticket = mPort->submit(request);
    if (!ticket)
    {
        return refuse(local_refusal(ticket.error()));
    }
    row.automatic_queued = false;
    row.attempted = true;
    row.state = ReportState::sending;
    row.ticket = *ticket;
    row.detail = "Handed to the network provider. Waiting for its result.";
    mLastError.clear();
    ++mRevision;
    return {true, {}};
}

void ReportingService::tick()
{
    if (mPort == nullptr || mTransport != ReportingTransport::running) { return; }
    if (auto* row = outgoing(); row != nullptr)
    {
        const auto polled = mPort->poll();
        if (!polled || !*polled)
        {
            return; // still in flight, or the client is going away: close settles it
        }
        if ((*polled)->ticket != *row->ticket)
        {
            mLastError = "The network provider returned a result for another request.";
            ++mRevision;
            return;
        }
        settle(*row, **polled);
        return; // never admit another row while the host is settling a ticket
    }
    if (!automatic_pending()) { return; }
    const auto next = std::ranges::find_if(mRows, [](const ReportingRowValue& row)
    {
        return row.automatic_queued && !row.attempted && row.state == ReportState::ready;
    });
    // Consume before submit: even a local busy/refusal is visible and is not
    // retried automatically. Manual Send remains available without a ticket.
    next->automatic_queued = false;
    ++mRevision;
    const auto sent = send(next->id);
    if (!sent.applied)
    {
        next->detail = "Automatic send skipped: " + sent.error;
        ++mCounters.automatic_skipped;
        ++mRevision;
    }
}

bool ReportingService::automatic_pending() const noexcept
{
    return mSettings.automatic_send && mPort != nullptr && mTransport == ReportingTransport::running && outgoing() == nullptr &&
        std::ranges::any_of(mRows, [](const ReportingRowValue& row)
        {
            return row.automatic_queued && !row.attempted && row.state == ReportState::ready;
        });
}

ModuleStatus ReportingService::close()
{
    clear_automatic("Automatic send cancelled because Reporting is stopping.");
    if (mTransport == ReportingTransport::closed) { return ModuleStatus::ok; }
    if (mPort == nullptr || mTransport == ReportingTransport::absent)
    {
        mTransport = ReportingTransport::closed;
        mTransportReason = "Reporting is stopped for this run.";
        ++mRevision;
        return ModuleStatus::ok;
    }
    mTransport = ReportingTransport::closing; // no new admission before checked close begins
    const auto final_state = mPort->close();
    if (!final_state)
    {
        // Not a delivery result: the binding and the ticket stay for a retry.
        mTransport = ReportingTransport::closing;
        mLastError = "Reporting cleanup needs a retry.";
        ++mRevision;
        return final_state.error();
    }
    if (auto* row = outgoing(); row != nullptr)
    {
        if (final_state->completion && final_state->completion->ticket == *row->ticket)
        {
            settle(*row, *final_state->completion);
        }
        else
        {
            settle_missing(*row, "Reporting stopped before an outcome was read.");
        }
    }
    mPort = nullptr;
    mTransport = ReportingTransport::closed;
    mTransportReason = "Reporting is stopped for this run.";
    mLastError.clear();
    ++mRevision;
    return ModuleStatus::ok;
}

ReportingPanelSnapshot ReportingService::panel() const
{
    ReportingPanelSnapshot out{};
    out.revision = mRevision;
    out.settings = mSettings;
    const HflinkReportSettings settings{mSettings.reporter, mSettings.marker};
    out.rows.reserve(mRows.size());
    for (const auto& row : mRows)
    {
        const auto facts = make_hflink_report_facts(row.observation, settings);
        ReportRow view{};
        view.id = row.id;
        if (facts.have_utc)
        {
            std::array<char, 16U> utc{};
            std::snprintf(utc.data(), utc.size(), "%02u:%02u:%02u", facts.utc_hour % 100U, facts.utc_minute % 100U, facts.utc_second % 100U);
            view.utc = utc.data();
            if (row.observation.utc_basis == AleRxUtcBasis::pc_receipt)
            {
                view.utc += " (PC receipt)"; // display only; the HFLINK report text is unchanged
            }
        }
        else
        {
            view.utc = "No reception UTC";
        }
        view.source = facts.source_kind == AudioSourceKind::device ? "Live sound card" : "Recording replay";
        view.origin = fixed_text(facts.origin.data(), facts.origin.size());
        if (facts.frequency_hz == 0U)
        {
            view.frequency = "Unknown";
        }
        else
        {
            view.frequency = std::to_string(facts.frequency_hz) + " Hz" + (facts.frequency_confirmed ? "" : " (declared, unconfirmed)");
        }
        view.preview = row.preview.form_body;
        view.state = state_text(row);
        view.detail = row.detail;
        if (row.preview.sn_is_estimated)
        {
            if (!view.detail.empty())
            {
                view.detail.append(" · ");
            }
            view.detail.append("SN uses an ALE tone-band SNR estimate.");
        }
        view.live_eligible = row.state == ReportState::ready;
        out.rows.push_back(std::move(view));
    }
    const bool busy = outgoing() != nullptr;
    out.queued = (busy ? 1U : 0U) + static_cast<std::uint64_t>(std::ranges::count(mRows, true, &ReportingRowValue::automatic_queued));
    out.sent_http = mCounters.accepted;
    out.rejected = mCounters.refused;
    out.unknown = mCounters.unknown;
    out.automatic_skipped = mCounters.automatic_skipped;
    out.transport_loaded = mTransport == ReportingTransport::running || mTransport == ReportingTransport::closing;
    out.can_send_one = mTransport == ReportingTransport::running && !busy;
    out.can_disable = out.transport_loaded;
    switch (mTransport)
    {
    case ReportingTransport::absent:
        out.status = "Reporting unavailable";
        out.send_reason = mTransportReason;
        break;
    case ReportingTransport::running:
        out.status = mSettings.automatic_send ? "Automatic reporting: new eligible live soundings are queued" :
            "Manual reporting: only Send selected report posts";
        out.send_reason = busy ? "Another report is being sent." : std::string{};
        break;
    case ReportingTransport::closing:
        out.status = "Reporting is stopping";
        out.send_reason = "Reporting is stopping.";
        break;
    case ReportingTransport::closed:
        out.status = "Reporting stopped for this run";
        out.send_reason = mTransportReason;
        break;
    }
    out.error = mLastError;
    return out;
}

HflinkReportPreview ReportingService::render(const AleRxObservation& observation) const
{
    return make_hflink_report(make_hflink_report_facts(observation, HflinkReportSettings{mSettings.reporter, mSettings.marker}));
}

void ReportingService::settle(ReportingRowValue& row, const HttpCompletion& completion)
{
    const auto diagnostic = fixed_text(completion.diagnostic.data(), completion.diagnostic.size());
    switch (completion.outcome)
    {
    case HttpOutcome::http_response:
        // Only a supplied final status counts. Missing or malformed is never
        // an acceptance.
        if (completion.http_status && *completion.http_status >= 100U && *completion.http_status <= 599U)
        {
            row.http_status = completion.http_status;
            const auto code = std::to_string(*completion.http_status);
            if (*completion.http_status >= 200U && *completion.http_status <= 299U)
            {
                row.state = ReportState::http_accepted;
                row.detail = "HTTP " + code + ": the server accepted the request. This does not confirm the report was published.";
                ++mCounters.accepted;
            }
            else
            {
                row.state = ReportState::http_refused;
                row.detail = "HTTP " + code + ": the server refused the request.";
                ++mCounters.refused;
            }
            break;
        }
        settle_missing(row, "No valid final HTTP status was read.");
        return;
    case HttpOutcome::not_sent:
        row.state = ReportState::not_sent;
        row.detail = diagnostic.empty() ? "Nothing reached the server." : "Nothing reached the server: " + diagnostic;
        ++mCounters.not_sent;
        break;
    case HttpOutcome::cancelled_before_send:
        row.state = ReportState::cancelled_before_send;
        row.detail = "Stopped before anything was sent.";
        ++mCounters.cancelled;
        break;
    case HttpOutcome::unknown:
    default:
        settle_missing(row, diagnostic.empty() ? "The request may or may not have reached the server." : diagnostic);
        return;
    }
    row.ticket.reset();
    ++mRevision;
}

void ReportingService::settle_missing(ReportingRowValue& row, std::string_view why)
{
    row.state = ReportState::unknown;
    row.detail = std::string{why} + " It is never sent again.";
    row.ticket.reset();
    ++mCounters.unknown;
    ++mRevision;
}

ReportingRowValue* ReportingService::outgoing() noexcept
{
    const auto found = std::ranges::find(mRows, ReportState::sending, &ReportingRowValue::state);
    return found == mRows.end() ? nullptr : &*found;
}

const ReportingRowValue* ReportingService::outgoing() const noexcept
{
    const auto found = std::ranges::find(mRows, ReportState::sending, &ReportingRowValue::state);
    return found == mRows.end() ? nullptr : &*found;
}

void ReportingService::make_room()
{
    // The oldest row goes first, but never the one being sent.
    while (mRows.size() >= reporting_row_capacity)
    {
        const auto victim = std::ranges::find_if(mRows, [](const ReportingRowValue& row) { return row.state != ReportState::sending; });
        if (victim == mRows.end())
        {
            return;
        }
        if (victim->automatic_queued) { ++mCounters.automatic_skipped; }
        mRows.erase(victim);
        ++mCounters.evicted;
    }
}

void ReportingService::clear_automatic(std::string_view reason)
{
    bool changed = false;
    for (auto& row : mRows)
    {
        if (row.automatic_queued)
        {
            row.automatic_queued = false;
            row.detail = reason;
            changed = true;
        }
    }
    if (changed) { ++mRevision; }
}

} // namespace modem_app::terminal
