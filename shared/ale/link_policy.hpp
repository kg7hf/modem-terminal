/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/link_controller.hpp"
#include "shared/ale/received_frame.hpp"

namespace modem_app
{

[[nodiscard]] inline bool exchange_owns_channel(const AleLinkSnapshot& snapshot) noexcept
{
    return snapshot.state != modem::m141::Ale2GLinkState::idle || snapshot.pending_transmission.has_value();
}

[[nodiscard]] inline bool link_channel_ready(const AleLinkChannelState& channel) noexcept
{
    return channel.session != 0U && channel.channel_generation != 0U && channel.live && channel.channel_tx_permitted && channel.radio_ready && channel.confirmed_frequency_hz.value_or(0U) != 0U;
}

[[nodiscard]] inline bool link_transmit_permitted(const AleLinkSnapshot& snapshot) noexcept
{
    return snapshot.configured && link_channel_ready(snapshot.channel) && snapshot.channel.tx_enabled && snapshot.channel.output_ready && snapshot.cleanup.is_ok();
}

[[nodiscard]] inline ::modem::common::Status synchronize_link_answer(AleLinkController& controller, bool requested) noexcept
{
    return controller.set_answer_enabled(requested && link_transmit_permitted(controller.snapshot()));
}

[[nodiscard]] inline ::modem::m141::Ale2GLqaReport protocol_receive_report(const std::optional<AleLocalQuality>& quality) noexcept
{
    ::modem::m141::Ale2GLqaReport report;
    if (quality && quality->word_count != 0U && quality->mean_vote_disagreements <= ::modem::m141::ale_lqa_vote_maximum)
    {
        report.ber = ::modem::m141::ale_lqa_ber_code_for_votes(quality->mean_vote_disagreements);
    }
    return report;
}

// ACK and linked-state termination both use the core reply builder.
[[nodiscard]] inline bool recovered_ale_reply_matches(const ::modem::m141::Ale2GReceivedFrame& frame,
                                                        std::string_view own_address, std::string_view peer,
                                                        ::modem::m141::Ale2GLinkState phase) noexcept
{
    using ::modem::m141::Ale2GLinkState;
    using ::modem::m141::Ale2GWordType;
    const bool response = phase == Ale2GLinkState::awaiting_response;
    const bool linked = phase == Ale2GLinkState::linked;
    if ((!response && !linked && phase != Ale2GLinkState::awaiting_ack) || !frame.acquired_mid_chain || !frame.concluded ||
        frame.group_call || frame.aqc || frame.overflow_elements != 0U || (linked && frame.invites_response))
    {
        return false;
    }

    bool destination{};
    bool origin{};
    bool report{};
    for (const auto& element : frame.view())
    {
        if (!element.complete() || element.chain_broken || element.truncated)
        {
            return false;
        }
        switch (element.type)
        {
        case Ale2GWordType::to:
            if (origin || report || element.view() != own_address)
            {
                return false;
            }
            destination = true;
            break;
        case Ale2GWordType::cmd:
            if (linked || !destination || origin || report || element.word_count != 1U ||
                !::modem::m141::ale_is_lqa_word(element.lead_word))
            {
                return false;
            }
            report = true;
            break;
        case Ale2GWordType::tis:
        case Ale2GWordType::twas:
            if (!destination || origin || element.view() != peer || (response && element.type != Ale2GWordType::tis) ||
                (linked && element.type != Ale2GWordType::twas))
            {
                return false;
            }
            origin = true;
            break;
        default:
            return false;
        }
    }
    return destination && origin;
}

[[nodiscard]] inline bool link_cleanup_retained(const AleLinkSnapshot& snapshot) noexcept
{
    return snapshot.pending_transmission.has_value() || !snapshot.cleanup.is_ok();
}

} // namespace modem_app
