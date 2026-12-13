/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/station_engine.hpp"

#include "shared/ale/link_policy.hpp"

#include <algorithm>
#include <chrono>

namespace modem_app::station
{
namespace
{

using ::modem::m141::Ale2GLinkAbort;
using ::modem::m141::Ale2GLinkAction;
using ::modem::m141::Ale2GLinkState;

constexpr std::string_view link_failed_text = "link failed";
// The core counts ALE traffic with the linked peer, received or sent, and nothing else on the channel.
constexpr std::string_view link_inactive_text = "Link ended: no ALE traffic within the inactivity timeout.";

// The link's timing with the record's inactivity timeout. The core counts the
// time itself (Ale2GLinkTiming::wait_for_activity_ms, zero is disabled); the
// engine keeps no timer for it. The validator bounds the value to 3600 s, so
// the product fits.
[[nodiscard]] ::modem::m141::Ale2GLinkTiming link_timing(const Settings& settings) noexcept
{
    ::modem::m141::Ale2GLinkTiming timing{};
    timing.wait_for_activity_ms = settings.link_timeout_seconds * 1000U;
    return timing;
}

[[nodiscard]] std::string_view text_of(const char* message) noexcept
{
    return message != nullptr ? std::string_view{message} : std::string_view{};
}

[[nodiscard]] LinkPhase link_phase(Ale2GLinkState phase) noexcept
{
    switch (phase)
    {
    case Ale2GLinkState::idle:
        return LinkPhase::idle;
    case Ale2GLinkState::calling:
        return LinkPhase::calling;
    case Ale2GLinkState::awaiting_response:
    case Ale2GLinkState::awaiting_replies:
        return LinkPhase::waiting_response;
    case Ale2GLinkState::responding:
    case Ale2GLinkState::awaiting_slot:
        return LinkPhase::responding;
    case Ale2GLinkState::awaiting_ack:
    case Ale2GLinkState::acknowledging:
        return LinkPhase::waiting_ack;
    case Ale2GLinkState::linked:
        return LinkPhase::linked;
    }
    return LinkPhase::faulted;
}

[[nodiscard]] MessagePhase message_phase(AleLinkedMessageState state) noexcept
{
    switch (state)
    {
    case AleLinkedMessageState::idle:
        break;
    case AleLinkedMessageState::pending:
        return MessagePhase::pending;
    case AleLinkedMessageState::cancelling:
        return MessagePhase::cancelling;
    case AleLinkedMessageState::transmitted:
        return MessagePhase::transmitted;
    case AleLinkedMessageState::failed:
        return MessagePhase::failed;
    case AleLinkedMessageState::cancelled:
        return MessagePhase::cancelled;
    }
    return MessagePhase::idle;
}

[[nodiscard]] PeerLqa peer_quality(const ::modem::m141::Ale2GLqaReport& report) noexcept
{
    PeerLqa lqa{};
    if (report.ber != ::modem::m141::ale_lqa_ber_no_measurement)
    {
        lqa.ber_code = static_cast<std::uint8_t>(report.ber);
    }
    if (report.sinad != ::modem::m141::ale_lqa_sinad_no_measurement)
    {
        lqa.sinad_db = static_cast<std::uint8_t>(report.sinad);
    }
    if (report.multipath != ::modem::m141::ale_lqa_mp_not_measured)
    {
        lqa.multipath_ms = static_cast<std::uint8_t>(report.multipath);
    }
    return lqa;
}

[[nodiscard]] Address address_of(const std::array<char, 16U>& text) noexcept
{
    Address address{};
    static_cast<void>(address.assign(std::string_view{text.data()}));
    return address;
}

} // namespace

CoreStatus Engine::core_status(CommandStatus value, const char* message) noexcept
{
    switch (value)
    {
    case CommandStatus::ok:
        return CoreStatus::success();
    case CommandStatus::busy:
        return {CoreCode::busy, message};
    case CommandStatus::invalid:
        return {CoreCode::invalid_configuration, message};
    case CommandStatus::unavailable:
        return {CoreCode::unavailable, message};
    case CommandStatus::stale:
    case CommandStatus::failed:
        break;
    }
    return {CoreCode::io_error, message};
}

CommandStatus Engine::command_status(const CoreStatus& value) noexcept
{
    switch (value.code)
    {
    case CoreCode::ok:
        return CommandStatus::ok;
    case CoreCode::busy:
        return CommandStatus::busy;
    case CoreCode::invalid_configuration:
    case CoreCode::invalid_argument:
        return CommandStatus::invalid;
    case CoreCode::unavailable:
        return CommandStatus::unavailable;
    default:
        return CommandStatus::failed;
    }
}

Engine::Engine(Environment& environment, const AleReceiveClock& clock, ::modem::m141::AleTxStorage transmit_storage) noexcept
    : mEnvironment{environment}, mClock{clock}, mScan{environment, environment, clock}, mPlayback{environment, clock, transmit_storage}, mLink{mPlayback}, mScope{environment.issue_identity()},
      mSession{environment.issue_identity()}
{
    mPlan.tx_preference = mArmed;
    mPlan.auto_answer = mAnswerPreference;
    static_cast<void>(mPlayback.configure_device("Modem output", std::chrono::milliseconds{0}));
}

std::uint32_t Engine::time_ms() const noexcept
{
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(mClock.now().monotonic.time_since_epoch()).count());
}

void Engine::set_detail(std::string_view text) noexcept
{
    static_cast<void>(mDetail.assign(text.substr(0U, Reason::capacity())));
}

void Engine::append_detail(std::string_view text) noexcept
{
    // The detail is shown to the operator, not parsed. If the sentence no
    // longer fits it is left as it was.
    std::array<char, Reason::capacity()> joined{};
    const auto current = mDetail.view();
    if (current.size() + text.size() > joined.size())
    {
        return;
    }
    std::ranges::copy(current, joined.begin());
    std::ranges::copy(text, joined.begin() + static_cast<std::ptrdiff_t>(current.size()));
    static_cast<void>(mDetail.assign(std::string_view{joined.data(), current.size() + text.size()}));
}

void Engine::remember(CoreStatus value) noexcept
{
    if (!value.is_ok() && value.code != CoreCode::busy && value.message != nullptr)
    {
        set_detail(value.message);
    }
}

bool Engine::idle() const noexcept
{
    const auto current = mLink.snapshot();
    return mScan.snapshot().phase == AleScanPhase::stopped && current.state == Ale2GLinkState::idle && !current.pending_transmission && !mSounding && !mEnvironment.radio_pending() && !mStopping &&
           !mPreparingScan && !mScanRadioOwned && !mTxStopPending;
}

const Group* Engine::selected_group() const noexcept
{
    const auto groups = mPlan.groups.values();
    if (!mPlan.selected_group || *mPlan.selected_group >= groups.size())
    {
        return nullptr;
    }
    return &groups[*mPlan.selected_group];
}

std::optional<std::size_t> Engine::channel_index() const noexcept
{
    const auto frequency = mEnvironment.radio().confirmed_hz;
    const auto active = mScan.snapshot();
    const auto* group = selected_group();
    if (!frequency || !active.confirmed || active.capture_tag == 0U || active.confirmed->frequency_hz != *frequency || group == nullptr)
    {
        return std::nullopt;
    }
    const std::string_view id{active.confirmed->identity.data()};
    const auto channels = mPlan.channels.values();
    for (const auto member : group->channel_indices.values())
    {
        if (member < channels.size() && channels[member].id.view() == id)
        {
            return static_cast<std::size_t>(member);
        }
    }
    return std::nullopt;
}

void Engine::inhibit_transmit() noexcept
{
    mTxInhibited = true;
    mInhibitedRxGeneration = mEnvironment.receive_generation();
    static_cast<void>(mLink.set_answer_enabled(false));
}

// 50K view: end only the transmit side of the station and return to receive.
// Detailed view: scan ownership and the user's permission survive. The link is
// stopped, the playback drained and unkeyed, and receive is readmitted. Any
// step that is not yet finished leaves a retry for the next step().
// 5th-grade view: put the microphone down and listen again, but keep the
// radio on the channel.
CoreStatus Engine::finish_transmit_stop() noexcept
{
    const auto before_stop = mLink.snapshot().state;
    const auto ended = mLink.stop();
    observe_exchange(before_stop, ended);
    mAutoUnlinkDue = false;
    mAutoUnlinking = false;
    const auto stopped = mPlayback.stop_and_drain();
    auto outcome = !stopped.is_ok() ? stopped : ended;
    if (outcome.is_ok())
    {
        interrupt_sounding();
        if (!mTxReadmissionStarted)
        {
            outcome = mEnvironment.refresh_receive();
            mTxReadmissionStarted = outcome.is_ok();
        }
        if (outcome.is_ok())
        {
            outcome = mEnvironment.service_receive();
        }
    }
    mTxCleanupRetry = outcome.code == CoreCode::busy;
    if (!outcome.is_ok())
    {
        remember(outcome);
        return outcome;
    }
    mTxStopPending = false;
    mTxReadmissionStarted = false;
    mResumeAfterExchange = mTxResumeScan;
    mTxResumeScan = false;
    set_detail("Transmit stopped; receive confirmed.");
    return CoreStatus::success();
}

