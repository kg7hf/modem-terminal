/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// Result reservations for one station owner.
//
// 50K view: a station never takes a command it could not answer. Before a
// command is admitted, the owner reserves the results that command will
// produce. If the places of that command's class are all in use, the
// command is refused as busy and nothing has happened yet.
//
// Detailed view: this is bookkeeping only. It records which correlations
// are outstanding, in which admission class, and how far each has come. It
// stores no result: the owner keeps its results where it chooses and tells
// this ledger when one is published and when the reader has taken it. A
// control command reserves one terminal result. A mutation, cleanup
// included, reserves an accepted result and a terminal result. The place is
// free again when the reader has taken the terminal result. Cleanup has its
// own two places, so Stop ALE and Disable TX are admitted while every
// ordinary place is in use.
//
// Fixed cost: fourteen entries of sixteen bytes, 224 bytes, with no heap.
// The results themselves are not counted here. At most
// max_live_results (24) can be waiting for the reader at once; an owner
// that stores a full StationCommandResult for each, as the PC providers do,
// spends about 11 KB per result because a result can carry a settings
// record. An embedded owner need not: only a completed read_settings has
// that body, so it can keep compact outcomes and one settings buffer. That
// storage layout is the owner's decision and is not made here.
//
// 5th-grade view: before the cook takes an order, a plate is set aside for
// it. No free plate, no order. Two plates are kept back for "stop cooking",
// so that order can always be taken.

#include "shared/station/ale_contract.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace modem_app::station
{

class ResultReservations
{
public:
    static constexpr std::size_t max_outstanding = max_ordinary_outstanding + max_cleanup_outstanding + max_control_outstanding;
    // Two results for each mutation and one for each control command.
    static constexpr std::size_t max_live_results = 2U * (max_ordinary_outstanding + max_cleanup_outstanding) + max_control_outstanding;

    // Accepted: the results are reserved. Busy: this class has no free
    // place. Invalid: the correlation is zero or already outstanding.
    [[nodiscard]] constexpr SubmitStatus reserve(std::uint64_t correlation, AdmissionClass admission) noexcept
    {
        if (correlation == 0U || find(correlation) != nullptr)
        {
            return SubmitStatus::invalid;
        }
        if (outstanding(admission) >= capacity(admission))
        {
            return SubmitStatus::busy;
        }
        for (auto& entry : mEntries)
        {
            if (entry.correlation == 0U)
            {
                entry = Entry{.correlation = correlation, .admission = admission};
                return SubmitStatus::accepted;
            }
        }
        return SubmitStatus::busy;
    }

    // The owner is about to publish a result of this phase. False when no
    // reservation covers it: an unknown correlation, an accepted result for
    // a control command, a second accepted result, or anything after the
    // terminal result. A false return means the owner must not publish.
    [[nodiscard]] constexpr bool publish(std::uint64_t correlation, Phase phase) noexcept
    {
        auto* entry = find(correlation);
        if (entry == nullptr || entry->terminal_published)
        {
            return false;
        }
        if (is_terminal(phase))
        {
            entry->terminal_published = true;
            return true;
        }
        if (entry->admission == AdmissionClass::control || entry->accepted_published)
        {
            return false;
        }
        entry->accepted_published = true;
        return true;
    }

    // The reader has taken a published result. Results of one correlation
    // are taken in the order they were published. Taking the terminal result
    // frees the place. False when that result is not waiting.
    [[nodiscard]] constexpr bool consume(std::uint64_t correlation, Phase phase) noexcept
    {
        auto* entry = find(correlation);
        if (entry == nullptr)
        {
            return false;
        }
        const bool accepted_waiting = entry->accepted_published && !entry->accepted_consumed;
        if (!is_terminal(phase))
        {
            if (!accepted_waiting)
            {
                return false;
            }
            entry->accepted_consumed = true;
            return true;
        }
        if (!entry->terminal_published || accepted_waiting)
        {
            return false;
        }
        *entry = Entry{};
        return true;
    }

    [[nodiscard]] constexpr std::size_t outstanding(AdmissionClass admission) const noexcept
    {
        std::size_t count{};
        for (const auto& entry : mEntries)
        {
            if (entry.correlation != 0U && entry.admission == admission)
            {
                ++count;
            }
        }
        return count;
    }

    // Published results the reader has not taken yet.
    [[nodiscard]] constexpr std::size_t waiting_results() const noexcept
    {
        std::size_t count{};
        for (const auto& entry : mEntries)
        {
            count += (entry.accepted_published && !entry.accepted_consumed) ? 1U : 0U;
            count += entry.terminal_published ? 1U : 0U;
        }
        return count;
    }

    [[nodiscard]] static constexpr std::size_t capacity(AdmissionClass admission) noexcept
    {
        switch (admission)
        {
        case AdmissionClass::control:
            return max_control_outstanding;
        case AdmissionClass::cleanup:
            return max_cleanup_outstanding;
        case AdmissionClass::ordinary:
            return max_ordinary_outstanding;
        }
        return 0U;
    }

private:
    struct Entry
    {
        std::uint64_t correlation{}; // Zero marks a free entry.
        AdmissionClass admission{AdmissionClass::ordinary};
        bool accepted_published{};
        bool accepted_consumed{};
        bool terminal_published{};
    };

    [[nodiscard]] constexpr Entry* find(std::uint64_t correlation) noexcept
    {
        for (auto& entry : mEntries)
        {
            if (correlation != 0U && entry.correlation == correlation)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    std::array<Entry, max_outstanding> mEntries{};
};

} // namespace modem_app::station
