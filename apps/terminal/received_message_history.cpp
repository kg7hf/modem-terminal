/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "received_message_history.hpp"

#include <algorithm>
#include <limits>

namespace modem_app::terminal
{
namespace
{

// A bounded read of a fixed text field: up to the terminator, never past the
// array. An unterminated field yields its whole bounded contents rather than
// any out-of-bounds read.
template <std::size_t N> [[nodiscard]] std::string bounded_string(const std::array<char, N>& field)
{
    const auto end = std::ranges::find(field, '\0');
    return {field.data(), static_cast<std::size_t>(std::distance(field.begin(), end))};
}

[[nodiscard]] std::uint64_t saturating_add(std::uint64_t left, std::uint64_t right) noexcept
{
    return (left > std::numeric_limits<std::uint64_t>::max() - right) ? std::numeric_limits<std::uint64_t>::max() : left + right;
}

} // namespace

ReceivedMessageHistorySnapshot make_received_message_history(std::span<const AleRxObservation> activity, std::uint64_t omitted_observations)
{
    ReceivedMessageHistorySnapshot snapshot;
    snapshot.omitted_observations = omitted_observations;

    // Match the Heard traffic capacity even if a caller supplies more data.
    auto inspected = activity;
    if (inspected.size() > received_message_history_span)
    {
        snapshot.omitted_observations = saturating_add(snapshot.omitted_observations, inspected.size() - received_message_history_span);
        inspected = inspected.last(received_message_history_span);
    }

    // Newest observation first; within one frame the commands keep their own
    // index order exactly as decoded.
    for (auto it = inspected.rbegin(); it != inspected.rend(); ++it)
    {
        const auto& observation = *it;
        if (!observation.frame)
        {
            continue;
        }
        const auto& frame = *observation.frame;
        // Validate the fixed-array count before any read of it.
        const auto command_count = std::min(frame.command_count, frame.commands.size());
        for (std::size_t index = 0U; index < command_count; ++index)
        {
            const auto& command = frame.commands[index];
            if (command.kind != ::modem_app::AleCommandKind::amd)
            {
                continue; // an LQA or unknown command is never an AMD
            }
            ReceivedMessageRow row;
            row.key = {observation.session, observation.sequence, index};
            row.source_kind = observation.source_kind;
            row.sample_index = observation.sample_index; // the replay offset stays
            row.observed_utc_unix_milliseconds = observation.observed_utc_unix_milliseconds;
            row.utc_basis = observation.utc_basis;
            // Only the provided metadata: declared never becomes confirmed.
            row.confirmed_frequency_hz = observation.confirmed_frequency_hz;
            row.origin = bounded_string(observation.origin_address);
            row.destination = bounded_string(observation.destination_address);
            row.text = bounded_string(command.text); // retained even when partial or invalid
            row.origin_complete = frame.origin_complete;
            row.destination_complete = frame.destination_complete;
            row.group_call = frame.group_call;
            row.command_valid = command.valid; // verbatim, never re-judged
            // The producer's own completeness: the observation kind and the
            // frame flags, never inferred from a non-empty text or a
            // conclusion.
            const bool whole_kind =
                observation.kind == AleRxObservationKind::sounding || observation.kind == AleRxObservationKind::call;
            row.frame_complete = whole_kind && !frame.truncated && !frame.chain_broken && !frame.acquired_mid_chain;
            snapshot.rows.push_back(std::move(row));
        }
    }
    return snapshot;
}

} // namespace modem_app::terminal