// 50K view: tell the link what the station can do on the channel it is on.
// Detailed view: the link and the playback are given the same channel state
// whenever it changes: live, TX allowed, radio and output ready, confirmed
// frequency. A change of channel issues a new command scope, so an operator
// action prepared on the old channel is refused as stale.
// 5th-grade view: before each turn, check that the right door is open.
void Engine::synchronize_link() noexcept
{
    if (mSounding || mLink.snapshot().pending_transmission || mEnvironment.waiting_rx() || mStopping || mPreparingScan || mTxStopPending)
    {
        return;
    }
    const auto active = mScan.snapshot();
    const auto index = channel_index();
    const auto* group = selected_group();
    const auto radio = mEnvironment.radio();
    // A call from a stopped scan is on the radio's own frequency, which the plan need not name.
    const bool direct = direct_channel_confirmed();
    const bool admitted = (index.has_value() || direct) && !mEnvironment.receive_fenced() && !mScan.recovering_capture();
    if (admitted && mTxInhibited && mEnvironment.receive_generation() != 0U && mEnvironment.receive_generation() != mInhibitedRxGeneration && radio.phase == RadioPhase::receive_confirmed &&
        mEnvironment.output_ready())
    {
        mTxInhibited = false;
    }
    const auto next = AleLinkChannelState{.session = mSession,
                                          .channel_generation = admitted ? active.capture_tag : 0U,
                                          .live = admitted,
                                          .tx_enabled = mArmed && !mTxInhibited,
                                          .channel_tx_permitted = admitted && (direct ? direct_tx_permitted(mDirectCall->frequency_hz)
                                                                                      : group != nullptr && group->tx_allowed && mPlan.channels.values()[*index].tx_allowed),
                                          .radio_ready = admitted && mEnvironment.available(),
                                          .output_ready = mEnvironment.output_ready(),
                                          .confirmed_frequency_hz = admitted ? radio.confirmed_hz : std::nullopt};
    if (next == mLink.snapshot().channel)
    {
        return;
    }
    const auto bound = mPlayback.bind_channel(next);
    if (!bound.is_ok())
    {
        remember(bound);
        return;
    }
    const auto changed = mLink.set_channel(next);
    if (!changed.is_ok())
    {
        remember(changed);
        return;
    }
    if (mAnswerPreference && next.live && next.tx_enabled && next.channel_tx_permitted && next.radio_ready && next.output_ready)
    {
        remember(mLink.set_answer_enabled(true));
    }
    mScope = mEnvironment.issue_identity();
}

// One directed-exchange event, emitted on the OWNED transition path with
// event-time values, so the host's history admits it before any later view
// could change anything.
void Engine::emit_exchange(ExchangeOutcome outcome, ExchangeEnd end, Ale2GLinkState previous, const AleLinkSnapshot& now_link, std::string_view detail) noexcept
{
    if (mObserver == nullptr)
    {
        return;
    }
    ExchangeNotice notice{};
    notice.exchange_id = mOpenExchangeId;
    notice.outcome = outcome;
    notice.end = end;
    notice.old_phase = link_phase(previous);
    notice.new_phase = link_phase(now_link.state);
    notice.own = mAddress;
    static_cast<void>(notice.peer.assign(std::string_view{now_link.peer.data()}));
    if (notice.peer.empty() && !mPendingCallPeer.empty())
    {
        notice.peer = mPendingCallPeer; // a refused call still names the peer it tried
    }
    notice.confirmed_hz = now_link.channel.confirmed_frequency_hz;
    if (now_link.local_receive_quality && now_link.local_receive_quality->ber != ::modem::m141::ale_lqa_ber_no_measurement)
    {
        notice.local_ber_code = static_cast<std::uint8_t>(now_link.local_receive_quality->ber);
    }
    notice.local_origin = mOpenLocalOrigin;
    notice.lqa_requested = mOpenLqaRequested;
    if (outcome == ExchangeOutcome::peer_report_received && now_link.peer_report)
    {
        notice.peer_lqa = peer_quality(*now_link.peer_report);
    }
    static_cast<void>(notice.detail.assign(detail.substr(0U, Reason::capacity())));
    mObserver->on_exchange(notice);
}

// Records the facts of the exchange the last link call changed. When the
// exchange has ended, the terminal outcome is chosen in the order the causes
// are told apart: a response timeout, a missing final ACK, a hard error, an
// operator stop, a station fault, a link that was up, anything else.
void Engine::observe_exchange(Ale2GLinkState previous, CoreStatus value) noexcept
{
    const auto now_link = mLink.snapshot();
    const auto state_now = now_link.state;
    if (mOpenExchangeId == 0U && state_now != Ale2GLinkState::idle)
    {
        // An INCOMING exchange (it arrived through on_frame); this station's own calls
        // pre-allocate their identity in perform() before output can even
        // start, so an immediate failure stays visible.
        mOpenExchangeId = mNextExchangeId++;
        mOpenLocalOrigin = false;
        mOpenLqaRequested = false;
        mOpenPeerReportSeen = false;
        mOpenRetireCause.reset();
        mOpenExchangeFailure.clear();
        mOpenUnlinkRequested = false;
    }
    if (mOpenExchangeId == 0U)
    {
        return;
    }
    if (mDirectCall && !mDirectCall->started)
    {
        // A call from a stopped scan has its identity from the Call command on,
        // and the link is idle until the frequency is taken. That idle is not an
        // ending. retire() clears the mark first, so a stop or a fault ends it.
        return;
    }
    // request_sent means the call PLAYED and unkeyed: the FSM enters
    // awaiting_response only after a completed transmission, so this is never
    // emitted at admission or intent, and a preparation or playback failure
    // never claims sent.
    if (mOpenLocalOrigin && state_now == Ale2GLinkState::awaiting_response && previous != Ale2GLinkState::awaiting_response)
    {
        emit_exchange(ExchangeOutcome::request_sent, ExchangeEnd::none, previous, now_link, "");
    }
    if (state_now == Ale2GLinkState::linked && previous != Ale2GLinkState::linked)
    {
        emit_exchange(ExchangeOutcome::linked, ExchangeEnd::none, previous, now_link, "local protocol outcome");
        // This station's own directed LQA call: the link controller reports
        // the link only after this station's acknowledgment, the last leg of
        // the exchange, has played, drained and unkeyed. Its termination is
        // owed from now (pump_auto_unlink).
        mAutoUnlinkDue = mOpenLocalOrigin && mOpenLqaRequested;
        mAutoUnlinkSinceMs = time_ms();
        if (mAutoUnlinkDue && !mOpenPeerReportSeen)
        {
            // The call asked for a report and the response carried none. The
            // call still ends itself, and every step of that says the report
            // is missing: an ended LQA call is not evidence of a measurement.
            set_detail("Linked. The peer sent no LQA report.");
        }
    }
    if (now_link.peer_report_revision != mSeenPeerReportRevision)
    {
        // FRESH acceptance by revision, bound to this exchange: a later
        // identical report is a different revision, and presence alone is
        // never one.
        mSeenPeerReportRevision = now_link.peer_report_revision;
        if (now_link.peer_report)
        {
            mOpenPeerReportSeen = true;
            emit_exchange(ExchangeOutcome::peer_report_received, ExchangeEnd::none, previous, now_link, "");
        }
    }
    const bool exchange_ended = state_now == Ale2GLinkState::idle && !link_cleanup_retained(now_link);
    if (!exchange_ended)
    {
        // Retained output can first fail, then report Busy, and later settle
        // successfully. Keep the first hard failure with this exchange,
        // without recording a terminal row before cleanup.
        if (mOpenExchangeFailure.empty() && !now_link.cleanup.is_ok() && !value.is_ok() && value.code != CoreCode::busy)
        {
            const auto text = text_of(value.message);
            static_cast<void>(mOpenExchangeFailure.assign((!text.empty() ? text : link_failed_text).substr(0U, Reason::capacity())));
        }
        return;
    }
    const auto& protocol = now_link.protocol_event;
    const bool aborted = protocol.action == Ale2GLinkAction::aborted;
    if (aborted && protocol.abort_reason == Ale2GLinkAbort::response_timeout && previous == Ale2GLinkState::awaiting_response)
    {
        emit_exchange(ExchangeOutcome::no_response, ExchangeEnd::response_timeout, previous, now_link, "response timeout");
    }
    else if (aborted && protocol.abort_reason == Ale2GLinkAbort::acknowledgment_timeout)
    {
        // A missing final ACK is a FAILURE of an exchange that reached the
        // peer, never a silent no-response.
        emit_exchange(ExchangeOutcome::failed, ExchangeEnd::acknowledgment_timeout, previous, now_link, "acknowledgment timeout");
    }
    else if (!mOpenExchangeFailure.empty() || !value.is_ok())
    {
        // A hard error stays a failure after checked cleanup succeeds.
        const auto text = text_of(value.message);
        const auto detail = !mOpenExchangeFailure.empty() ? mOpenExchangeFailure.view() : (!text.empty() ? text : link_failed_text);
        emit_exchange(ExchangeOutcome::failed, ExchangeEnd::hard_failure, previous, now_link, detail);
    }
    else if (mOpenRetireCause == StopCause::operator_stop)
    {
        emit_exchange(ExchangeOutcome::cancelled, ExchangeEnd::operator_stop, previous, now_link, "stopped by operator");
    }
    else if (mOpenRetireCause == StopCause::host_fault)
    {
        emit_exchange(ExchangeOutcome::failed, ExchangeEnd::station_fault, previous, now_link, "station fault retired the exchange");
    }
    else if (previous == Ale2GLinkState::linked && protocol.action == Ale2GLinkAction::link_ended)
    {
        // The core's inactivity timer ended the link. Nothing was sent, by this
        // station or for it: the peer learns of it from its own timer.
        emit_exchange(ExchangeOutcome::unlinked, ExchangeEnd::inactivity, previous, now_link, link_inactive_text);
    }
    else if (mOpenUnlinkRequested || previous == Ale2GLinkState::linked)
    {
        // Both are an unlinked exchange; the end says who ended the link.
        emit_exchange(ExchangeOutcome::unlinked, mOpenUnlinkRequested ? ExchangeEnd::unlinked : ExchangeEnd::peer_closed, previous, now_link, "local protocol outcome");
    }
    else
    {
        emit_exchange(ExchangeOutcome::cancelled, ExchangeEnd::ended_early, previous, now_link, "exchange ended before completion");
    }
    mOpenExchangeId = 0U;
    mOpenRetireCause.reset();
    mOpenExchangeFailure.clear();
    mOpenUnlinkRequested = false;
}

