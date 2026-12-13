/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ale_exchange_history.hpp"

#include "platform/file_io.hpp"

#include <algorithm>
#include <array>
#include <iomanip>
#include <locale>
#include <sstream>

namespace modem_app::terminal
{
namespace
{

constexpr std::string_view version{"ale-exchange-history-1"};
// 128 records of quoted addresses, numbers and a bounded detail fit well
// inside this; anything larger is not an exchange-history file.
constexpr std::size_t maximum_history_bytes = 64U * 1024U;
constexpr std::size_t maximum_detail_bytes = 96U;

[[nodiscard]] constexpr bool terminal_outcome(StationExchangeOutcome outcome) noexcept
{
    switch (outcome)
    {
    case StationExchangeOutcome::no_response:
    case StationExchangeOutcome::cancelled:
    case StationExchangeOutcome::failed:
    case StationExchangeOutcome::unlinked:
        return true;
    case StationExchangeOutcome::request_sent:
    case StationExchangeOutcome::linked:
    case StationExchangeOutcome::peer_report_received:
        return false;
    }
    return false;
}

[[nodiscard]] constexpr bool known_outcome(std::uint8_t value) noexcept
{
    return value <= static_cast<std::uint8_t>(StationExchangeOutcome::unlinked);
}

[[nodiscard]] std::string bounded_detail(const std::string& detail)
{
    // Bounded, visibly: a cut detail says so rather than pretending to be whole.
    if (detail.size() <= maximum_detail_bytes)
    {
        return detail;
    }
    return detail.substr(0, maximum_detail_bytes - 2U) + "..";
}

} // namespace

ExchangeAdmission AleExchangeHistory::admit(const StationExchangeEvent& event)
{
    if (event.exchange_id == 0U || event.peer.empty() || !known_outcome(static_cast<std::uint8_t>(event.outcome)))
    {
        ++mRejected;
        return ExchangeAdmission::invalid;
    }
    if (event.sequence <= mWatermark)
    {
        ++mRejected;
        return ExchangeAdmission::duplicate;
    }
    mWatermark = event.sequence;

    ExchangeRecord* record = find(event.exchange_id);
    if (record == nullptr)
    {
        // A fresh exchange - or the tail of one whose beginning this run
        // never saw (restart mid-link, ring overflow). The gap is visible
        // evidence, never an invented beginning.
        ExchangeRecord opened;
        opened.exchange_id = event.exchange_id;
        opened.own_address = event.own_address;
        opened.peer = event.peer;
        opened.confirmed_frequency_hz = event.confirmed_frequency_hz;
        opened.started_utc_ms = event.utc_ms;
        opened.local_origin = event.local_origin;
        opened.lqa_requested = event.lqa_requested;
        opened.evidence_incomplete = event.outcome != StationExchangeOutcome::request_sent;
        append(std::move(opened));
        record = &mExchanges.back();
    }
    // Event-time values only; a terminal record never reopens (a late event
    // for a finished exchange marks the evidence inconsistent instead).
    if (terminal_outcome(record->outcome))
    {
        record->evidence_incomplete = true;
        record->detail = bounded_detail(record->detail.empty() ? "a later event arrived after the terminal outcome"
                                                               : record->detail);
        return ExchangeAdmission::recorded;
    }
    record->last_utc_ms = event.utc_ms != 0 ? event.utc_ms : record->last_utc_ms;
    if (event.confirmed_frequency_hz)
    {
        record->confirmed_frequency_hz = event.confirmed_frequency_hz;
    }
    if (event.local_snr_db)
    {
        record->local_snr_db = event.local_snr_db;
    }
    if (event.local_ber_code)
    {
        record->local_ber_code = event.local_ber_code;
    }
    if (event.outcome == StationExchangeOutcome::peer_report_received && event.peer_lqa)
    {
        // Fresh acceptance only, bound to THIS exchange by its identity: two
        // later identical values are two reports, and presence in some
        // snapshot is never one.
        record->peer_report = event.peer_lqa;
        record->peer_report_utc_ms = event.utc_ms;
    }
    record->outcome = event.outcome;
    if (!event.detail.empty())
    {
        record->detail = bounded_detail(event.detail);
    }
    return ExchangeAdmission::recorded;
}

void AleExchangeHistory::append(ExchangeRecord record)
{
    if (mExchanges.size() >= exchange_history_capacity)
    {
        // Oldest first: the ring is bounded, and the eviction is counted
        // rather than silent.
        mExchanges.erase(mExchanges.begin());
        ++mEvictions;
    }
    mExchanges.push_back(std::move(record));
}

ExchangeRecord* AleExchangeHistory::find(std::uint64_t exchange_id)
{
    // Restored rows live in their own namespace: a live event can never
    // select, merge with or mutate display-only history from an earlier run.
    const auto found = std::ranges::find_if(
        mExchanges, [&](const ExchangeRecord& record) { return !record.restored && record.exchange_id == exchange_id; });
    return found == mExchanges.end() ? nullptr : &*found;
}

ExchangeHistorySnapshot AleExchangeHistory::snapshot() const
{
    ExchangeHistorySnapshot out;
    out.exchanges.assign(mExchanges.rbegin(), mExchanges.rend()); // newest first
    out.evictions = mEvictions;
    out.rejected = mRejected;
    return out;
}

ModuleStatus save_exchange_history(const std::filesystem::path& path, std::span<const ExchangeRecord> records)
{
    if (path.empty())
    {
        return ModuleStatus::ok; // a valid no-op, like every store here
    }
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << version << '\n' << records.size() << '\n';
    for (const auto& record : records)
    {
        output << record.exchange_id << ' ' << std::quoted(record.own_address) << ' ' << std::quoted(record.peer) << ' '
               << (record.confirmed_frequency_hz ? *record.confirmed_frequency_hz : 0U) << ' ' << record.started_utc_ms << ' '
               << record.last_utc_ms << ' ' << static_cast<unsigned>(record.local_origin) << ' '
               << static_cast<unsigned>(record.lqa_requested) << ' ' << static_cast<unsigned>(record.outcome) << ' ';
        // Optionals are written as present-flag plus value, never a default
        // pretending to be a measurement.
        output << static_cast<unsigned>(record.local_snr_db.has_value()) << ' ' << (record.local_snr_db ? *record.local_snr_db : 0.0) << ' ';
        output << static_cast<unsigned>(record.local_ber_code.has_value()) << ' '
               << static_cast<unsigned>(record.local_ber_code ? *record.local_ber_code : 0U) << ' ';
        const auto& report = record.peer_report;
        output << static_cast<unsigned>(report.has_value()) << ' ';
        output << static_cast<unsigned>(report && report->ber_code ? 1U : 0U) << ' ' << static_cast<unsigned>(report && report->ber_code ? *report->ber_code : 0U) << ' ';
        output << static_cast<unsigned>(report && report->sinad_db ? 1U : 0U) << ' ' << static_cast<unsigned>(report && report->sinad_db ? *report->sinad_db : 0U) << ' ';
        output << static_cast<unsigned>(report && report->multipath_ms ? 1U : 0U) << ' ' << static_cast<unsigned>(report && report->multipath_ms ? *report->multipath_ms : 0U) << ' ';
        output << record.peer_report_utc_ms << ' ' << static_cast<unsigned>(record.evidence_incomplete) << ' '
               << std::quoted(record.detail) << '\n';
    }
    const auto text = output.str();
    if (text.size() >= maximum_history_bytes)
    {
        return ModuleStatus::invalid;
    }
    std::error_code error;
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), error);
    }
    if (error)
    {
        return ModuleStatus::failed;
    }
    const auto written = write_text_file_atomic(path, text);
    return written.is_ok() ? ModuleStatus::ok : ModuleStatus::failed;
}

