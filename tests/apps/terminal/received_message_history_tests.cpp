/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The received-AMD history projection: a pure, stateless view of the host's
// existing bounded activity. Compact realistic cases - mixed live and replay
// observations with partial, invalid and non-AMD commands; newest-first
// ordering with stable identity; unchanged reprojection; bounded overflow.
// Qt-free; nothing here retains, dedups, or touches files or devices.
#include "received_message_history.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <limits>
#include <string_view>
#include <vector>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

template <std::size_t N> void set_text(std::array<char, N>& field, std::string_view text)
{
    field = {};
    std::ranges::copy(text.substr(0, N), field.begin());
}

AleRxObservation observed(std::uint64_t sequence, std::string_view origin, std::string_view destination)
{
    AleRxObservation observation;
    observation.session = {7U, 2U};
    observation.kind = AleRxObservationKind::call;
    observation.source_kind = AudioSourceKind::device;
    observation.sequence = sequence;
    observation.sample_index = sequence * 48000U;
    set_text(observation.origin_address, origin);
    set_text(observation.destination_address, destination);
    observation.confirmed_frequency_hz = 21096000U;
    observation.capture_tag = 1U;
    observation.observed_utc_unix_milliseconds = 1795541000000 + static_cast<std::int64_t>(sequence);
    ::modem_app::AleReceivedFrameDetails frame;
    frame.conclusion = ::modem_app::AleConclusion::tis;
    frame.origin_complete = true;
    frame.destination_complete = true;
    observation.frame = frame;
    return observation;
}

void add_command(AleRxObservation& observation, ::modem_app::AleCommandKind kind, std::string_view text, bool valid)
{
    auto& frame = *observation.frame;
    auto& command = frame.commands[frame.command_count++];
    command.kind = kind;
    command.valid = valid;
    set_text(command.text, text);
}

TEST_CASE("mixed activity projects newest-first with only typed AMDs", "[standalone-terminal][standalone-f53]")
{
    // Oldest to newest, as the host publishes: a live call with an AMD and
    // an LQA command, a degraded replay frame with an invalid partial AMD,
    // and a newer live group call with two AMDs.
    std::vector<AleRxObservation> activity;

    auto first = observed(10U, "N5PWU", "KG7HF");
    add_command(first, ::modem_app::AleCommandKind::amd, "QTH GRID DN06", true);
    add_command(first, ::modem_app::AleCommandKind::lqa, "", true); // never an AMD row
    activity.push_back(first);

    auto replay = observed(11U, "OM1", "KG7HF");
    replay.source_kind = AudioSourceKind::file;
    replay.confirmed_frequency_hz.reset();
    replay.declared_frequency_hz = 7102000U; // declared never becomes confirmed
    replay.observed_utc_unix_milliseconds.reset();
    replay.frame->origin_complete = false;
    replay.frame->truncated = true;
    add_command(replay, ::modem_app::AleCommandKind::amd, "PARTIAL TEX", false);
    activity.push_back(replay);

    auto newest = observed(12U, "W1AW", "ALLCALL");
    newest.frame->group_call = true;
    add_command(newest, ::modem_app::AleCommandKind::amd, "NET MEETS 0200Z", true);
    add_command(newest, ::modem_app::AleCommandKind::unknown, "NOT A MESSAGE", true);
    add_command(newest, ::modem_app::AleCommandKind::amd, "BRING LOGS", true);
    activity.push_back(newest);

    const auto snapshot = make_received_message_history(activity);
    CHECK(snapshot.omitted_observations == 0U);
    REQUIRE(snapshot.rows.size() == 4U);

    // Newest observation first; within it the frame's own command order.
    CHECK(snapshot.rows[0].key == ReceivedMessageKey{{7U, 2U}, 12U, 0U});
    CHECK(snapshot.rows[0].text == "NET MEETS 0200Z");
    CHECK(snapshot.rows[1].key == ReceivedMessageKey{{7U, 2U}, 12U, 2U});
    CHECK(snapshot.rows[1].text == "BRING LOGS");
    CHECK(snapshot.rows[0].group_call);
    CHECK(snapshot.rows[0].frame_complete);
    CHECK(snapshot.rows[0].observed_utc_unix_milliseconds.has_value());
    CHECK(snapshot.rows[0].confirmed_frequency_hz == 21096000U);

    // The degraded replay AMD is retained with its honest flags, no UTC, no
    // confirmed frequency, and its replay sample offset.
    const auto& partial = snapshot.rows[2];
    CHECK(partial.key == ReceivedMessageKey{{7U, 2U}, 11U, 0U});
    CHECK(partial.source_kind == AudioSourceKind::file);
    CHECK(partial.text == "PARTIAL TEX");
    CHECK_FALSE(partial.command_valid);
    CHECK_FALSE(partial.frame_complete);
    CHECK_FALSE(partial.origin_complete);
    CHECK_FALSE(partial.observed_utc_unix_milliseconds.has_value());
    CHECK_FALSE(partial.confirmed_frequency_hz.has_value());
    CHECK(partial.sample_index == 11U * 48000U);

    // The oldest live AMD is last; its LQA companion made no row.
    CHECK(snapshot.rows[3].key == ReceivedMessageKey{{7U, 2U}, 10U, 0U});
    CHECK(snapshot.rows[3].origin == "N5PWU");
    CHECK(snapshot.rows[3].destination == "KG7HF");

    // A pure function: reprojecting unchanged activity yields identical
    // rows with identical keys, so a view's selection stays stable.
    const auto again = make_received_message_history(activity);
    REQUIRE(again.rows.size() == snapshot.rows.size());
    for (std::size_t index = 0U; index < again.rows.size(); ++index)
    {
        CHECK(again.rows[index].key == snapshot.rows[index].key);
        CHECK(again.rows[index].text == snapshot.rows[index].text);
    }
}