void Engine::remember_link(CoreStatus value, Ale2GLinkState previous) noexcept
{
    remember(value);
    observe_exchange(previous, value);
    const auto current = mLink.snapshot();
    const bool ended = current.state == Ale2GLinkState::idle && !link_cleanup_retained(current);
    const bool deadline = ended && value.code == CoreCode::timeout && current.protocol_event.action == Ale2GLinkAction::aborted;
    if (deadline && previous == Ale2GLinkState::awaiting_response && current.protocol_event.abort_reason == Ale2GLinkAbort::response_timeout)
    {
        set_detail("No complete ALE response arrived before the link deadline.");
        mResumeAfterExchange = true;
        return;
    }
    if (deadline && previous == Ale2GLinkState::awaiting_ack && current.protocol_event.abort_reason == Ale2GLinkAbort::acknowledgment_timeout)
    {
        set_detail("No ALE acknowledgment arrived before the link deadline.");
        mResumeAfterExchange = true;
        return;
    }
    if (ended && value.is_ok() && previous == Ale2GLinkState::linked && current.protocol_event.action == Ale2GLinkAction::link_ended)
    {
        // The inactivity timer, not a termination, and nothing was sent: the
        // station is left where it was before the link. A scan that was running
        // goes on, after the receive check of pump_idle_scan. A channel the
        // operator held stays held: during a link the scan phase is the one from
        // before it, because Hold and Resume are not available in an exchange.
        // A call made from a stopped scan holds the channel itself, and
        // pump_idle_scan stops that station again.
        set_detail(link_inactive_text);
        mResumeAfterExchange = mScan.snapshot().phase != AleScanPhase::manual_hold;
    }
    else if (ended && value.is_ok() && previous == Ale2GLinkState::linked)
    {
        if (mAutoUnlinking)
        {
            // The call was made on a channel the operator held, and the hold
            // is kept: the station is where the operator left it. A call made
            // from a stopped scan is stopped again by pump_idle_scan.
            set_detail(mOpenPeerReportSeen ? "Link ended after the LQA exchange." : "Link ended. The peer sent no LQA report.");
        }
        else
        {
            set_detail("Link ended.");
            mResumeAfterExchange = true;
        }
    }
    if (ended)
    {
        mAutoUnlinkDue = false;
        mAutoUnlinking = false;
    }
    if (!value.is_ok() && (!current.channel.tx_enabled || !current.cleanup.is_ok()))
    {
        inhibit_transmit();
    }
}

bool Engine::can_recover_capture_gap() const noexcept
{
    const auto scanned = mScan.snapshot();
    const auto active_link = mLink.snapshot();
    const auto tuned = mEnvironment.radio();
    return (scanned.phase == AleScanPhase::scanning || scanned.phase == AleScanPhase::signal_hold) && scanned.confirmed && scanned.capture_tag != 0U && !mEnvironment.receive_fenced() &&
           mEnvironment.capture_source_matches() && tuned.phase == RadioPhase::receive_confirmed && tuned.confirmed_hz == scanned.confirmed->frequency_hz && !tuned.in_flight &&
           !mEnvironment.radio_pending() && active_link.state == Ale2GLinkState::idle && !active_link.pending_transmission && !link_cleanup_retained(active_link) && !mSounding &&
           !mEnvironment.output_active() && !mEnvironment.waiting_rx() && !mResumeAfterExchange;
}

// 50K view: retire everything the station is doing, with checked cleanup.
// Detailed view: the exchange, the transmission, the scan and the radio's scan
// preparation end in that order. A step that is not finished sets the stopping
// flag so step() calls this again until it is. The default retirement cause
// is a host fault; the operator command paths set operator_stop BEFORE calling
// this, so a genuine Stop is never mislabelled and a fault is never "stopped
// by operator".
// 5th-grade view: shut down the desk one thing at a time, and if one thing
// is stuck, come back and finish it.
CommandStatus Engine::retire() noexcept
{
    if (mOpenExchangeId != 0U && !mOpenRetireCause)
    {
        mOpenRetireCause = StopCause::host_fault;
    }
    mDirectCall.reset(); // Before the link is stopped: a call not yet placed is ended here, by this stop.
    mResumeAfterExchange = false;
    mAutoUnlinkDue = false;
    mAutoUnlinking = false;
    inhibit_transmit();
    mTxStopPending = false;
    mTxCleanupRetry = false;
    mTxReadmissionStarted = false;
    mTxResumeScan = false;
    mPreparingScan = false;
    const auto before_stop = mLink.snapshot().state;
    const auto ended = mLink.stop();
    observe_exchange(before_stop, ended);
    const auto stopped = mPlayback.stop_and_drain();
    if (!ended.is_ok() || !stopped.is_ok())
    {
        mStopping = true;
        const auto failure = !stopped.is_ok() ? stopped : ended;
        mPollCleanup = failure.code == CoreCode::busy;
        remember(failure);
        return note_stop(command_status(failure));
    }
    interrupt_sounding();
    const auto scan_stopped = mScan.stop();
    const auto tune_stopped = mEnvironment.retire_tune();
    mStopping = !scan_stopped.is_ok() || !tune_stopped.is_ok();
    mPollCleanup = tune_stopped.code == CoreCode::busy && scan_stopped.is_ok();
    if (mStopping)
    {
        const auto failure = !scan_stopped.is_ok() ? scan_stopped : tune_stopped;
        remember(failure);
        return note_stop(command_status(failure));
    }
    if (mScanRadioOwned)
    {
        const auto retired = mEnvironment.end_scan();
        if (!retired.is_ok())
        {
            mStopping = true;
            mPollCleanup = retired.code == CoreCode::busy;
            remember(retired);
            return note_stop(command_status(retired));
        }
        mScanRadioOwned = false;
    }
    mStopping = false;
    mPollCleanup = false;
    return note_stop(CommandStatus::ok);
}

