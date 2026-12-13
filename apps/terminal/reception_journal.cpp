/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reception_journal.hpp"

#include "framework/identity.hpp"
#include "operator_log_records.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <limits>
#include <span>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

std::uint64_t add_count(std::uint64_t left, std::uint64_t right) noexcept
{
    return right > std::numeric_limits<std::uint64_t>::max() - left ? std::numeric_limits<std::uint64_t>::max() : left + right;
}

template <std::size_t N> std::string_view text(const std::array<char, N>& value) noexcept
{
    return {value.data(), static_cast<std::size_t>(std::ranges::find(value, '\0') - value.begin())};
}

// Calendar conversion is local and independent of the process locale/time zone.
// Values outside the four-digit civil calendar remain explicitly unknown.
std::array<char, 25U> utc_text(std::optional<std::int64_t> milliseconds) noexcept
{
    std::array<char, 25U> result{};
    if (!milliseconds || *milliseconds < -62135596800000LL || *milliseconds > 253402300799999LL)
    {
        std::ranges::copy(std::string_view{"unknown"}, result.begin());
        return result;
    }
    const std::chrono::sys_time<std::chrono::milliseconds> instant{std::chrono::milliseconds{*milliseconds}};
    const auto day = std::chrono::floor<std::chrono::days>(instant);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss time{instant - day};
    // Leave room for the full integer ranges visible to format diagnostics,
    // then admit only the exact canonical four-digit UTC representation.
    std::array<char, 96U> formatted{};
    const auto length = std::snprintf(formatted.data(), formatted.size(), "%04d-%02u-%02uT%02u:%02u:%02u.%03uZ",
        static_cast<int>(date.year()), static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
        static_cast<unsigned>(time.hours().count()), static_cast<unsigned>(time.minutes().count()),
        static_cast<unsigned>(time.seconds().count()), static_cast<unsigned>(time.subseconds().count()));
    std::ranges::copy(length == 24 ? std::string_view{formatted.data(), 24U} : std::string_view{"unknown"}, result.begin());
    return result;
}

bool reception(const AleRxObservation& observation) noexcept
{
    if (observation.source_kind != AudioSourceKind::device || !observation.frame ||
        !observation.frame->origin_complete || observation.frame->chain_broken || observation.frame->truncated ||
        text(observation.origin_address).empty())
    {
        return false;
    }
    if (observation.kind == AleRxObservationKind::call)
    {
        return observation.frame->destination_complete && !text(observation.destination_address).empty();
    }
    return observation.kind == AleRxObservationKind::sounding &&
        (observation.frame->conclusion == AleConclusion::tis || observation.frame->conclusion == AleConclusion::twas);
}

LogRecord record_for(const AleRxObservation& observation) noexcept
{
    LogRecord record{};
    record.category = LogCategory::session;
    record.session = observation.session.session;
    record.request = observation.sequence;
    record.sample_position = observation.sample_index;
    record.sample_position_valid = true;
    record.message_id = observation.kind == AleRxObservationKind::call ? ale_log_call_id : ale_log_sounding_id;
    // Fixed field bounds fit even two full 16-byte address arrays and uint64 Hz.
    // No command payload or diagnostic string is admitted to this text.
    static_assert(LogRecord{}.message.size() > 4U + 24U + 4U + 20U + 6U +
        AleRxObservation{}.origin_address.size() + 1U + AleRxObservation{}.destination_address.size());
    std::size_t used{};
    const auto append = [&](std::string_view value)
    {
        std::ranges::copy(value, record.message.begin() + static_cast<std::ptrdiff_t>(used));
        used += value.size();
    };
    append("UTC=");
    append(text(utc_text(observation.observed_utc_unix_milliseconds)));
    if (observation.utc_basis == AleRxUtcBasis::event_utc)
    {
        append(" Basis=event_utc");
    }
    else if (observation.utc_basis == AleRxUtcBasis::pc_receipt)
    {
        append(" Basis=pc_receipt");
    }
    append(" Hz=");
    if (observation.confirmed_frequency_hz && *observation.confirmed_frequency_hz != 0U)
    {
        std::array<char, 20U> digits{};
        const auto converted = std::to_chars(digits.data(), digits.data() + digits.size(), *observation.confirmed_frequency_hz);
        append({digits.data(), static_cast<std::size_t>(converted.ptr - digits.data())});
    }
    else
    {
        append("unknown");
    }
    append(observation.kind == AleRxObservationKind::call ? " CALL " :
        observation.frame->conclusion == AleConclusion::tis ? " TIS " : " TWAS ");
    append(text(observation.origin_address));
    if (observation.kind == AleRxObservationKind::call)
    {
        append(">");
        append(text(observation.destination_address));
    }
    return record;
}

} // namespace

