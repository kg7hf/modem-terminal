/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "supervision_journal.hpp"

#include "framework/host_supervision.hpp"
#include "shared/logging/diagnostic_file_writer.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <string>
#include <utility>

namespace modem_app::terminal
{
namespace
{

constexpr std::size_t supervision_file_bytes = 256U * 1024U;
constexpr auto journal_poll_interval = std::chrono::milliseconds{100};
constexpr auto journal_shutdown_wait = std::chrono::milliseconds{250};

::modem::common::DiagnosticRecord journal_record(const SupervisionTransition& transition)
{
    ::modem::common::DiagnosticRecord record{};
    record.sequence = transition.sequence;
    record.control_time_us = static_cast<std::uint64_t>(std::max<std::int64_t>(0, transition.monotonic_us));
    record.session = transition.identity.session.session;
    record.request = transition.identity.generation;
    record.category = ::modem::common::DiagnosticCategory::module;
    record.message_id = 0x46570001U;
    const auto utc = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    static_cast<void>(std::snprintf(record.message.data(), record.message.size(), "%.*s %u->%u fault=%u logged_utc_ms=%lld",
        static_cast<int>(transition.name.size()), transition.name.data(), static_cast<unsigned>(transition.from),
        static_cast<unsigned>(transition.to), static_cast<unsigned>(transition.fault), static_cast<long long>(utc)));
    return record;
}

void write_journal(std::stop_token stop, const std::shared_ptr<HostSupervision>& supervision, const std::filesystem::path& directory)
{
    ::modem_app::DiagnosticFileWriter writer{supervision_file_bytes};
    std::uint64_t cursor{};
    std::uint64_t lost{};
    std::string fault;
    std::mutex wait_mutex;
    std::condition_variable_any wake;
    std::unique_lock wait{wait_mutex};

    for (;;)
    {
        const auto records = [&]
        {
            const std::lock_guard lock{supervision->mutex};
            return supervision->policy.journal();
        }();
        for (const auto& transition : records)
        {
            if (transition.sequence <= cursor)
            {
                continue;
            }
            lost += transition.sequence - cursor - 1U;
            cursor = transition.sequence;
            if (fault.empty() && !writer.is_open())
            {
                std::error_code error;
                std::filesystem::create_directories(directory, error);
                if (error)
                {
                    fault = "Cannot create the supervision journal folder.";
                }
                else
                {
                    const auto path = (directory / "supervision.jsonl").u8string();
                    const auto opened = writer.open_append(reinterpret_cast<const char*>(path.c_str()));
                    if (!opened.is_ok())
                    {
                        fault = opened.message;
                    }
                }
            }
            if (fault.empty())
            {
                const auto saved = writer.write(journal_record(transition));
                if (!saved.is_ok())
                {
                    fault = saved.message;
                }
            }
            if (!fault.empty())
            {
                ++lost;
            }
        }
        {
            const std::lock_guard lock{supervision->mutex};
            supervision->journal_dropped = lost;
            supervision->journal_fault = fault;
        }
        if (stop.stop_requested())
        {
            break;
        }
        static_cast<void>(wake.wait_for(wait, stop, journal_poll_interval, [] { return false; }));
    }
}

} // namespace

void SupervisionJournal::start(std::shared_ptr<HostSupervision> supervision, const std::filesystem::path& directory)
{
    if (directory.empty())
    {
        return;
    }
    auto worker = std::packaged_task<void()>{[supervision = std::move(supervision), directory, stop = mStop.get_token()]
    {
        write_journal(stop, supervision, directory);
    }};
    mFinished = worker.get_future();
    mWorker = std::thread{std::move(worker)};
}

SupervisionJournal::~SupervisionJournal() noexcept
{
    if (mWorker.joinable())
    {
        mStop.request_stop();
        if (mFinished.wait_for(journal_shutdown_wait) == std::future_status::ready)
        {
            mWorker.join();
        }
        else
        {
            // A stuck file must not retain the UI/controller or a provider.
            // The worker owns its copies and stops if the write returns.
            mWorker.detach();
        }
    }
}

} // namespace modem_app::terminal