// Records how the stop stands, so a later step that finishes or fails it is
// told apart from one that is still retrying.
CommandStatus Engine::note_stop(CommandStatus status) noexcept
{
    mStopProgress = status == CommandStatus::ok ? StopProgress::done : (status == CommandStatus::busy ? StopProgress::pending : StopProgress::failed);
    return status;
}

// A sounding that is still going when a stop or a Disable TX ends the
// transmission was cut short; one already finished keeps its result.
void Engine::interrupt_sounding() noexcept
{
    if (mSounding)
    {
        mSoundingResult = SoundingResult::interrupted;
    }
    mSounding.reset();
}

CoreStatus Engine::begin_scan() noexcept
{
    const auto* group = selected_group();
    if (group == nullptr || group->channel_indices.empty())
    {
        return {CoreCode::invalid_configuration, "Select a network with scan channels."};
    }
    std::array<AleScanChannel, max_channels> selected{};
    std::size_t count{};
    const auto channels = mPlan.channels.values();
    for (const auto member : group->channel_indices.values())
    {
        if (member >= channels.size())
        {
            return {CoreCode::invalid_configuration, "The selected network contains an unknown channel."};
        }
        auto& next = selected[count++];
        next.frequency_hz = channels[member].frequency_hz;
        std::ranges::copy(channels[member].id.view(), next.identity.begin());
    }
    const auto configured = mScan.configure(mAddress.view(), std::span{selected}.first(count), std::chrono::milliseconds{group->dwell_ms});
    if (!configured.is_ok())
    {
        return configured;
    }
    // The explicit Scan command, not loading/applying preferences, owns the
    // radio preparation and its eventual checked retirement.
    mScanRadioOwned = true;
    mPreparingScan = true;
    mScanReceiveFenced = false;
    mSourceGaps = mEnvironment.source_gaps();
    return CoreStatus::success();
}

CoreStatus Engine::begin_sounding(Action action, std::uint32_t duration_s) noexcept
{
    const auto word = action == Action::sound_twas ? ::modem::m141::Ale2GWordType::twas : ::modem::m141::Ale2GWordType::tis;
    const auto channel = mLink.snapshot().channel;
    mSounding = AleLinkTransmissionToken{channel.session, channel.channel_generation, mEnvironment.issue_identity()};
    mSoundingResult = SoundingResult::none;
    const auto started = mPlayback.start_sounding(*mSounding, word, mAddress.view(), std::chrono::seconds{duration_s});
    if (!started.is_ok())
    {
        inhibit_transmit();
        const auto cleanup = mPlayback.stop_and_drain();
        if (cleanup.is_ok())
        {
            mSounding.reset();
            mSoundingResult = SoundingResult::failed;
        }
        else
        {
            mStopping = true;
            mPollCleanup = cleanup.code == CoreCode::busy;
            mStopProgress = mPollCleanup ? StopProgress::pending : StopProgress::failed;
            return cleanup;
        }
    }
    return started;
}

Blocker Engine::scan_start_blocker(bool stopped) const noexcept
{
    if (mStopping || mPreparingScan)
    {
        return {Inhibit::cleanup_pending, "Finish ALE cleanup before starting a scan."};
    }
    if (!stopped)
    {
        return {Inhibit::busy, "Stop the current ALE scan before starting a new one."};
    }
    const auto* group = selected_group();
    if (group == nullptr)
    {
        return {Inhibit::no_channel, "Select a network in Settings > ALE channel plan."};
    }
    if (group->channel_indices.empty())
    {
        return {Inhibit::no_channel, "Add a channel to the selected network in Settings > ALE channel plan."};
    }
    if (mAddress.empty())
    {
        return {Inhibit::station_unconfigured, "Set the own address in Settings > ALE station."};
    }
    if (!mEnvironment.live_input_ready())
    {
        return {Inhibit::radio_not_ready, "Enable the ALE receive route on a live 48 kHz mono PCM16 input."};
    }

    return radio_receive_blocker(mEnvironment.radio(), "Retry Radio Stop before starting a scan.");
}

// What the radio lacks for the station to take a channel on it, or none. Scan
// start and a call from a stopped scan both begin by taking a channel.
Blocker Engine::radio_receive_blocker(const RadioView& radio, const char* cleanup_text) const noexcept
{
    if (mPlan.parked_tx_hz && !radio.split_scan)
    {
        return {Inhibit::radio_not_ready, "The connected Radio provider does not support this ALE VFO parking policy."};
    }
    switch (radio.phase)
    {
    case RadioPhase::no_provider:
        return {Inhibit::radio_not_ready, "The Radio provider is unavailable."};
    case RadioPhase::disconnected:
        return {Inhibit::radio_not_ready, "Connect the radio on the Radio tab."};
    case RadioPhase::connecting:
        return {Inhibit::radio_not_ready, "Wait for Radio to connect and confirm receive."};
    case RadioPhase::receive_confirmed:
        return idle() && !radio.in_flight ? Blocker{} : Blocker{Inhibit::busy, "Wait for the current ALE or Radio operation."};
    case RadioPhase::preparing_transmit:
    case RadioPhase::transmit_confirmed:
        return {Inhibit::busy, "Wait for Radio to return to receive."};
    case RadioPhase::unknown:
        return {Inhibit::radio_not_ready, "Radio has not confirmed receive. Check the Radio tab."};
    case RadioPhase::stopping:
        return {Inhibit::radio_not_ready, "Wait for Radio to disconnect."};
    case RadioPhase::cleanup_pending:
        return {Inhibit::cleanup_pending, cleanup_text};
    }
    return {Inhibit::radio_not_ready, "Radio receive is unavailable."};
}

// Whether the station may transmit on a frequency it takes for a call from a
// stopped scan. The frequency need not be in the plan. What the plan does say
// is kept: a selected network with TX off allows nothing, and a frequency the
// plan names with TX off stays off, in whichever network it is listed.
bool Engine::direct_tx_permitted(std::uint64_t frequency_hz) const noexcept
{
    const auto* group = selected_group();
    if (group != nullptr && !group->tx_allowed)
    {
        return false;
    }
    return std::ranges::none_of(mPlan.channels.values(), [frequency_hz](const Channel& channel) { return channel.frequency_hz == frequency_hz && !channel.tx_allowed; });
}

// The frequency taken for a call from a stopped scan is the one the scan holds
// and the radio still confirms, with a capture admitted on it.
bool Engine::direct_channel_confirmed() const noexcept
{
    const auto active = mScan.snapshot();
    const auto frequency = mEnvironment.radio().confirmed_hz;
    return mDirectCall && frequency && active.confirmed && active.capture_tag != 0U && active.confirmed->frequency_hz == *frequency && *frequency == mDirectCall->frequency_hz;
}

// Why a call cannot be placed from a stopped scan, or none. The checks run in
// the order an operator would put them right: cleanup, permission, the station's
// own address, the receive route, the radio, a confirmed frequency, what the plan
// says of that frequency, the output. The transmit fault mark a stop leaves is
// not read here: a stopped station has no channel, and the mark clears when the
// call's own channel is admitted.
Blocker Engine::direct_call_blocker() const noexcept
{
    if (mDirectCall)
    {
        return {Inhibit::busy, "Wait for the call that is being placed."};
    }
    if (mStopping || mPreparingScan || mTxStopPending)
    {
        return {Inhibit::cleanup_pending, "Finish ALE cleanup before calling."};
    }
    if (!mArmed)
    {
        return {Inhibit::permission_off, "Enable TX to call on the radio's frequency."};
    }
    if (mAddress.empty())
    {
        return {Inhibit::station_unconfigured, "Set the own address in Settings > ALE station."};
    }
    if (!mEnvironment.live_input_ready())
    {
        return {Inhibit::radio_not_ready, "Enable the ALE receive route on a live 48 kHz mono PCM16 input."};
    }
    const auto radio = mEnvironment.radio();
    if (const auto blocked = radio_receive_blocker(radio, "Retry Radio Stop before calling."); blocked.reason != nullptr)
    {
        return blocked;
    }
    if (!radio.confirmed_hz || *radio.confirmed_hz == 0U)
    {
        return {Inhibit::no_channel, "The radio has not confirmed a frequency. Tune the radio, or hold a scan channel."};
    }
    if (!direct_tx_permitted(*radio.confirmed_hz))
    {
        const auto* group = selected_group();
        return {group != nullptr && !group->tx_allowed ? Inhibit::group_denied : Inhibit::channel_denied, "The ALE channel plan does not allow TX on the radio's frequency."};
    }
    if (!mEnvironment.output_ready())
    {
        return {Inhibit::output_not_ready, "The modem audio output is not ready."};
    }
    return {};
}

