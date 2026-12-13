/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_exchange_history.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace modem_app::terminal
{

// The asynchronous durability half of the exchange history, on the proven
// supervision-journal pattern INCLUDING its lifetime guarantee: the worker
// captures a shared-ownership copy of everything it touches, so a detached
// worker stuck in a slow disk call returns into storage it co-owns, never
// into a destroyed owner. The control owner hands over COPIED records and
// never touches the filesystem; UI polling reads the persistence state and
// makes nothing durable.
class ExchangeHistoryWriter
{
public:
    ExchangeHistoryWriter() = default;
    ~ExchangeHistoryWriter() noexcept;
    ExchangeHistoryWriter(const ExchangeHistoryWriter&) = delete;
    ExchangeHistoryWriter& operator=(const ExchangeHistoryWriter&) = delete;

    // An empty path disables durability without creating anything. Any
    // load failure of an EXISTING file - rejected content or an unreadable
    // file alike - blocks every write for the run: a file we could not read
    // or judge is preserved unchanged, never overwritten, and the state
    // makes the error visible. Only load_result == ok starts the worker.
    void start(std::filesystem::path path, ModuleStatus load_result, std::string load_detail);

    // Control-owner feed: a copied, bounded record set per change. Newer
    // submissions supersede queued ones; nothing blocks, nothing is written
    // on the caller's thread.
    void submit(std::vector<ExchangeRecord> records);

    [[nodiscard]] ExchangePersistence persistence() const;

    // Changes whenever the persistence state changes (queued, written,
    // failed), so a snapshot revision that includes it never leaves the
    // Disk line stale while no new exchange event arrives.
    [[nodiscard]] std::uint64_t state_revision() const noexcept;

    // Checked close: requests stop, waits briefly, and detaches a worker
    // stuck inside a disk call (the worker co-owns its state, so the detach
    // is safe).
    void stop() noexcept;

private:
    // Everything the worker touches lives here, co-owned by the worker's
    // own shared_ptr copy: the owner may be destroyed while a disk call is
    // still in flight.
    struct Shared
    {
        std::mutex mutex;
        std::condition_variable wake;
        std::vector<ExchangeRecord> queued;
        std::uint64_t submitted{};
        std::uint64_t taken{};
        ExchangePersistence persistence{};
        std::filesystem::path path;
        bool write_blocked{};
        bool stop{};
        std::atomic<std::uint64_t> revision{0U};
    };

    static void run(const std::shared_ptr<Shared>& shared);

    std::shared_ptr<Shared> mShared{std::make_shared<Shared>()};
    std::future<void> mFinished{};
    std::thread mWorker{};
};

} // namespace modem_app::terminal
