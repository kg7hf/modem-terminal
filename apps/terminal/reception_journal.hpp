/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "framework/module_registry.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace modem_app::terminal
{

struct ReceptionLogSnapshot
{
    std::filesystem::path path{};
    std::string status{};
    std::string error{};
    std::uint64_t written{};
    std::uint64_t dropped{};
    bool active{};
    friend bool operator==(const ReceptionLogSnapshot&, const ReceptionLogSnapshot&) = default;
};

// Serialized host-worker owner of a separate Logging instance. Append only
// formats/copies a bounded record; the existing provider owns all file writes.
// Start before Audio, then poll periodically and retry checked Stop until ok.
// The shared control registry must outlive this owner and its checked Stop.
class ReceptionJournal
{
public:
    ReceptionJournal() = default;
    ReceptionJournal(const ReceptionJournal&) = delete;
    ReceptionJournal& operator=(const ReceptionJournal&) = delete;

    // Empty directory disables the journal without loading or creating anything.
    [[nodiscard]] ModuleStatus start(ModuleRegistry& registry, const std::filesystem::path& provider, const std::filesystem::path& directory);
    // The record names where its UTC came from when the observation says.
    void append(const AleRxObservation& observation) noexcept;
    void poll();
    // ok means released, not that every record was saved: final error and
    // counters remain in snapshot(). A failed lifecycle retains ownership.
    [[nodiscard]] ModuleStatus stop();
    [[nodiscard]] ReceptionLogSnapshot snapshot() const { return mSnapshot; }

private:
    void update(const LoggingSnapshot& observed);
    void fail(std::string message);
    void drop_pending() noexcept;

    ModuleRegistry* mRegistry{};
    ModuleId mModule{};
    SessionStamp mSession{};
    ReceptionLogSnapshot mSnapshot{};
    std::uint64_t mAdmissionDropped{};
    std::array<LogRecord, 32U> mPending{};
    std::size_t mHead{};
    std::size_t mCount{};
    LoggingFileState mFileState{LoggingFileState::disabled};
    bool mEnabled{};
    bool mCreated{};
    bool mStarted{};
    bool mClosing{};
    bool mCloseRequested{};
};

} // namespace modem_app::terminal