// Why the station may not transmit on the channel it is on, or none. The
// checks run in the order an operator would put them right: permission first,
// then cleanup and faults, then the channel and its devices.
Inhibit Engine::channel_inhibit(const AleLinkSnapshot& linked) const noexcept
{
    if (!mArmed)
    {
        return Inhibit::permission_off;
    }
    if (mStopping || mTxStopPending)
    {
        return Inhibit::cleanup_pending;
    }
    if (mTxInhibited)
    {
        return Inhibit::runtime_fault;
    }
    const auto& channel = linked.channel;
    if (!channel.live)
    {
        return Inhibit::no_channel;
    }
    if (!channel.channel_tx_permitted)
    {
        const auto* group = selected_group();
        return group != nullptr && !group->tx_allowed ? Inhibit::group_denied : Inhibit::channel_denied;
    }
    if (!channel.radio_ready)
    {
        return Inhibit::radio_not_ready;
    }
    return channel.output_ready ? Inhibit::none : Inhibit::output_not_ready;
}

// Why a new exchange (a call or a sounding) cannot start now, or none. It
// needs a held channel on which TX is allowed and no exchange under way.
Inhibit Engine::call_inhibit(const AleLinkSnapshot& linked, bool held, bool no_exchange) const noexcept
{
    if (const auto inhibit = channel_inhibit(linked); inhibit != Inhibit::none)
    {
        return inhibit;
    }
    return held && linked.channel.tx_enabled && no_exchange ? Inhibit::none : Inhibit::busy;
}

// Why a message or an unlink cannot go out on the established link, or none.
// A message also needs the channel's TX conditions; an unlink needs only
// permission and a station that is not retiring.
Inhibit Engine::linked_inhibit(const AleLinkSnapshot& linked, bool not_transmitting, bool needs_channel) const noexcept
{
    const bool established = linked.state == Ale2GLinkState::linked && (!needs_channel || linked.peer.front() != '\0');
    if (!established || !not_transmitting)
    {
        return Inhibit::busy;
    }
    if (needs_channel)
    {
        if (const auto inhibit = channel_inhibit(linked); inhibit != Inhibit::none)
        {
            return inhibit;
        }
        return linked.cleanup.is_ok() ? Inhibit::none : Inhibit::cleanup_pending;
    }
    if (!mArmed)
    {
        return Inhibit::permission_off;
    }
    if (mStopping)
    {
        return Inhibit::cleanup_pending;
    }
    return mTxInhibited ? Inhibit::runtime_fault : Inhibit::none;
}

EngineView Engine::view() const noexcept
{
    const auto scanned = mScan.snapshot();
    const auto linked = mLink.snapshot();
    const auto radio = mEnvironment.radio();
    EngineView out{};
    out.command_scope = mScope;
    out.current_channel = channel_index();
    out.confirmed_hz = radio.confirmed_hz;
    out.scan = static_cast<ScanPhase>(scanned.phase);
    out.link = (mStopping || mTxStopPending) ? LinkPhase::retiring : link_phase(linked.state);
    out.message = message_phase(linked.linked_message);
    out.transmit_armed = mArmed;
    out.transmit_cleanup_pending = mTxStopPending;
    out.transmit_cleanup = !mTxStopPending ? CleanupState::none : (mTxCleanupRetry ? CleanupState::retrying : CleanupState::failed);
    out.stop = mStopProgress;
    out.sounding_result = mSoundingResult;
    out.receive_pending = mEnvironment.waiting_rx();
    out.sounding = mSounding.has_value();
    out.exchange_id = mOpenExchangeId;
    out.peer = address_of(linked.peer);
    if (linked.peer_report)
    {
        out.peer_lqa = peer_quality(*linked.peer_report);
    }
    if (mPreparingScan)
    {
        static_cast<void>(out.detail.assign("Preparing ALE VFO parking..."));
    }
    else if (radio.phase == RadioPhase::preparing_transmit)
    {
        static_cast<void>(out.detail.assign("Preparing transmit; waiting for Radio readiness."));
    }
    else
    {
        out.detail = mDetail;
    }
    const bool stopped = scanned.phase == AleScanPhase::stopped;
    const bool held = scanned.phase == AleScanPhase::manual_hold;
    const bool scanning = scanned.phase == AleScanPhase::scanning || scanned.phase == AleScanPhase::signal_hold;
    const bool not_transmitting = !mSounding && !linked.pending_transmission && !mEnvironment.waiting_rx() && !mPreparingScan && !mTxStopPending;
    // A call from a stopped scan is an exchange from the Call command until the station has stopped again.
    const bool no_exchange = linked.state == Ale2GLinkState::idle && not_transmitting && !mResumeAfterExchange && !mScan.recovering_capture() && !mDirectCall;
    const auto choose = [&out](Action action, Inhibit inhibit, const char* reason)
    { out.actions[static_cast<std::size_t>(action)] = {inhibit == Inhibit::none, inhibit, false, inhibit == Inhibit::none ? "" : reason}; };
    const auto redundant = [&out](Action action, bool changes_something, const char* reason)
    { out.actions[static_cast<std::size_t>(action)] = {changes_something, Inhibit::none, !changes_something, changes_something ? "" : reason}; };
    const auto busy_unless = [&choose](Action action, bool ready, const char* reason) { choose(action, ready ? Inhibit::none : Inhibit::busy, reason); };

    busy_unless(Action::configure_channels, idle(), "Stop the scan and exchange before changing the channel plan.");
    const auto scan_blocker = scan_start_blocker(stopped);
    choose(Action::scan_start, scan_blocker.reason == nullptr ? Inhibit::none : scan_blocker.inhibit, scan_blocker.reason);
    busy_unless(Action::scan_hold, scanning && no_exchange && !mStopping, "Wait for a settled listening channel.");
    busy_unless(Action::scan_resume, held && no_exchange && !mStopping, "Hold a channel or finish the current exchange.");
    redundant(Action::scan_stop, !stopped || mStopping || mScanRadioOwned || mPreparingScan, "No scan is active.");
    redundant(Action::arm_transmit, !mArmed, "TX is already enabled.");
    redundant(Action::disarm_transmit, mArmed || mTxStopPending, "TX is already disabled.");
    const auto* group = selected_group();
    const bool sound_allowed = group != nullptr && group->sounding_allowed;
    const auto* sound_reason = sound_allowed ? "Enable TX on a held eligible channel." : "Enable sounding for the selected network in Settings > ALE channel plan.";
    const auto start_inhibit = call_inhibit(linked, held, no_exchange);
    const auto sound_inhibit = sound_allowed ? start_inhibit : Inhibit::group_denied;
    choose(Action::sound_twas, sound_inhibit, sound_reason);
    choose(Action::sound_tis, sound_inhibit, sound_reason);
    // On a stopped scan a call takes the radio's frequency itself; anywhere else it needs a held channel.
    const auto call_blocker = stopped ? direct_call_blocker() : Blocker{start_inhibit, "Enable TX on a held eligible channel."};
    const auto call_inhibit_now = call_blocker.reason == nullptr ? Inhibit::none : call_blocker.inhibit;
    choose(Action::call, call_inhibit_now, call_blocker.reason);
    choose(Action::unlink, linked_inhibit(linked, not_transmitting, false), "Wait for a complete link.");
    choose(Action::call_with_message, call_inhibit_now, call_blocker.reason);
    choose(Action::send_message, linked_inhibit(linked, not_transmitting, true), "Wait for a linked peer, enabled TX, and ready Radio and Audio output.");
    return out;
}