ModuleStatus AleExchangeHistory::save(const std::filesystem::path& path) const
{
    return save_exchange_history(path, mExchanges);
}

std::uint64_t AleExchangeHistory::highest_exchange_id() const noexcept
{
    std::uint64_t highest{};
    for (const auto& record : mExchanges)
    {
        highest = std::max(highest, record.exchange_id);
    }
    return highest;
}

ModuleStatus AleExchangeHistory::load(const std::filesystem::path& path)
{
    std::error_code error;
    const bool present = std::filesystem::exists(path, error);
    if (error)
    {
        return ModuleStatus::failed;
    }
    if (path.empty() || !present)
    {
        return ModuleStatus::ok; // nothing saved yet: empty history, no error
    }
    static std::array<char, maximum_history_bytes> buffer; // host control path only
    const auto loaded = read_text_file(path, buffer);
    if (!loaded)
    {
        const bool oversized = loaded.error().code == ::modem::common::StatusCode::buffer_too_small;
        return oversized ? ModuleStatus::invalid : ModuleStatus::failed;
    }
    std::istringstream input(std::string(buffer.data(), loaded.value()));
    input.imbue(std::locale::classic());
    std::string header;
    std::size_t count{};
    if (!(input >> header) || header != version || !(input >> count) || count > exchange_history_capacity)
    {
        return ModuleStatus::invalid; // preserved unchanged, visibly
    }
    std::vector<ExchangeRecord> restored;
    restored.reserve(count);
    for (std::size_t index = 0U; index < count; ++index)
    {
        ExchangeRecord record;
        unsigned long long frequency{};
        unsigned local_origin{}, lqa_requested{}, outcome{}, snr_present{}, ber_present{}, ber_value{}, report_present{};
        unsigned rb_present{}, rb_value{}, rs_present{}, rs_value{}, rm_present{}, rm_value{}, incomplete{};
        double snr_value{};
        if (!(input >> record.exchange_id >> std::quoted(record.own_address) >> std::quoted(record.peer) >> frequency >>
              record.started_utc_ms >> record.last_utc_ms >> local_origin >> lqa_requested >> outcome >> snr_present >> snr_value >>
              ber_present >> ber_value >> report_present >> rb_present >> rb_value >> rs_present >> rs_value >> rm_present >>
              rm_value >> record.peer_report_utc_ms >> incomplete >> std::quoted(record.detail)) ||
            record.exchange_id == 0U || record.peer.empty() ||
            // Validate the WIDE values before any narrowing: 256 must never
            // wrap into request_sent, and every presence flag is exactly 0/1.
            outcome > static_cast<unsigned>(StationExchangeOutcome::unlinked) ||
            local_origin > 1U || lqa_requested > 1U || incomplete > 1U || snr_present > 1U || ber_present > 1U ||
            report_present > 1U || rb_present > 1U || rs_present > 1U || rm_present > 1U || ber_value > 0xFFU ||
            rb_value > 0xFFU || rs_value > 0xFFU || rm_value > 0xFFU)
        {
            return ModuleStatus::invalid; // the file stays preserved unchanged
        }
        if (frequency != 0U)
        {
            record.confirmed_frequency_hz = frequency;
        }
        record.local_origin = local_origin != 0U;
        record.lqa_requested = lqa_requested != 0U;
        record.outcome = static_cast<StationExchangeOutcome>(outcome);
        if (snr_present != 0U)
        {
            record.local_snr_db = snr_value;
        }
        if (ber_present != 0U)
        {
            record.local_ber_code = static_cast<std::uint8_t>(ber_value);
        }
        if (report_present != 0U)
        {
            StationPeerLqa report;
            if (rb_present != 0U)
            {
                report.ber_code = static_cast<std::uint8_t>(rb_value);
            }
            if (rs_present != 0U)
            {
                report.sinad_db = static_cast<std::uint8_t>(rs_value);
            }
            if (rm_present != 0U)
            {
                report.multipath_ms = static_cast<std::uint8_t>(rm_value);
            }
            record.peer_report = report;
        }
        record.evidence_incomplete = incomplete != 0U;
        // Display-only history: never fresh reception, never a protocol or
        // reporting input, and never merged with live identities.
        record.restored = true;
        restored.push_back(std::move(record));
    }
    if ((input >> std::ws).peek() != std::char_traits<char>::eof())
    {
        return ModuleStatus::invalid;
    }
    // Restored rows precede live ones (they are older); the live event
    // watermark is untouched, so replayed history cannot shadow live events.
    restored.insert(restored.end(), std::make_move_iterator(mExchanges.begin()), std::make_move_iterator(mExchanges.end()));
    mExchanges = std::move(restored);
    while (mExchanges.size() > exchange_history_capacity)
    {
        mExchanges.erase(mExchanges.begin());
        ++mEvictions;
    }
    return ModuleStatus::ok;
}

void AleExchangeHistory::reset() noexcept
{
    mExchanges.clear();
    mWatermark = 0U;
    mEvictions = 0U;
    mRejected = 0U;
}

} // namespace modem_app::terminal
