/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/receive_service.hpp"
#include "modem/m141/lqa/lqa_memory.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace modem_app
{

struct AleQualityChannel
{
    AleSourceKind source{};
    AleAddressText own_address{};
    AleAddressText peer{};
    AleChannelIdentity channel{};
    std::optional<std::uint64_t> declared_frequency_hz{};
    std::optional<std::uint64_t> confirmed_frequency_hz{};
    friend bool operator==(const AleQualityChannel&, const AleQualityChannel&) = default;
};

struct AleQualityProvenance
{
    AleObservationTime time{};
    AleReceiveEpoch epoch{};
    AleSamplePosition sample{};
    std::uint64_t observation_count{};

    [[nodiscard]] std::chrono::milliseconds age(std::chrono::steady_clock::time_point now) const noexcept
    {
        using Duration = std::chrono::steady_clock::duration;
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::max(Duration::zero(), now - time.monotonic));
    }

    [[nodiscard]] bool stale(std::chrono::steady_clock::time_point now) const noexcept { return age(now) >= std::chrono::milliseconds{modem::m141::ale_lqa_default_decay_span_ms}; }
};

template <class Measurement> struct AleQualityRecord
{
    Measurement measurement{};
    AleQualityProvenance provenance{};
};

struct AlePeerChannelQuality
{
    AleQualityChannel channel{};
    std::optional<AleQualityRecord<AleLocalQuality>> measured_here{};
    std::optional<AleQualityRecord<AlePeerLqa>> reported_by_peer{};
};

[[nodiscard]] inline AleQualityChannel quality_channel(const AleReceiveObservation& observation) noexcept
{
    return {observation.source, observation.own_address, observation.origin_address, observation.channel_identity, observation.declared_frequency_hz, observation.confirmed_frequency_hz};
}

// Owned by the control worker and copied for presentation. Separate fixed
// live/replay tables put a bound on evidence retention for each source; even
// rapid replay cannot displace the most recent native-input observations.
class AleQualityHistory final
{
public:
    static constexpr std::size_t capacity_per_source = 64U;

    // 50K view: Track the last valid evidence in each direction for a station/channel.
    // Detailed view: Reject incomplete frames before considering their measurements.
    // Accept peer reports only on complete individual traffic sent to our reception
    // address. Keep the independent directions and their counts/provenance.
    // 5th-grade view: Keep separate notes for what we heard and what they heard.
    [[nodiscard]] bool observe(const AleReceiveObservation& observation) noexcept
    {
        if (observation.origin != AleObservationOrigin::decoded || !observation.frame || (observation.kind != AleObservationKind::call && observation.kind != AleObservationKind::sounding))
        {
            return false;
        }

        const auto& frame = *observation.frame;
        if (!frame.origin_complete || frame.chain_broken || frame.truncated || observation.origin_address[0] == '\0')
        {
            return false;
        }

        const auto& local = frame.local_quality;
        const bool measured = local && local->word_count != 0U && local->mean_vote_disagreements <= modem::m141::ale_lqa_votes_per_word;
        const auto peer_report = directed_report(observation);
        if (!measured && !peer_report)
        {
            return false;
        }

        const auto key = quality_channel(observation);
        auto& source = for_source(observation.source);
        auto& entry = source.entry(key);
        if (measured)
        {
            record(entry.measured_here, *local, observation);
        }

        if (peer_report)
        {
            record(entry.reported_by_peer, *peer_report, observation);
        }

        return true;
    }

    [[nodiscard]] const AlePeerChannelQuality* find(const AleQualityChannel& key) const noexcept
    {
        const auto entries = records(key.source);
        const auto found = std::ranges::find(entries, key, &AlePeerChannelQuality::channel);
        return found == entries.end() ? nullptr : &*found;
    }

    [[nodiscard]] std::span<const AlePeerChannelQuality> records(AleSourceKind source) const noexcept
    {
        const auto& table = for_source(source);
        return std::span{table.entries}.first(table.count);
    }

    [[nodiscard]] std::uint64_t evicted(AleSourceKind source) const noexcept { return for_source(source).evictions; }

private:
    struct Table
    {
        std::array<AlePeerChannelQuality, capacity_per_source> entries{};
        std::array<std::uint64_t, capacity_per_source> touched{};
        std::size_t count{};
        std::uint64_t stamp{};
        std::uint64_t evictions{};

        [[nodiscard]] AlePeerChannelQuality& entry(const AleQualityChannel& key) noexcept
        {
            const auto occupied = std::span{entries}.first(count);
            const auto found = std::ranges::find(occupied, key, &AlePeerChannelQuality::channel);
            if (found != occupied.end())
            {
                const auto slot = static_cast<std::size_t>(found - occupied.begin());
                touched[slot] = ++stamp;
                return entries[slot];
            }

            std::size_t slot{};
            if (count < entries.size())
            {
                slot = count++;
            }
            else
            {
                const auto oldest = std::ranges::min_element(touched);
                slot = static_cast<std::size_t>(oldest - touched.begin());
                ++evictions;
            }

            entries[slot] = {.channel = key};
            touched[slot] = ++stamp;
            return entries[slot];
        }
    };

    [[nodiscard]] Table& for_source(AleSourceKind source) noexcept { return source == AleSourceKind::live ? mLive : mReplay; }
    [[nodiscard]] const Table& for_source(AleSourceKind source) const noexcept { return source == AleSourceKind::live ? mLive : mReplay; }

    [[nodiscard]] static std::optional<AlePeerLqa> directed_report(const AleReceiveObservation& observation) noexcept
    {
        const auto& frame = *observation.frame;
        if (observation.kind != AleObservationKind::call || !frame.destination_complete || frame.group_call || observation.own_address[0] == '\0' ||
            observation.origin_address == observation.own_address || observation.destination_address != observation.own_address)
        {
            return std::nullopt;
        }

        const auto commands = std::span{frame.commands}.first(std::min(frame.command_count, frame.commands.size()));
        std::optional<AlePeerLqa> report;
        for (const auto& command : commands)
        {
            if (command.kind == AleCommandKind::lqa && command.valid && command.peer_lqa && (command.peer_lqa->ber_code || command.peer_lqa->sinad_db || command.peer_lqa->multipath_ms))
            {
                report = command.peer_lqa;
            }
        }

        return report;
    }

    template <class Measurement> static void record(std::optional<AleQualityRecord<Measurement>>& slot, const Measurement& value, const AleReceiveObservation& observation) noexcept
    {
        auto count = slot ? slot->provenance.observation_count : 0U;
        if (count < std::numeric_limits<std::uint64_t>::max())
        {
            ++count;
        }

        slot = AleQualityRecord<Measurement>{value, {observation.time, observation.epoch, observation.position, count}};
    }

    Table mLive;
    Table mReplay;
};

} // namespace modem_app
