/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <filesystem>
#include <future>
#include <memory>
#include <stop_token>
#include <thread>

namespace modem_app::terminal
{

struct HostSupervision;

// The writer owns only copied transition records and its local file handle.
// Its storage may outlive the application controller if the disk call hangs.
class SupervisionJournal
{
public:
    SupervisionJournal() = default;
    ~SupervisionJournal() noexcept;
    void start(std::shared_ptr<HostSupervision> supervision, const std::filesystem::path& directory);

private:
    std::stop_source mStop{};
    std::future<void> mFinished{};
    std::thread mWorker{};
};

} // namespace modem_app::terminal
