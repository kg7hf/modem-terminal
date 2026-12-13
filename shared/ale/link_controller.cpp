/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/link_controller.hpp"

#include "modem/m141/orderwire/ale_orderwire.hpp"

#include <algorithm>
#include <limits>

namespace modem_app
{
using ::modem::common::Status;
using ::modem::common::StatusCode;
using ::modem::m141::Ale2GLinkAction;
using ::modem::m141::Ale2GLinkState;

[[nodiscard]] static bool individual_address(std::string_view address) noexcept
{
    return !address.empty() && address.size() <= ::modem::m141::ale_max_address_characters &&
           std::ranges::all_of(address, [](char value) noexcept { return (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9'); });
}

[[nodiscard]] static bool valid_report(const ::modem::m141::Ale2GLqaReport& report) noexcept
{
    return report.ber <= ::modem::m141::ale_lqa_ber_no_measurement && report.sinad <= ::modem::m141::ale_lqa_sinad_no_measurement && report.multipath <= ::modem::m141::ale_lqa_mp_not_measured;
}

AleLinkController::AleLinkController(AleLinkOutput& output) noexcept : mOutput{output} {}

AleLinkController::~AleLinkController() noexcept
{
    if (!can_destroy())
    {
        ::modem::common::critical_error({StatusCode::busy, "Drain ALE output and confirm unkey before destroying its controller"});
    }
}

Status AleLinkController::configure(std::string_view own_address, const ::modem::m141::Ale2GLinkTiming& timing) noexcept
{
    if (mPending.has_value() || mStation.state() != Ale2GLinkState::idle)
    {
        return {StatusCode::busy, "Stop the ALE exchange before changing identity"};
    }
    if (!individual_address(own_address))
    {
        return {StatusCode::invalid_configuration, "ALE own address must be 1 to 15 uppercase letters or digits"};
    }
    const auto configured = mStation.configure(own_address, timing);
    if (!configured.is_ok())
    {
        return configured;
    }
    mConfigured = true;
    mAnswerEnabled = false;
    mChannel = {};
    mPeer = {};
    mLocalQuality.reset();
    mPeerReport.reset();
    mEvent = {};
    mOutcome = {};
    mCleanup = {};
    return Status::success();
}

Status AleLinkController::transmit_permission() const noexcept
{
    if (!mConfigured || mChannel.session == 0U || mChannel.channel_generation == 0U || !mChannel.live || !mChannel.tx_enabled || !mChannel.channel_tx_permitted || !mChannel.radio_ready ||
        !mChannel.output_ready || !mChannel.confirmed_frequency_hz.has_value() || mChannel.confirmed_frequency_hz.value() == 0U)
    {
        return {StatusCode::unavailable, "ALE TX needs a live owned session, permitted confirmed channel, ready radio/output and explicit TX enable"};
    }
    if (!mCleanup.is_ok())
    {
        return mCleanup;
    }
    return Status::success();
}

// 50K: Changing the radio context must not move a live handshake to a new channel.
// Detail: Drain the old owner before replacing its generation. A failed drain
// leaves both the old ticket and context intact for recovery.
// 5th grade: Finish putting down the old microphone before picking up a new one.
Status AleLinkController::set_channel(const AleLinkChannelState& channel) noexcept
{
    const bool changed_context = channel.session != mChannel.session || channel.channel_generation != mChannel.channel_generation || channel.live != mChannel.live ||
                                 channel.confirmed_frequency_hz != mChannel.confirmed_frequency_hz;
    if (channel != mChannel && (mPending.has_value() || mStation.state() != Ale2GLinkState::idle))
    {
        const auto aborted = fail({StatusCode::unavailable, "ALE channel or device permission changed during an exchange"});
        if (!mCleanup.is_ok())
        {
            return aborted;
        }
    }
    if (changed_context)
    {
        mPeer = {};
        mLocalQuality.reset();
        mPeerReport.reset();
    }
    mChannel = channel;
    if (!transmit_permission().is_ok())
    {
        mAnswerEnabled = false;
    }
    return Status::success();
}

Status AleLinkController::set_answer_enabled(bool enabled) noexcept
{
    if (enabled)
    {
        const auto permitted = transmit_permission();
        if (!permitted.is_ok())
        {
            return permitted;
        }
    }
    mAnswerEnabled = enabled;
    return Status::success();
}

void AleLinkController::remember_peer() noexcept
{
    const auto peer = mStation.peer();
    if (!peer.empty())
    {
        mPeer = {};
        std::ranges::copy(peer, mPeer.begin());
    }
}

// 50K: Preserve the original fault and separately report whether cleanup worked.
// Detail: A failed start may already own devices. Keep its frame and ticket until
// stop proves playback drained and the keyer released. No protocol timer advances.
// 5th grade: A broken microphone is still ours until we know it stopped sending.
Status AleLinkController::fail(Status error) noexcept
{
    if (mLinkedMessage == AleLinkedMessageState::pending || mLinkedMessage == AleLinkedMessageState::cancelling)
    {
        mLinkedMessage = AleLinkedMessageState::failed;
    }
    mOutcome = error;
    mAnswerEnabled = false;
    mChannel.tx_enabled = false;
    if (mPending.has_value())
    {
        mCleanup = mOutput.stop_and_drain();
        if (!mCleanup.is_ok())
        {
            return error;
        }
        mPending.reset();
    }
    mStation.release();
    return error;
}

// 50K: The core decides what to send; application policy decides if output may run.
// Detail: Reserve a unique ticket before start, since failure may acquire output.
// The core frame stays unchanged while pending. Only a correlated completion can
// advance the core handshake; elapsed wall time is not proof of transmission.
// 5th grade: Write the ticket before handing over the message, then wait for a receipt.
Status AleLinkController::consume(::modem::m141::Ale2GLinkEvent event) noexcept
{
    if (event.action != Ale2GLinkAction::none || event.abort_reason != ::modem::m141::Ale2GLinkAbort::none)
    {
        mEvent = event; // Idle ticks must not erase the last meaningful abort reason.
    }
    remember_peer();
    if (event.action == Ale2GLinkAction::aborted)
    {
        const bool timed_out = event.abort_reason == ::modem::m141::Ale2GLinkAbort::response_timeout || event.abort_reason == ::modem::m141::Ale2GLinkAbort::acknowledgment_timeout;
        return fail({timed_out ? StatusCode::timeout : StatusCode::unavailable, "ALE core aborted the exchange; see protocol abort reason"});
    }
    if (event.action != Ale2GLinkAction::transmit)
    {
        return Status::success();
    }
    if (mStation.state() == Ale2GLinkState::responding && !mAnswerEnabled)
    {
        return fail({StatusCode::unavailable, "Automatic ALE response permission was withdrawn"});
    }
    const auto permitted = transmit_permission();
    if (!permitted.is_ok())
    {
        return fail(permitted);
    }
    if (mPending.has_value() || mSequence == std::numeric_limits<std::uint64_t>::max())
    {
        return fail({StatusCode::busy, "ALE output ticket unavailable"});
    }
    mPending = AleLinkTransmissionToken{mChannel.session, mChannel.channel_generation, ++mSequence};
    // Reply and acknowledgment legs must not emit knowingly late PCM. The
    // core's Tt bounds preparation; it is not a measured peer-ready deadline.
    const auto phase = mStation.state();
    const std::optional<std::uint32_t> preparation_budget =
        phase == Ale2GLinkState::responding || phase == Ale2GLinkState::acknowledging ? std::optional<std::uint32_t>{::modem::m141::ale_tune_time_ms} : std::nullopt;
    const auto started = mOutput.start(mPending.value(), mStation.outgoing(), mStation.outgoing_scanning_words(), preparation_budget);
    return started.is_ok() ? Status::success() : fail(started);
}

Status AleLinkController::call(std::string_view peer, bool directed_lqa, std::uint32_t now_ms, const ::modem::m141::Ale2GLqaReport& local_report) noexcept
{
    const auto permitted = transmit_permission();
    if (!permitted.is_ok())
    {
        return permitted;
    }
    if (mPending.has_value() || mStation.state() != Ale2GLinkState::idle)
    {
        return {StatusCode::busy, "An ALE exchange is already active"};
    }
    if (!individual_address(peer) || peer == mStation.own_address() || !valid_report(local_report))
    {
        return {StatusCode::invalid_argument, "Invalid individual ALE peer or LQA report"};
    }
    auto report = local_report;
    report.report_requested = directed_lqa;
    mStation.set_lqa_report(report);
    const auto begun = mStation.begin_call(peer, now_ms);
    if (!begun)
    {
        return begun.error();
    }
    mPeerReport.reset();
    mLocalQuality.reset(); // A call's optional report is not a new receive measurement.
    mEvent = {};
    mOutcome = {};
    mCleanup = {};
    return consume(begun.value());
}

// 50K: A call can carry a short AMD text message, and then it cannot also ask for LQA.
// Detail: The same permission, busy and peer checks as call() run first, then the
// text check, so a refusal leaves everything as it was. The core's own message
// builder makes the frame (begin_call with an orderwire); this adapter never
// encodes AMD itself. The LQA report is reset to "not requested, no measurement"
// on purpose: the core refuses a message with an LQA request, and a request left
// over from an earlier call must not leak into this one. The core runs on a copy
// that is kept only once the call is built.
// 5th grade: Write the note, check it is spelled with allowed letters, and only
// then hand it over; a note can't also carry a "how well do you hear me" question.
Status AleLinkController::call_with_message(std::string_view peer, std::string_view text, std::uint32_t now_ms) noexcept
{
    const auto permitted = transmit_permission();
    if (!permitted.is_ok())
    {
        return permitted;
    }
    if (mPending.has_value() || mStation.state() != Ale2GLinkState::idle)
    {
        return {StatusCode::busy, "An ALE exchange is already active"};
    }
    if (!individual_address(peer) || peer == mStation.own_address())
    {
        return {StatusCode::invalid_argument, "Invalid individual ALE peer"};
    }
    if (text.empty() || !::modem::m141::ale_amd_text_valid(text))
    {
        return {StatusCode::invalid_argument, "ALE message must be 1 to 90 characters of ASCII space through underscore"};
    }
    auto next = mStation;
    next.set_lqa_report(::modem::m141::Ale2GLqaReport{});
    const auto begun = next.begin_call(peer, now_ms, text);
    if (!begun)
    {
        return begun.error();
    }
    mStation = next;
    mPeerReport.reset();
    mLocalQuality.reset();
    mEvent = {};
    mOutcome = {};
    mCleanup = {};
    return consume(begun.value());
}

// 50K: Only an admitted live individual exchange reaches the core decision maker.
// Detail: Check captured source/channel identity, completeness and answer policy
// BEFORE core on_frame (which may prepare a reply). During a link, foreign peers
// cannot overwrite its peer LQA. Core still owns protocol address/timing checks.
// 5th grade: Listen to the right conversation before deciding whether to answer.
Status AleLinkController::send_linked_message(std::string_view peer, std::string_view text) noexcept
{
    if (mPending)
    {
        return {StatusCode::busy, "ALE output has not drained"};
    }
    if (mStation.state() != Ale2GLinkState::linked || peer.empty() || peer != mStation.peer())
    {
        return {StatusCode::unavailable, "Select the currently linked ALE peer"};
    }
    if (const auto permitted = transmit_permission(); !permitted.is_ok())
    {
        return permitted;
    }
    const auto prepared = mStation.send_linked_message(text);
    if (!prepared)
    {
        return prepared.error();
    }

    mLinkedMessage = AleLinkedMessageState::pending;
    return consume(prepared.value());
}

Status AleLinkController::on_frame(const ::modem::m141::Ale2GReceivedFrame& frame, std::uint64_t session, std::uint64_t channel_generation, std::uint32_t now_ms,
                                   const ::modem::m141::Ale2GLqaReport& local_report) noexcept
{
    if (session != mChannel.session || channel_generation != mChannel.channel_generation || !mChannel.live || !mConfigured)
    {
        return {StatusCode::unavailable, "ALE frame belongs to a retired or non-live source/channel"};
    }
    if (mPending.has_value() || !mCleanup.is_ok())
    {
        return {StatusCode::busy, "ALE output has not drained"};
    }
    const auto* origin = frame.origin();
    const auto* destination = frame.destination();
    if (!frame.concluded || frame.group_call || frame.aqc || frame.overflow_elements != 0U || origin == nullptr || !origin->complete() || !individual_address(origin->view()))
    {
        return Status::success();
    }
    const bool idle = mStation.state() == Ale2GLinkState::idle;
    if (idle)
    {
        if (!mAnswerEnabled || !frame.invites_response || destination == nullptr || !destination->complete() || destination->view() != mStation.own_address())
        {
            return Status::success();
        }
        const auto permitted = transmit_permission();
        if (!permitted.is_ok())
        {
            return permitted;
        }
    }
    else if (origin->view() != mStation.peer())
    {
        return Status::success();
    }
    if (!valid_report(local_report))
    {
        return {StatusCode::invalid_argument, "Invalid ALE receive-quality report"};
    }
    if (idle)
    {
        mPeerReport.reset();
        mLocalQuality.reset();
        mOutcome = {};
    }
    const auto previous_state = mStation.state();
    // The core owns the distinction between a repeated call and a final ACK:
    // interoperating callers may conclude that ACK with either TIS or TWAS.
    // Evaluate its bounded value state before committing an automatic response
    // when answer permission has been withdrawn; do not duplicate that protocol.
    auto next = mStation;
    next.set_lqa_report(local_report);
    const auto event = next.on_frame(frame, now_ms);
    if (!mAnswerEnabled && event.action == Ale2GLinkAction::transmit && next.state() == Ale2GLinkState::responding)
    {
        return Status::success();
    }
    mStation = next;
    const bool acted = event.action != Ale2GLinkAction::none || mStation.state() != previous_state;
    if (acted)
    {
        mLocalQuality = local_report;
        if (mStation.has_peer_lqa_report())
        {
            // Fresh acceptance = the first report after the per-exchange
            // reset; the revision is what consumers bind to, since a later
            // exchange may legitimately carry identical values.
            const bool fresh = !mPeerReport.has_value();
            mPeerReport = mStation.peer_lqa_report();
            if (fresh)
            {
                ++mPeerReportRevision;
            }
        }
    }
    return consume(event);
}

Status AleLinkController::tick(std::uint32_t now_ms) noexcept
{
    if (mPending.has_value())
    {
        return mCleanup.is_ok() ? Status::success() : mCleanup;
    }
    return consume(mStation.on_tick(now_ms));
}

Status AleLinkController::on_transmit_complete(AleLinkTransmissionToken token, Status outcome, std::uint32_t now_ms) noexcept
{
    if (!mPending.has_value() || token != mPending.value())
    {
        return {StatusCode::unavailable, "Stale ALE transmit completion"};
    }
    if (mLinkedMessage == AleLinkedMessageState::cancelling)
    {
        return {StatusCode::unavailable, "Linked message cancellation is still settling"};
    }
    if (!mOutcome.is_ok())
    {
        return fail(mOutcome); // An earlier fault cannot become success through a late callback.
    }
    if (!outcome.is_ok())
    {
        return fail(outcome);
    }
    mPending.reset();
    const auto event = mStation.on_transmit_complete(now_ms);
    if (event.action == Ale2GLinkAction::message_sent)
    {
        mLinkedMessage = AleLinkedMessageState::transmitted;
    }
    return consume(event);
}

Status AleLinkController::terminate() noexcept
{
    if (mPending.has_value())
    {
        return {StatusCode::busy, "ALE output has not drained"};
    }
    const auto permitted = transmit_permission();
    if (!permitted.is_ok())
    {
        return permitted;
    }
    const auto termination = mStation.terminate_link();
    return termination ? consume(termination.value()) : termination.error();
}

Status AleLinkController::stop() noexcept
{
    if (mLinkedMessage == AleLinkedMessageState::pending)
    {
        mLinkedMessage = AleLinkedMessageState::cancelling;
    }
    mAnswerEnabled = false;
    mChannel.tx_enabled = false;
    if (mPending.has_value())
    {
        mCleanup = mOutput.stop_and_drain();
        if (!mCleanup.is_ok())
        {
            mOutcome = mCleanup;
            return mCleanup;
        }
        mPending.reset();
    }
    if (mLinkedMessage == AleLinkedMessageState::cancelling)
    {
        mLinkedMessage = AleLinkedMessageState::cancelled;
    }
    mStation.release();
    mEvent = {};
    return Status::success();
}

AleLinkSnapshot AleLinkController::snapshot() const noexcept
{
    return {mStation.state(), mEvent, mPeer, mChannel, mPending, mLocalQuality, mPeerReport, mPeerReportRevision, mOutcome, mCleanup, mAnswerEnabled, mConfigured, mLinkedMessage};
}

} // namespace modem_app