void Engine::set_transmit_permission(bool enabled) noexcept
{
    mArmed = enabled;
    mPlan.tx_preference = enabled;
    if (!enabled)
    {
        static_cast<void>(mLink.set_answer_enabled(false));
        if (mDirectCall && !mDirectCall->started)
        {
            // A call from a stopped scan that is not yet placed ends here, at the
            // revocation, and not on a later turn: a permission given back before
            // that turn must not find the call still waiting.
            mOpenRetireCause = mOpenRetireCause.value_or(StopCause::operator_stop);
            const auto stopped = retire();
            if (stopped == CommandStatus::ok || stopped == CommandStatus::busy)
            {
                set_detail("TX was disabled; the call was not made.");
            }
        }
        const auto exchange = mLink.snapshot();
        const bool active_tx =
            mSounding || exchange.pending_transmission || exchange.state != Ale2GLinkState::idle || mEnvironment.output_active() || mEnvironment.waiting_rx() || link_cleanup_retained(exchange);
        if (active_tx || mTxStopPending)
        {
            if (mOpenExchangeId != 0U)
            {
                // A later Disable cannot relabel an earlier host fault.
                mOpenRetireCause = mOpenRetireCause.value_or(StopCause::operator_stop);
            }
            if (!mTxStopPending)
            {
                const auto scan = mScan.snapshot().phase;
                mTxResumeScan = exchange.state != Ale2GLinkState::idle || scan == AleScanPhase::scanning || scan == AleScanPhase::signal_hold;
                inhibit_transmit();
            }
            mTxStopPending = true;
            mTxCleanupRetry = true;
        }
    }
    synchronize_link();
}

void Engine::set_answer_preference(bool enabled) noexcept
{
    mAnswerPreference = enabled;
    mPlan.auto_answer = enabled;

    if (!enabled)
    {
        // Only future automatic answers stop. Nothing else moves: the arm, the
        // channel and any established or in-progress exchange stay
        // exactly as they were.
        static_cast<void>(mLink.set_answer_enabled(false));
        return;
    }

    // Turning the preference ON re-applies the EXISTING gate, because the
    // channel-change hook will not re-run while nothing else changed. The same
    // five conditions as the gate; when they do not hold, nothing is enabled
    // and nothing is armed by this call.
    const auto channel = mLink.snapshot().channel;
    if (mArmed && !mTxInhibited && !mTxStopPending && channel.live && channel.tx_enabled && channel.channel_tx_permitted && channel.radio_ready && channel.output_ready)
    {
        remember(mLink.set_answer_enabled(true));
    }
}

void Engine::set_identity(std::string_view own_address) noexcept
{
    if (mAddress.view() == own_address || !idle())
    {
        return;
    }
    const auto configured = mLink.configure(own_address, link_timing(mPlan));
    if (configured.is_ok())
    {
        static_cast<void>(mAddress.assign(own_address));
        mPlan.own = mAddress;
        mScope = mEnvironment.issue_identity();
    }
    else
    {
        remember(configured);
    }
}

// A record that differs from the active one only in the scalar values the station
// reads when it acts (the TX and answer preferences and the two durations) can be
// applied while the station is busy; the plan, the address and the link inactivity
// timeout cannot. The timeout is given to the link when it is configured, which
// needs an idle station, so a link that is up keeps the timeout it started with.
bool Engine::scalar_change_only(const Settings& settings) const noexcept
{
    auto probe = at_current_schema(settings);
    probe.tx_preference = mPlan.tx_preference;
    probe.auto_answer = mPlan.auto_answer;
    probe.sounding_seconds = mPlan.sounding_seconds;
    probe.call_scan_seconds = mPlan.call_scan_seconds;
    return probe == mPlan;
}

CommandResult Engine::apply(const Settings& settings) noexcept
{
    CommandResult result{};
    if (!idle() && scalar_change_only(settings))
    {
        // The record is judged first, so a busy station is never given a value the
        // validator would reject.
        const auto scalar_check = validate(settings);
        if (!scalar_check.ok())
        {
            result.status = CommandStatus::invalid;
            static_cast<void>(result.detail.assign(text_of(scalar_check.reason).substr(0U, Reason::capacity())));
            return result;
        }
        // The same effects the scalar setters have always had on a busy station.
        mPlan.sounding_seconds = settings.sounding_seconds;
        mPlan.call_scan_seconds = settings.call_scan_seconds;
        if (settings.tx_preference != mArmed)
        {
            set_transmit_permission(settings.tx_preference);
        }
        if (settings.auto_answer != mAnswerPreference)
        {
            set_answer_preference(settings.auto_answer);
        }
        result.status = CommandStatus::ok;
        return result;
    }
    if (!idle())
    {
        result.status = CommandStatus::busy;
        static_cast<void>(result.detail.assign(settings.link_timeout_seconds != mPlan.link_timeout_seconds ? "Stop the scan and exchange before changing the link timeout."
                                                                                                           : "Stop the scan and exchange before changing the channel plan."));
        return result;
    }
    const auto check = validate(settings);
    if (!check.ok())
    {
        result.status = CommandStatus::invalid;
        static_cast<void>(result.detail.assign(text_of(check.reason).substr(0U, Reason::capacity())));
        return result;
    }
    // Complete the only fallible activation before publishing the record. The
    // link validates its idle state and address before changing either; the
    // remaining bounded value copies cannot fail and run on the same owner.
    const auto configured = mLink.configure(settings.own.view(), link_timing(settings));
    if (!configured.is_ok())
    {
        result.status = command_status(configured);
        if (configured.message != nullptr)
        {
            static_cast<void>(result.detail.assign(std::string_view{configured.message}.substr(0U, Reason::capacity())));
        }
        return result;
    }
    mPlan = at_current_schema(settings); // validated above
    mAddress = settings.own;
    mArmed = settings.tx_preference;
    mAnswerPreference = settings.auto_answer;
    mScope = mEnvironment.issue_identity();
    result.status = CommandStatus::ok;
    return result;
}

// The admitted ATTEMPT gets its identity before any output can start, so
// an immediate preparation or playback failure is a visible failed
// exchange, never a silent nothing - and only a call that actually played
// and unkeyed will ever claim request_sent.
void Engine::open_call_exchange(Action action, std::string_view peer, bool request_lqa) noexcept
{
    mOpenExchangeId = mNextExchangeId++;
    static_cast<void>(mPendingCallPeer.assign(peer));
    mOpenLocalOrigin = true;
    mOpenLqaRequested = action == Action::call && request_lqa;
    mOpenPeerReportSeen = false;
    mOpenRetireCause.reset();
    mOpenExchangeFailure.clear();
    mOpenUnlinkRequested = false;
    mAutoUnlinkDue = false;
    mAutoUnlinking = false;
}

CoreStatus Engine::place_call(Action action, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t call_scan_duration_s) noexcept
{
    auto executed = mPlayback.configure_call_scan_time(call_scan_duration_s);
    if (executed.is_ok())
    {
        executed = action == Action::call ? mLink.call(peer, request_lqa, time_ms()) : mLink.call_with_message(peer, message, time_ms());
    }
    return executed;
}

CoreStatus Engine::begin_call(Action action, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t call_scan_duration_s) noexcept
{
    open_call_exchange(action, peer, request_lqa);
    return place_call(action, peer, request_lqa, message, call_scan_duration_s);
}

// 50K view: a Call on a stopped scan. The station takes the frequency the
// radio has confirmed and calls on it.
// Detailed view: the scan is configured with that one frequency as its only
// channel and started the way Scan starts it (the receive fence, the radio's
// scan preparation, the tune, the settle, the capture admission). step() then
// holds the channel and places the call (pump_direct_call), and stops the
// station again when the exchange is over (pump_idle_scan). The exchange has
// its identity from here on, so a host can bind the command to it and a
// failure before anything is keyed is still a recorded failed exchange. The
// channel carries the plan's identity when the plan names the frequency, so a
// planned channel is shown as itself.
// 5th-grade view: the desk is closed, and someone asks for one phone call. The
// person opens the desk on the line that is already plugged in, makes the call
// and closes the desk again.
CoreStatus Engine::begin_direct_call(Action action, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t call_scan_duration_s) noexcept
{
    const auto frequency = mEnvironment.radio().confirmed_hz;
    if (!frequency || *frequency == 0U)
    {
        return {CoreCode::unavailable, "The radio has not confirmed a frequency."};
    }
    if (!mDirectMessage.assign(message))
    {
        return {CoreCode::invalid_argument, "The message is too long."};
    }
    AleScanChannel channel{};
    channel.frequency_hz = *frequency;
    std::string_view identity{"radio-frequency"};
    const auto* group = selected_group();
    const auto channels = mPlan.channels.values();
    for (std::size_t index = 0U; index < channels.size(); ++index)
    {
        if (channels[index].frequency_hz != *frequency)
        {
            continue;
        }
        const bool member = group != nullptr && std::ranges::find(group->channel_indices.values(), index) != group->channel_indices.values().end();
        if (member || identity == "radio-frequency")
        {
            identity = channels[index].id.view(); // A member of the selected network is preferred: the screen shows it as the current channel.
        }
        if (member)
        {
            break;
        }
    }
    std::ranges::copy(identity.substr(0U, channel.identity.size() - 1U), channel.identity.begin());
    const auto configured = mScan.configure(mAddress.view(), std::span{&channel, 1U}, AleScanCoordinator::maximum_dwell);
    if (!configured.is_ok())
    {
        return configured;
    }
    open_call_exchange(action, peer, request_lqa);
    mDirectCall = DirectCall{.action = action, .request_lqa = request_lqa, .call_scan_s = call_scan_duration_s, .frequency_hz = *frequency, .asked_ms = time_ms(), .started = false};
    mScanRadioOwned = true;
    mPreparingScan = true;
    mScanReceiveFenced = false;
    mSourceGaps = mEnvironment.source_gaps();
    return CoreStatus::success();
}

