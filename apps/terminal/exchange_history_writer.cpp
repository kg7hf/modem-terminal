/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "exchange_history_writer.hpp"

#include <chrono>
#include <utility>

namespace modem_app::terminal
{
namespace
{

constexpr auto writer_retry_interval = std::chrono::milliseconds{500};
constexpr auto writer_shutdown_wait = std::chrono::milliseconds{250};
constexpr std::uint64_t writer_retry_limit = 8U; // bounded: then write_failed until newer history arrives

} // namespace

void ExchangeHistoryWriter::start(std::filesystem::path path, ModuleStatus load_result, std::string load_detail)
{
    {
        const std::lock_guard lock{mShared->mutex};
        mShared->path = std::move(path);
        // ANY failure to load an existing file blocks writes: a rejected
        // file is evidence and an unreadable one may hold history we must
        // not overwrite. Both stay byte-identical for the whole run, and
        // the state says why nothing will be written.
        mShared->write_blocked = load_result != ModuleStatus::ok;
        if (mShared->path.empty())
        {
            mShared->persistence = {ExchangePersistPhase::disabled, "No history file is configured.", 0U, 0U};
        }
        else if (mShared->write_blocked)
        {
            mShared->persistence = {ExchangePersistPhase::load_failed, std::move(load_detail), 0U, 0U};
        }
        else
        {
            mShared->persistence = {ExchangePersistPhase::loaded, std::move(load_detail), 0U, 0U};
        }
        mShared->revision.fetch_add(1U);
    }
    if (mShared->path.empty() || mShared->write_blocked)
    {
        return; // no worker: nothing will ever be written
    }
    // The worker co-owns the shared state by VALUE: if a slow disk call
    // outlives this owner, the detached worker still returns into live
    // storage - the supervision-journal lifetime guarantee.
    auto task = std::packaged_task<void()>{[shared = mShared] { run(shared); }};
    mFinished = task.get_future();
    mWorker = std::thread{std::move(task)};
}

void ExchangeHistoryWriter::submit(std::vector<ExchangeRecord> records)
{
    {
        const std::lock_guard lock{mShared->mutex};
        if (mShared->path.empty() || mShared->write_blocked)
        {
            return; // disabled or preserving a rejected file: state already says so
        }
        mShared->queued = std::move(records); // newer history supersedes the queue
        ++mShared->submitted;
        mShared->persistence.phase = ExchangePersistPhase::queued;
        mShared->revision.fetch_add(1U);
    }
    mShared->wake.notify_one();
}

ExchangePersistence ExchangeHistoryWriter::persistence() const
{
    const std::lock_guard lock{mShared->mutex};
    return mShared->persistence;
}

std::uint64_t ExchangeHistoryWriter::state_revision() const noexcept
{
    return mShared->revision.load();
}

void ExchangeHistoryWriter::run(const std::shared_ptr<Shared>& shared)
{
    std::unique_lock lock{shared->mutex};
    std::uint64_t retries{};
    for (;;)
    {
        // Idle: block until there is new work or a stop; no periodic wakeups.
        shared->wake.wait(lock, [&] { return shared->stop || shared->taken != shared->submitted; });
        if (shared->taken == shared->submitted)
        {
            if (shared->stop)
            {
                return;
            }
            continue;
        }
        const auto generation = shared->submitted;
        auto records = shared->queued; // copy: the queue may be superseded meanwhile
        const auto path = shared->path;
        lock.unlock();
        const auto saved = save_exchange_history(path, records); // disk work OFF the control thread
        lock.lock();
        if (saved == ModuleStatus::ok)
        {
            shared->taken = generation;
            retries = 0U;
            ++shared->persistence.written;
            shared->persistence.phase = shared->taken == shared->submitted ? ExchangePersistPhase::written : ExchangePersistPhase::queued;
            shared->persistence.detail.clear();
        }
        else
        {
            ++shared->persistence.failed_writes;
            ++retries;
            if (retries >= writer_retry_limit)
            {
                // Bounded: stop hammering the disk; the queued history stays
                // in memory and visibly UNWRITTEN until something changes.
                shared->taken = generation;
                retries = 0U;
                shared->persistence.phase = ExchangePersistPhase::write_failed;
                shared->persistence.detail = "The history file could not be written; the retry budget is exhausted.";
            }
            else
            {
                shared->persistence.phase = ExchangePersistPhase::write_failed;
                shared->persistence.detail = "The history file could not be written; retrying.";
                shared->revision.fetch_add(1U);
                // The DELAY before retrying the SAME generation: wake early
                // only for stop or genuinely newer data, so eight attempts
                // never hammer the disk back to back.
                shared->wake.wait_for(lock, writer_retry_interval,
                                      [&] { return shared->stop || shared->submitted != generation; });
                if (shared->stop && shared->submitted == generation)
                {
                    // Shutting down with this generation still unwritten: it
                    // stays visibly write_failed/queued, never claimed saved.
                    return;
                }
                continue;
            }
        }
        shared->revision.fetch_add(1U);
    }
}

void ExchangeHistoryWriter::stop() noexcept
{
    {
        const std::lock_guard lock{mShared->mutex};
        mShared->stop = true;
    }
    mShared->wake.notify_one();
    if (mWorker.joinable())
    {
        // Bounded, checked close: the worker gets one short window to finish
        // any write in flight, then it is detached - safe, because it
        // co-owns every byte it can still touch.
        if (mFinished.valid() && mFinished.wait_for(writer_shutdown_wait) == std::future_status::ready)
        {
            mWorker.join();
        }
        else
        {
            mWorker.detach();
        }
    }
}

ExchangeHistoryWriter::~ExchangeHistoryWriter() noexcept
{
    stop();
}

} // namespace modem_app::terminal
