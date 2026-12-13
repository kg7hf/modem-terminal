/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "operator_log_records.hpp"

#include <algorithm>
#include <span>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticRecord;

// A bounded writer into the record's fixed message field. Overflow is
// VISIBLE: the text ends in ".." instead of being silently cut mid-claim.
class BoundedText
{
public:
    explicit BoundedText(std::span<char> output) noexcept : mOutput(output) {}

    void append(std::string_view text) noexcept
    {
        for (const char byte : text)
        {
            if (mLength + 1U >= mOutput.size()) // keep room for the terminator
            {
                mTruncated = true;
                break;
            }
            mOutput[mLength++] = byte;
        }
        finish();
    }

private:
    void finish() noexcept
    {
        if (mTruncated && mOutput.size() >= 3U)
        {
            mOutput[mOutput.size() - 3U] = '.';
            mOutput[mOutput.size() - 2U] = '.';
            mOutput[mOutput.size() - 1U] = '\0';
            return;
        }
        mOutput[mLength] = '\0';
    }

    std::span<char> mOutput;
    std::size_t mLength{};
    bool mTruncated{};
};

// The observation's fixed address storage, bounded by the array itself; an
// unterminated array can never read past its end.
template <std::size_t N> std::string_view address_text(const std::array<char, N>& address) noexcept
{
    const auto end = std::ranges::find(address, '\0');
    return {address.data(), static_cast<std::size_t>(std::distance(address.begin(), end))};
}

std::string_view conclusion_text(::modem_app::AleConclusion conclusion) noexcept
{
    switch (conclusion)
    {
    case ::modem_app::AleConclusion::tis:
        return "TIS";
    case ::modem_app::AleConclusion::twas:
        return "TWAS";
    case ::modem_app::AleConclusion::from:
        return "FROM";
    case ::modem_app::AleConclusion::none:
        break;
    }
    return {};
}

// The origin or destination as the modem reported it: the real address when
// one was heard, "unknown" when none was, and a trailing "?" when the frame
// says the field is incomplete. Nothing is ever filled in.
void append_party(BoundedText& text, std::string_view address, bool complete) noexcept
{
    text.append(address.empty() ? std::string_view{"unknown"} : address);
    if (!complete)
    {
        text.append("?");
    }
}

} // namespace

DiagnosticRecord make_ale_log_record(const AleRxObservation& observation, std::uint64_t control_time_us) noexcept
{
    DiagnosticRecord record;
    // The host assigns the delivery sequence and does any dedup; this record
    // carries only what was observed, stamped with the host's control time.
    record.control_time_us = control_time_us;
    record.session = observation.session.session;
    record.sample_position = observation.sample_index;
    record.sample_position_valid = true;
    record.category = DiagnosticCategory::session;
    record.level = DiagnosticLevel::info;

    BoundedText text{std::span<char>{record.message.data(), record.message.size()}};
    const bool origin_complete = !observation.frame || observation.frame->origin_complete;
    const bool destination_complete = !observation.frame || observation.frame->destination_complete;
    const auto origin = address_text(observation.origin_address);
    const auto destination = address_text(observation.destination_address);

    switch (observation.kind)
    {
    case AleRxObservationKind::sounding:
        record.message_id = ale_log_sounding_id;
        text.append("ALE sounding ");
        if (observation.frame && !conclusion_text(observation.frame->conclusion).empty())
        {
            text.append(conclusion_text(observation.frame->conclusion));
            text.append(" ");
        }
        append_party(text, origin, origin_complete);
        break;
    case AleRxObservationKind::call:
        record.message_id = ale_log_call_id;
        text.append(observation.frame && observation.frame->group_call ? "ALE group call " : "ALE call ");
        append_party(text, origin, origin_complete);
        text.append(" to ");
        append_party(text, destination, destination_complete);
        if (observation.frame && observation.frame->invites_response)
        {
            // An invitation to respond, not a made link; link success is the
            // host's to report, never this formatter's.
            text.append("; reply invited");
        }
        break;
    case AleRxObservationKind::partial_frame:
        record.message_id = ale_log_partial_frame_id;
        record.level = DiagnosticLevel::warning;
        text.append("ALE partial frame ");
        append_party(text, origin, origin_complete);
        text.append(" to ");
        append_party(text, destination, destination_complete);
        break;
    case AleRxObservationKind::discontinuity:
        record.message_id = ale_log_discontinuity_id;
        record.level = DiagnosticLevel::warning;
        text.append("ALE input discontinuity; frame assembly restarts");
        break;
    }

    if (observation.frame)
    {
        // Protocol facts only; command COUNT without any payload, since AMD
        // text and message bodies are never logged.
        if (observation.frame->truncated)
        {
            text.append("; truncated");
        }
        if (observation.frame->chain_broken)
        {
            text.append("; chain broken");
        }
        if (observation.frame->acquired_mid_chain)
        {
            text.append("; acquired mid-chain");
        }
        if (observation.frame->command_count == 1U)
        {
            text.append("; 1 command");
        }
        else if (observation.frame->command_count > 1U)
        {
            char digits[2]{static_cast<char>('0' + (observation.frame->command_count / 10U)), static_cast<char>('0' + (observation.frame->command_count % 10U))};
            text.append("; ");
            text.append(std::string_view{digits + (digits[0] == '0' ? 1 : 0), digits[0] == '0' ? 1U : 2U});
            text.append(" commands");
        }
    }
    return record;
}

} // namespace modem_app::terminal