CommandResult Engine::perform(Action action, std::uint64_t scope, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t sounding_duration_s,
                              std::uint32_t call_scan_duration_s) noexcept
{
    CommandResult out{};
    const auto refuse = [&out](CommandStatus status, std::string_view text)
    {
        out.status = status;
        static_cast<void>(out.detail.assign(text.substr(0U, Reason::capacity())));
        return out;
    };
    if (scope != 0U && scope != mScope)
    {
        return refuse(CommandStatus::stale, "The station context changed. Review the current channel and retry.");
    }
    const auto current = view();
    const auto index = static_cast<std::size_t>(action);
    if (index >= current.actions.size() || !current.actions[index].available)
    {
        return refuse(CommandStatus::unavailable, index < current.actions.size() ? text_of(current.actions[index].reason) : "Invalid station action.");
    }
    CoreStatus executed{};
    bool direct{};
    const auto previous_link = mLink.snapshot().state;
    switch (action)
    {
    case Action::scan_start:
        executed = begin_scan();
        break;
    case Action::scan_hold:
        executed = mScan.hold();
        break;
    case Action::scan_resume:
        executed = mScan.resume();
        break;
    case Action::scan_stop:
        if (mOpenExchangeId != 0U)
        {
            mOpenRetireCause = mOpenRetireCause.value_or(StopCause::operator_stop);
        }
        executed = core_status(retire(), "Station cleanup remains pending");
        break;
    case Action::sound_twas:
    case Action::sound_tis:
        executed = begin_sounding(action, sounding_duration_s);
        break;
    case Action::call:
    case Action::call_with_message:
        direct = mScan.snapshot().phase == AleScanPhase::stopped;
        executed = direct ? begin_direct_call(action, peer, request_lqa, message, call_scan_duration_s) : begin_call(action, peer, request_lqa, message, call_scan_duration_s);
        break;
    case Action::unlink:
        mOpenUnlinkRequested = true; // Preserve the actual retirement cause.
        mAutoUnlinkDue = false;      // The operator's Unlink is the termination.
        executed = mLink.terminate();
        break;
    case Action::send_message:
        executed = mLink.send_linked_message(peer, message);
        if (executed.is_ok())
        {
            mAutoUnlinkDue = false; // The operator is using the link: it stays up until Unlink.
        }
        break;
    default:
        return refuse(CommandStatus::invalid, "Invalid station action.");
    }
    if (!direct && (action == Action::call || action == Action::call_with_message || action == Action::unlink || action == Action::send_message))
    {
        remember_link(executed, previous_link); // A call from a stopped scan reaches the link later, in step().
    }
    out.status = command_status(executed);
    mScope = mEnvironment.issue_identity();
    const auto text = out.status == CommandStatus::ok ? std::string_view{direct ? "Taking the radio's frequency for the call." : ""} : text_of(executed.message);
    set_detail(text);
    if (out.status != CommandStatus::ok)
    {
        static_cast<void>(out.detail.assign(text.substr(0U, Reason::capacity())));
    }
    return out;
}

CommandStatus Engine::stop(StopCause cause) noexcept
{
    // The initiator supplies the cause; a cleanup retry keeps the original.
    if (mOpenExchangeId != 0U && !mOpenRetireCause)
    {
        mOpenRetireCause = cause;
    }
    return retire();
}

// The two cleanup retries that come before anything else in a step: a stop
// that is still finishing, and a transmit stop that is still finishing.
// Returns true when the step must end here.
bool Engine::pump_cleanup() noexcept
{
    if (mStopping)
    {
        if (mPollCleanup)
        {
            static_cast<void>(retire());
        }
        return true;
    }
    if (mTxStopPending)
    {
        if (mTxCleanupRetry)
        {
            static_cast<void>(finish_transmit_stop());
        }
        return mTxStopPending;
    }
    return false;
}

// The radio's scan preparation after Scan was pressed: fence receive, park the
// second VFO, then start the scan. Returns true when the step must end here.
bool Engine::pump_scan_preparation() noexcept
{
    if (!mPreparingScan)
    {
        return false;
    }
    if (!mScanReceiveFenced)
    {
        const auto fenced = mEnvironment.suspend_samples();
        if (fenced.code == CoreCode::busy)
        {
            return true;
        }
        if (!fenced.is_ok())
        {
            remember(fenced);
            static_cast<void>(retire());
            return true;
        }
        mScanReceiveFenced = true;
    }
    const auto prepared = mEnvironment.prepare_scan(mPlan.parked_tx_hz);
    if (prepared.code == CoreCode::busy)
    {
        return true;
    }
    mPreparingScan = false;
    if (!prepared.is_ok())
    {
        remember(prepared);
        static_cast<void>(retire());
        return true;
    }
    const auto started = mScan.start(AleSourceKind::live);
    mSourceGaps = mEnvironment.source_gaps();
    mEnvironment.mark_capture_source();
    if (!started.is_ok())
    {
        remember(started);
        static_cast<void>(retire());
    }
    return true;
}

// A discontinuity in the capture source either recovers the scan or stops
// the station. Returns true when the step must end here.
bool Engine::pump_capture_health() noexcept
{
    const auto capture = mEnvironment.capture_health();
    const auto gaps = mEnvironment.source_gaps();
    if (gaps == mSourceGaps && capture.is_ok())
    {
        return false;
    }
    if (capture.is_ok() && can_recover_capture_gap())
    {
        mSourceGaps = gaps;
        const auto recovering = mScan.recover_capture();
        if (recovering.is_ok())
        {
            set_detail("Recovering ALE scan after an input discontinuity.");
            return true;
        }
        remember(recovering);
    }
    else
    {
        set_detail("ALE stopped at an input discontinuity");
    }
    static_cast<void>(retire());
    return true;
}

// Takes the decoded frames the route has ready, at most eight, and gives each
// to the link. Returns true when the step must end here.
bool Engine::pump_frames() noexcept
{
    for (std::size_t i = 0U; i < 8U && !mResumeAfterExchange && !mScan.recovering_capture(); ++i)
    {
        ProtocolFrame frame{};
        const auto polled = mEnvironment.poll_frame(frame);
        if (polled == FramePoll::empty)
        {
            break;
        }
        if (polled == FramePoll::stale)
        {
            continue;
        }
        if (polled != FramePoll::frame)
        {
            set_detail("ALE control frames were lost; station stopped");
            static_cast<void>(retire());
            return true;
        }
        if (mSounding || (mDirectCall && !mDirectCall->started))
        {
            continue; // The station's own transmission, or its own call about to be placed, comes first.
        }
        const auto exchange = mLink.snapshot();
        // A receiver can miss one leading address repetition and still read
        // both full identities. Only the expected reply on this confirmed
        // route can use that observation to complete an existing exchange.
        if (frame.frame.acquired_mid_chain && !recovered_ale_reply_matches(frame.frame, mAddress.view(), exchange.peer.data(), exchange.state))
        {
            continue;
        }
        const auto channel = exchange.channel;
        const auto local = protocol_receive_report(frame.local_quality);
        remember_link(mLink.on_frame(frame.frame, channel.session, channel.channel_generation, time_ms(), local), exchange.state);
    }
    return false;
}