void ReceptionJournal::fail(std::string message)
{
    mSnapshot.active = false;
    mSnapshot.status = "Reception log unavailable.";
    mSnapshot.error = std::move(message);
}

ModuleStatus ReceptionJournal::start(ModuleRegistry& registry, const std::filesystem::path& provider, const std::filesystem::path& directory)
{
    if (mModule.value != 0U)
    {
        return ModuleStatus::busy;
    }
    mRegistry = &registry;
    mSnapshot = {};
    mAdmissionDropped = 0U;
    mCreated = false;
    mStarted = false;
    mClosing = false;
    mCloseRequested = false;
    mHead = 0U;
    mCount = 0U;
    mFileState = LoggingFileState::disabled;
    mEnabled = !directory.empty();
    if (!mEnabled)
    {
        mSnapshot.status = "Reception log disabled.";
        return ModuleStatus::ok;
    }
    std::error_code error;
    const auto folder = std::filesystem::absolute(directory, error);
    if (error)
    {
        fail("Cannot resolve the reception log directory.");
        return ModuleStatus::failed;
    }
    std::filesystem::create_directories(folder, error);
    if (error)
    {
        fail("Cannot create the reception log directory: " + error.message());
        return ModuleStatus::failed;
    }
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::string utc{text(utc_text(now))};
    std::ranges::replace(utc, ':', '-');
    mSession = {detail::issue_identity(), 1U};
    // Probe only at startup; exclusive creation by the provider still protects
    // against another process claiming the path after this check.
    for (unsigned attempt = 0U; attempt < 64U; ++attempt)
    {
        mSnapshot.path = folder / ("receptions-" + utc + "-" + std::to_string(detail::issue_identity()) + ".jsonl");
        const bool exists = std::filesystem::exists(mSnapshot.path, error);
        if (error) { break; }
        auto backup = mSnapshot.path;
        backup += ".1";
        const bool backup_exists = std::filesystem::exists(backup, error);
        if (error || (!exists && !backup_exists)) { break; }
        mSnapshot.path.clear();
    }
    if (error || mSnapshot.path.empty())
    {
        fail("Cannot choose a new reception log file.");
        return ModuleStatus::failed;
    }
    const auto encoded = mSnapshot.path.u8string();
    const std::string path{reinterpret_cast<const char*>(encoded.data()), encoded.size()};
    if (path.size() >= LoggingSnapshot{}.path.size())
    {
        fail("Reception log path exceeds the Logging provider's 255-byte limit.");
        return ModuleStatus::invalid;
    }
    const auto loaded = mRegistry->load(provider);
    if (!loaded)
    {
        fail("Reception Logging provider could not be loaded.");
        return loaded.error();
    }
    mModule = *loaded;
    auto status = mRegistry->create(mModule, mSession, ModuleRole::logging);
    mCreated = status == ModuleStatus::ok;
    if (status == ModuleStatus::ok)
    {
        status = mRegistry->start(mModule);
        mStarted = status == ModuleStatus::ok;
    }
    if (status == ModuleStatus::ok)
    {
        status = mRegistry->set_logging_filter(mModule, mSession, LogLevel::info, LogCategory::all);
    }
    if (status == ModuleStatus::ok)
    {
        status = mRegistry->set_logging_file(mModule, mSession, path);
    }
    if (status != ModuleStatus::ok)
    {
        fail("Reception Logging provider could not start its file.");
        static_cast<void>(stop()); // busy retains the owner for the host's checked close
        return status;
    }
    mSnapshot.status = "Opening reception log...";
    poll();
    return ModuleStatus::ok;
}

void ReceptionJournal::append(const AleRxObservation& observation) noexcept
{
    if (!mEnabled || !reception(observation))
    {
        return;
    }
    if (!mStarted || mClosing || mCount == mPending.size())
    {
        mAdmissionDropped = add_count(mAdmissionDropped, 1U);
        mSnapshot.dropped = add_count(mSnapshot.dropped, 1U);
        return;
    }
    mPending[(mHead + mCount) % mPending.size()] = record_for(observation);
    ++mCount;
}

