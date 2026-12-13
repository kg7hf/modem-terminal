/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Focused acceptance for the ALE observation-to-diagnostic formatter alone:
// representative complete, partial and gap observations, bounded address
// copies, and the privacy rule that no message payload is ever logged. Pure
// formatting - no Qt, no disk, no provider, and nothing is emitted anywhere.
#include "operator_log_records.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;
using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticLevel;

template <std::size_t N> void set_text(std::array<char, N>& field, std::string_view text)
{
    field = {};
    std::ranges::copy(text.substr(0, N), field.begin());
}

std::string message_text(const ::modem::common::DiagnosticRecord& record)
{
    // Bounded by the field itself, exactly as a consumer would read it.
    const auto length = ::strnlen(record.message.data(), record.message.size());
    return {record.message.data(), length};
}

AleRxObservation base_observation()
{
    AleRxObservation observation;
    observation.session.session = 5U;
    observation.session.generation = 2U;
    observation.sample_index = 123456U;
    set_text(observation.own_address, "KG7HF");
    set_text(observation.origin_address, "OM1");
    set_text(observation.destination_address, "KG7HF");
    return observation;
}

TEST_CASE("a complete call becomes one bounded factual record", "[standalone-terminal][ale-log]")
{
    auto observation = base_observation();
    observation.kind = AleRxObservationKind::call;
    ::modem_app::AleReceivedFrameDetails frame;
    frame.conclusion = ::modem_app::AleConclusion::tis;
    frame.origin_complete = true;
    frame.destination_complete = true;
    frame.invites_response = true;
    frame.command_count = 2U;
    frame.commands[0].kind = ::modem_app::AleCommandKind::amd;
    set_text(frame.commands[0].text, "MEET AT 0800 GRID DN06"); // payload, never logged
    observation.frame = frame;

    const auto record = make_ale_log_record(observation, 777000U);
    CHECK(record.control_time_us == 777000U);
    CHECK(record.session == 5U);
    CHECK(record.sample_position == 123456U);
    CHECK(record.sample_position_valid);
    CHECK(record.sequence == 0U); // delivery sequence is the host's
    CHECK(record.message_id == ale_log_call_id);
    CHECK(record.level == DiagnosticLevel::info);
    CHECK(record.category == DiagnosticCategory::session);
    const auto text = message_text(record);
    CHECK(text == "ALE call OM1 to KG7HF; reply invited; 2 commands");
    // The AMD payload stays out of the log, in any form.
    CHECK(text.find("MEET") == std::string::npos);
    CHECK(text.find("0800") == std::string::npos);
}

TEST_CASE("a sounding keeps the modem's own conclusion and nothing invented", "[standalone-terminal][ale-log]")
{
    auto observation = base_observation();
    observation.kind = AleRxObservationKind::sounding;
    observation.destination_address = {};
    ::modem_app::AleReceivedFrameDetails frame;
    frame.conclusion = ::modem_app::AleConclusion::twas;
    frame.origin_complete = true;
    frame.destination_complete = true;
    observation.frame = frame;

    const auto record = make_ale_log_record(observation, 1U);
    CHECK(record.message_id == ale_log_sounding_id);
    CHECK(message_text(record) == "ALE sounding TWAS OM1");
    // No frequency, quality or link claim appears anywhere.
    CHECK(message_text(record).find("Hz") == std::string::npos);
    CHECK(message_text(record).find("link") == std::string::npos);
}

TEST_CASE("a partial frame is a warning with honest unknowns", "[standalone-terminal][ale-log]")
{
    auto observation = base_observation();
    observation.kind = AleRxObservationKind::partial_frame;
    set_text(observation.origin_address, "OM");
    observation.destination_address = {}; // never heard
    ::modem_app::AleReceivedFrameDetails frame;
    frame.origin_complete = false;
    frame.destination_complete = false;
    frame.truncated = true;
    frame.chain_broken = true;
    observation.frame = frame;

    const auto record = make_ale_log_record(observation, 2U);
    CHECK(record.message_id == ale_log_partial_frame_id);
    CHECK(record.level == DiagnosticLevel::warning);
    CHECK(message_text(record) == "ALE partial frame OM? to unknown?; truncated; chain broken");
}

TEST_CASE("a discontinuity is a warning that assembly restarts", "[standalone-terminal][ale-log]")
{
    auto observation = base_observation();
    observation.kind = AleRxObservationKind::discontinuity;
    const auto record = make_ale_log_record(observation, 3U);
    CHECK(record.message_id == ale_log_discontinuity_id);
    CHECK(record.level == DiagnosticLevel::warning);
    CHECK(message_text(record) == "ALE input discontinuity; frame assembly restarts");
}

TEST_CASE("addresses are bounded copies and overflow is visible", "[standalone-terminal][ale-log]")
{
    auto observation = base_observation();
    observation.kind = AleRxObservationKind::partial_frame;
    // A full, UNTERMINATED address array: the copy is bounded by the array
    // itself and reads exactly its 16 bytes, never past them.
    observation.origin_address.fill('A');
    observation.destination_address.fill('B');
    ::modem_app::AleReceivedFrameDetails frame;
    frame.origin_complete = false;
    frame.destination_complete = false;
    frame.truncated = true;
    frame.chain_broken = true;
    frame.acquired_mid_chain = true;
    frame.command_count = 12U;
    observation.frame = frame;

    const auto record = make_ale_log_record(observation, 4U);
    const auto text = message_text(record);
    CHECK(text.find(std::string(16U, 'A')) != std::string::npos);
    CHECK(text.find(std::string(17U, 'A')) == std::string::npos);
    // The record stays null-terminated and the truncation is visible.
    CHECK(record.message.back() == '\0');
    CHECK(text.size() <= record.message.size() - 1U);
    CHECK(text.ends_with(".."));
}

} // namespace
} // namespace modem_test
