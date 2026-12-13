/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/receive_decoder.hpp"

namespace modem_app
{

namespace
{
namespace core = ::modem::m141;

static_assert(AleReceivedFrameDetails::raw_word_capacity == core::Ale2GReceptionDetails::raw_word_capacity);
static_assert(AleReceivedFrameDetails::command_capacity == core::Ale2GReceptionDetails::command_capacity);
static_assert(AleReceivedCommand::text_capacity == core::Ale2GReceivedCommand::text_capacity);

[[nodiscard]] AleConclusion conclusion(core::Ale2GConclusion value) noexcept
{
    switch (value)
    {
    case core::Ale2GConclusion::tis:
        return AleConclusion::tis;
    case core::Ale2GConclusion::twas:
        return AleConclusion::twas;
    case core::Ale2GConclusion::from:
        return AleConclusion::from;
    case core::Ale2GConclusion::none:
        break;
    }

    return AleConclusion::none;
}

[[nodiscard]] AleCommandKind command_kind(core::Ale2GCommandKind value) noexcept
{
    switch (value)
    {
    case core::Ale2GCommandKind::amd:
        return AleCommandKind::amd;
    case core::Ale2GCommandKind::lqa:
        return AleCommandKind::lqa;
    case core::Ale2GCommandKind::unknown:
        break;
    }

    return AleCommandKind::unknown;
}

[[nodiscard]] AleReceivedCommand received_command(const core::Ale2GReceivedCommand& from) noexcept
{
    AleReceivedCommand command{};
    command.kind = command_kind(from.kind);
    command.raw_word = from.raw_word;
    command.valid = from.valid;
    command.text = from.text;
    if (from.peer_lqa)
    {
        command.peer_lqa = AlePeerLqa{from.peer_lqa->report_requested, from.peer_lqa->ber_code, from.peer_lqa->sinad_db, from.peer_lqa->multipath_ms};
    }

    return command;
}

// The reception's details in this station's type, whole: nothing of the previous
// reception survives in it.
void copy_details(const core::Ale2GReceptionDetails& from, AleReceivedFrameDetails& to) noexcept
{
    to = {};
    to.conclusion = conclusion(from.conclusion);
    to.origin_complete = from.origin_complete;
    to.destination_complete = from.destination_complete;
    to.chain_broken = from.chain_broken;
    to.truncated = from.truncated;
    to.acquired_mid_chain = from.acquired_mid_chain;
    to.invites_response = from.invites_response;
    to.group_call = from.group_call;
    to.first_sample = from.first_sample;
    to.raw_words = from.raw_words;
    to.raw_word_count = from.raw_word_count;
    to.raw_words_omitted = from.raw_words_omitted;
    // The count is bounded by the same capacity (the static_asserts above).
    for (std::size_t index = 0U; index < from.command_count; ++index)
    {
        to.commands[index] = received_command(from.commands[index]);
    }
    to.command_count = from.command_count;
    if (from.local_quality)
    {
        to.local_quality = AleLocalQuality{from.local_quality->mean_vote_disagreements, from.local_quality->word_count};
    }
    if (from.estimated_snr)
    {
        to.estimated_snr = AleEstimatedSnr{from.estimated_snr->db, from.estimated_snr->signal_symbols, from.estimated_snr->minimum_baseline_symbols};
    }
}

[[nodiscard]] AleObservationKind observation_kind(::modem::m141::Ale2GReceptionKind kind) noexcept
{
    switch (kind)
    {
    case ::modem::m141::Ale2GReceptionKind::sounding:
        return AleObservationKind::sounding;
    case ::modem::m141::Ale2GReceptionKind::call:
        return AleObservationKind::call;
    case ::modem::m141::Ale2GReceptionKind::partial_frame:
        return AleObservationKind::partial_frame;
    }

    return AleObservationKind::partial_frame;
}
} // namespace

void AleReceptionBridge::bind(AleReceiveEpoch epoch, AleObservationSink& sink, AleProtocolFrameSink* protocol) noexcept
{
    mSink = &sink;
    mProtocol = protocol;
    mEpoch = epoch;
    mConfirmedFrequencyHz = {};
    mConfirmedChannelIdentity = {};
    mCaptureTag = 0U;
}

void AleReceptionBridge::set_capture_channel(std::string_view identity, std::optional<std::uint64_t> frequency_hz, std::uint64_t tag) noexcept
{
    mConfirmedChannelIdentity = identity;
    mCaptureTag = tag;
    set_confirmed_frequency(frequency_hz);
}

Status AleReceptionBridge::publish(AleObservationView observation) noexcept
{
    observation.confirmed_channel_identity = mConfirmedChannelIdentity;
    observation.capture_tag = mCaptureTag;
    return mSink->publish(mEpoch, observation);
}

// The protocol consumer sees a frame before the observation is published, as it
// always has. The core says which frames are deliverable; this side checks that
// a consumer is bound.
Status AleReceptionBridge::on_reception(const ::modem::m141::Ale2GReception& reception) noexcept
{
    copy_details(*reception.details, mDetails);
    const auto end = from_core(reception.end);
    if (reception.deliverable && mProtocol != nullptr)
    {
        mProtocol->on_protocol_frame(*reception.frame, mEpoch, end, mCaptureTag, mDetails.local_quality);
    }

    return publish({observation_kind(reception.kind), end, reception.origin_address, reception.destination_address, mConfirmedFrequencyHz, AleObservationOrigin::decoded, &mDetails});
}

Status AleReceptionBridge::on_discontinuity(::modem::m141::Ale2GSamplePosition next) noexcept
{
    return publish({.kind = AleObservationKind::discontinuity, .position = from_core(next), .confirmed_frequency_hz = mConfirmedFrequencyHz, .origin = AleObservationOrigin::decoded});
}

bool AleReceptionBridge::accept_recovered_leading_repeat() const noexcept
{
    return mProtocol != nullptr && mProtocol->accept_recovered_leading_repeat();
}

void AleReceiveFramer::bind(AleReceiveEpoch epoch, AleObservationSink& sink, AleProtocolFrameSink* protocol) noexcept
{
    mBridge.bind(epoch, sink, protocol);
    mFramer.bind(mBridge);
}

Status AleReceiveDecoder::open(AleReceiveEpoch epoch, AleObservationSink& sink, std::uint64_t segment, AleProtocolFrameSink* protocol) noexcept
{
    if (epoch.session == 0U || epoch.generation == 0U)
    {
        return {StatusCode::invalid_argument, "ALE decoder needs a valid epoch"};
    }

    // The core's open returns an error for a stream that is already open, before this side's state moves.
    const auto opened = mDecoder.open(mBridge, segment);
    if (opened.is_ok())
    {
        mBridge.bind(epoch, sink, protocol);
    }

    return opened;
}

} // namespace modem_app