TEST_CASE("inspection is bounded and the omission tally is honest", "[standalone-terminal][standalone-f53]")
{
    // Retain messages older than the former 64-reception limit and count
    // only records outside the shared retention limit.
    std::vector<AleRxObservation> activity;
    for (std::uint64_t sequence = 1U; sequence <= received_message_history_span + 6U; ++sequence)
    {
        auto observation = observed(sequence, "N5PWU", "KG7HF");
        add_command(observation, ::modem_app::AleCommandKind::amd, "SEQ MESSAGE", true);
        activity.push_back(observation);
    }
    const auto snapshot = make_received_message_history(activity, 5U);
    CHECK(snapshot.rows.size() == received_message_history_span);
    CHECK(snapshot.omitted_observations == 11U); // 5 from the host + 6 here
    CHECK(snapshot.rows.front().key.sequence == received_message_history_span + 6U); // newest first
    CHECK(snapshot.rows.back().key.sequence == 7U);   // oldest inspected

    // The tally saturates instead of wrapping.
    const auto saturated = make_received_message_history(activity, std::numeric_limits<std::uint64_t>::max() - 2U);
    CHECK(saturated.omitted_observations == std::numeric_limits<std::uint64_t>::max());
}

TEST_CASE("malformed counts and unterminated text stay bounded", "[standalone-terminal][standalone-f53]")
{
    auto observation = observed(5U, "N5PWU", "KG7HF");
    add_command(observation, ::modem_app::AleCommandKind::amd, "REAL ONE", true);
    // A corrupt count beyond the fixed array is clamped before any read.
    observation.frame->command_count = observation.frame->commands.size() + 10U;
    // An unterminated text field reads exactly its bounded contents.
    observation.frame->commands[0].text.fill('M');

    const auto snapshot = make_received_message_history(std::span{&observation, 1U});
    // Only commands[0] is an AMD; the clamped tail defaults are not.
    REQUIRE(snapshot.rows.size() == 1U);
    CHECK(snapshot.rows[0].text == std::string(observation.frame->commands[0].text.size(), 'M'));

    // An observation with no frame makes no rows at all.
    auto bare = observed(6U, "N5PWU", "KG7HF");
    bare.frame.reset();
    CHECK(make_received_message_history(std::span{&bare, 1U}).rows.empty());

    // frame_complete is the producer's observation kind + flags: a
    // partial-frame observation keeps its AMD row but is never complete,
    // even with clean flags, a non-empty text and a conclusion.
    auto partial_kind = observed(7U, "N5PWU", "KG7HF");
    partial_kind.kind = AleRxObservationKind::partial_frame;
    add_command(partial_kind, ::modem_app::AleCommandKind::amd, "LOOKS WHOLE", true);
    const auto partial_snapshot = make_received_message_history(std::span{&partial_kind, 1U});
    REQUIRE(partial_snapshot.rows.size() == 1U);
    CHECK_FALSE(partial_snapshot.rows[0].frame_complete);
    CHECK(partial_snapshot.rows[0].command_valid); // verbatim, not re-judged
    CHECK(partial_snapshot.rows[0].text == "LOOKS WHOLE"); // exact bytes, space included
}

} // namespace
} // namespace modem_test