// 50K view: a directed LQA call ends its own link.
// Detailed view: the call is made to exchange the measurements, not to hold a
// link, so the station that made it (and only that station) sends the ordinary
// termination once the exchange is complete. It waits one frame gap after its
// acknowledgment, the silence a receiver needs to close one frame before it
// takes the next, so the peer reads the acknowledgment and the termination as
// two frames. Then it needs what any transmission needs: TX enabled, the
// channel, the radio and the output ready, nothing else on the air. It waits
// for those at most wait_ms after the gap. Past that bound nothing is keyed,
// not even on a turn that finds everything ready: the bound is checked first.
// It is tried once. When it cannot go out inside the bound, the station stays
// linked, like any link, and says so; Unlink still works. An ordinary call, a
// call with a message and an answered call never come here.
// 5th-grade view: you asked "how well do you hear me?", got the answer, said
// thanks, waited a breath, and hung up yourself.
void Engine::pump_auto_unlink() noexcept
{
    if (!mAutoUnlinkDue)
    {
        return;
    }
    const auto linked = mLink.snapshot();
    if (linked.state != Ale2GLinkState::linked)
    {
        mAutoUnlinkDue = false; // The peer, or a local stop, ended it first.
        return;
    }
    constexpr std::uint32_t gap_ms = ::modem::m141::ale_frame_gap_words * ::modem::m141::ale_redundant_word_ms;
    constexpr std::uint32_t wait_ms = 5'000U;
    const std::uint32_t waited_ms = time_ms() - mAutoUnlinkSinceMs; // The difference is right across a wrap of the 32-bit clock.
    if (waited_ms < gap_ms)
    {
        return;
    }
    if (waited_ms > gap_ms + wait_ms)
    {
        // The bound, before readiness: a turn later than it keys nothing.
        mAutoUnlinkDue = false;
        set_detail("Linked. The LQA link could not be ended automatically; use Unlink.");
        return;
    }
    const bool not_transmitting = !mSounding && !linked.pending_transmission && !mEnvironment.waiting_rx() && !mPreparingScan && !mTxStopPending;
    const bool ready = linked_inhibit(linked, not_transmitting, true) == Inhibit::none && linked.channel.tx_enabled;
    if (!ready)
    {
        return; // Something else is on the air, or the path is not ready yet: wait, inside the bound.
    }
    mAutoUnlinkDue = false;
    mAutoUnlinking = true;
    mOpenUnlinkRequested = true; // This station ends the link, as an operator's Unlink does.
    set_detail(mOpenPeerReportSeen ? "LQA exchange complete; ending the link." : "No LQA report from the peer; ending the link.");
    const auto terminated = mLink.terminate();
    remember_link(terminated, linked.state);
    if (!terminated.is_ok() && mLink.snapshot().state == Ale2GLinkState::linked)
    {
        mAutoUnlinking = false;
        mOpenUnlinkRequested = false;
        set_detail("Linked. The LQA link could not be ended automatically; use Unlink.");
    }
}

// The link's own timers, then the scan: once no exchange or transmission is
// running the held channel is released and the scan moves on.
void Engine::pump_idle_scan() noexcept
{
    const auto previous = mLink.snapshot().state;
    remember_link(mLink.tick(time_ms()), previous);
    pump_auto_unlink();
    const auto link = mLink.snapshot();
    if (mSounding || mEnvironment.waiting_rx() || link.state != Ale2GLinkState::idle || link.pending_transmission)
    {
        return;
    }
    if (mDirectCall && mDirectCall->started)
    {
        // The call came from a stopped scan and its exchange is over, however it
        // ended: the station stops again. The sentence that says how it ended stays.
        if (mOpenExchangeId == 0U)
        {
            static_cast<void>(retire());
        }
        return;
    }
    if (mResumeAfterExchange)
    {
        // A completed transmit already drained and unkeyed. Wait for fresh RX
        // admission before releasing the former exchange's channel hold.
        if (mEnvironment.receive_fenced() || mEnvironment.radio().phase != RadioPhase::receive_confirmed)
        {
            set_detail("ALE could not confirm receive before resuming scan.");
            static_cast<void>(retire());
            return;
        }
        mResumeAfterExchange = false;
        if (mScan.snapshot().phase == AleScanPhase::manual_hold)
        {
            const auto resumed = mScan.resume();
            remember(resumed);
            if (!resumed.is_ok())
            {
                return;
            }
        }
        append_detail(" Scanning resumed.");
    }
    const bool recovering = mScan.recovering_capture();
    const auto scanned = mScan.tick();
    remember(scanned);
    if (recovering)
    {
        if (!scanned.is_ok())
        {
            static_cast<void>(retire());
        }
        else if (!mScan.recovering_capture())
        {
            set_detail("Scanning resumed after an input discontinuity.");
        }
    }
}

// A call from a stopped scan that cannot be placed is a failed exchange, and the
// station stops again. retire() ends the exchange with this sentence.
void Engine::fail_direct_call(const char* text) noexcept
{
    static_cast<void>(mOpenExchangeFailure.assign(std::string_view{text}.substr(0U, Reason::capacity())));
    const auto stopped = retire();
    if (stopped == CommandStatus::ok || stopped == CommandStatus::busy)
    {
        set_detail(text);
    }
}

// The bound on a call from a stopped scan that is not yet placed. It is read
// before the scan preparation, which ends the turn for as long as the receive
// route or the radio reports it busy, and before the call can be placed: a
// radio that never finishes preparing is inside the bound, and a station that
// is first ready after the bound does not key. A TX permission taken back ends
// the call where it is taken back, in set_transmit_permission(). Returns true
// when the step must end here.
bool Engine::expire_direct_call() noexcept
{
    // The radio's scan preparation, a tune, a settle and a capture admission
    // take well under a second on the radios in use; this is generous.
    constexpr std::uint32_t start_limit_ms = 10'000U;
    if (!mDirectCall || mDirectCall->started)
    {
        return false;
    }
    if (time_ms() - mDirectCall->asked_ms > start_limit_ms)
    {
        fail_direct_call("The call was not made: the channel, the radio or the audio output did not become ready.");
        return true;
    }
    return false;
}

// The steps between a Call on a stopped scan and the call itself: hold the
// frequency as soon as it has settled and a capture is admitted on it, then give
// the link the call on the first turn the channel, the radio and the output are
// ready. expire_direct_call() bounds the wait. Returns true when the step must
// end here.
bool Engine::pump_direct_call() noexcept
{
    if (!mDirectCall || mDirectCall->started)
    {
        return false;
    }
    const auto phase = mScan.snapshot().phase;
    if (phase == AleScanPhase::faulted || phase == AleScanPhase::stopped)
    {
        fail_direct_call("The radio's frequency could not be taken for the call.");
        return true;
    }
    if (phase == AleScanPhase::scanning || phase == AleScanPhase::signal_hold)
    {
        const auto held = mScan.hold();
        if (!held.is_ok())
        {
            fail_direct_call("The radio's frequency could not be held for the call.");
            return true;
        }
        synchronize_link();
    }
    if (mScan.snapshot().phase == AleScanPhase::manual_hold)
    {
        const auto linked = mLink.snapshot();
        if (channel_inhibit(linked) == Inhibit::none && linked.channel.tx_enabled && linked.state == Ale2GLinkState::idle && !linked.pending_transmission)
        {
            auto& direct = *mDirectCall;
            direct.started = true;
            remember_link(place_call(direct.action, mPendingCallPeer.view(), direct.request_lqa, mDirectMessage.view(), direct.call_scan_s), Ale2GLinkState::idle);
            mScope = mEnvironment.issue_identity();
            return false;
        }
    }
    return false;
}

// 50K view: one turn of the station. The host calls this repeatedly.
// Detailed view: a turn does the cleanup that is still owed, the bound on a
// call from a stopped scan, the scan preparation, the capture health check, the playback and receive service,
// the decoded frames and then the link and scan timers, in that order. Any
// part may end the turn early; the next turn picks up from the saved state.
// 5th-grade view: each turn the person at the desk does the most urgent
// thing and then looks at the clock again.
void Engine::step() noexcept
{
    if (pump_cleanup() || expire_direct_call() || pump_scan_preparation())
    {
        return;
    }
    if (mScan.snapshot().phase == AleScanPhase::stopped)
    {
        return;
    }
    if (pump_capture_health())
    {
        return;
    }
    mEnvironment.service_playback();
    if (const auto completed = mPlayback.poll_completion(); completed)
    {
        if (mSounding && *mSounding == completed->token)
        {
            mSounding.reset();
            mSoundingResult = completed->outcome.is_ok() ? SoundingResult::played : SoundingResult::failed;
            if (!completed->outcome.is_ok())
            {
                inhibit_transmit();
            }
            remember(completed->outcome);
        }
        else
        {
            const auto previous = mLink.snapshot().state;
            remember_link(mLink.on_transmit_complete(completed->token, completed->outcome, time_ms()), previous);
        }
    }
    const auto receive = mEnvironment.service_receive();
    if (!receive.is_ok() && receive.code != CoreCode::busy)
    {
        remember(receive);
        static_cast<void>(retire());
        return;
    }
    synchronize_link();
    if (pump_direct_call() || pump_frames())
    {
        return;
    }
    pump_idle_scan();
}

} // namespace modem_app::station