void ReceptionJournal::drop_pending() noexcept
{
    mAdmissionDropped = add_count(mAdmissionDropped, static_cast<std::uint64_t>(mCount));
    mSnapshot.dropped = add_count(mSnapshot.dropped, static_cast<std::uint64_t>(mCount));
    mHead = 0U;
    mCount = 0U;
}

void ReceptionJournal::update(const LoggingSnapshot& observed)
{
    mFileState = observed.file;
    mSnapshot.written = observed.written;
    // Display loss is independent: this journal's durable destination is the
    // file. Busy submissions remain queued; contention_dropped counts attempts,
    // not lost journal records. Only permanent host/file losses are added.
    mSnapshot.dropped = add_count(mAdmissionDropped, observed.file_dropped);
    mSnapshot.active = !mClosing && observed.admitting && observed.file == LoggingFileState::writing;
    if (observed.file_fault != ModuleStatus::ok || observed.file == LoggingFileState::failed)
    {
        fail("Reception log file failed; some receptions may not have been saved.");
    }
    else if (mClosing)
    {
        mSnapshot.status = "Closing reception log...";
    }
    else if (observed.file == LoggingFileState::opening)
    {
        mSnapshot.status = "Opening reception log...";
    }
    else if (mSnapshot.active)
    {
        mSnapshot.status = mSnapshot.dropped == 0U ? "Reception log active." : "Reception log active; some receptions were dropped.";
    }
}

void ReceptionJournal::poll()
{
    if (!mStarted)
    {
        return;
    }
    if (!mCloseRequested)
    {
        std::array<LogRecord, 64U> discarded{};
        const auto drained = mRegistry->drain_log_display(mModule, mSession, discarded);
        if (!drained)
        {
            fail("Reception log display drain failed.");
        }
    }
    const auto observed = mRegistry->logging_snapshot(mModule, mSession);
    if (!observed)
    {
        drop_pending();
        mFileState = LoggingFileState::failed;
        fail("Reception log state could not be read.");
        return;
    }
    if (!mCloseRequested)
    {
        if (observed->file_fault != ModuleStatus::ok || !observed->admitting ||
            (observed->file != LoggingFileState::opening && observed->file != LoggingFileState::writing))
        {
            // A permanent file/admission failure cannot be retried into a saved
            // record. Account for each queued copy once before checked cleanup.
            drop_pending();
        }
        else
        {
            // At most the fixed queue capacity per turn; a busy head stays in
            // place with its original metadata and is retried on the next poll.
            while (mCount != 0U)
            {
                const auto submitted = mRegistry->submit_log(mModule, mSession, mPending[mHead]);
                if (submitted == ModuleStatus::busy) { break; }
                if (submitted != ModuleStatus::ok)
                {
                    drop_pending();
                    fail("Reception log admission failed; queued receptions were dropped.");
                    break;
                }
                mHead = (mHead + 1U) % mPending.size();
                --mCount;
            }
        }
    }
    update(*observed);
}

ModuleStatus ReceptionJournal::stop()
{
    if (mModule.value == 0U)
    {
        return ModuleStatus::ok;
    }
    mClosing = true;
    poll();
    mSnapshot.active = false;
    if (mCount != 0U || (mStarted && mFileState == LoggingFileState::opening))
    {
        // Logging Stop may cancel an unopened file request. Let that request
        // settle and hand over every pending copy before asking it to drain.
        mSnapshot.status = "Closing reception log...";
        return ModuleStatus::busy;
    }
    mCloseRequested = true;
    if (mCreated)
    {
        const auto closed = mRegistry->close_logging(mModule, mSession);
        if (!closed)
        {
            mSnapshot.status = "Closing reception log...";
            if (closed.error() != ModuleStatus::busy)
            {
                fail("Reception log cleanup needs a checked retry.");
            }
            return closed.error();
        }
        update(*closed);
    }
    else if (const auto closed = mRegistry->close(mModule); closed != ModuleStatus::ok)
    {
        fail("Reception log cleanup needs a checked retry.");
        return closed;
    }
    mModule = {};
    mRegistry = nullptr;
    mCreated = false;
    mStarted = false;
    mSnapshot.status = mSnapshot.error.empty() && mSnapshot.dropped == 0U ? "Reception log closed." : "Reception log closed with loss or error.";
    return ModuleStatus::ok;
}

} // namespace modem_app::terminal
