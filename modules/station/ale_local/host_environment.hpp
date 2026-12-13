/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The station engine's devices, backed by the services a host lends to a local station.
//
// 50K view: the station engine asks its Environment to tune the radio, hold a
// receive channel, play audio and key. This class answers those requests with
// the host's Radio, Audio and receive route, reached only through the narrow
// services of terminal/station_host.hpp. A missing service means that device is
// unavailable: the engine reports it through the snapshot and the station still
// loads and takes settings.
//
// Detailed view: the logic is that of the PC's earlier StationPorts adapter,
// which this replaces for a loaded module; only the objects it calls differ. All
// calls come from the module's owner step or its role calls on the host's one
// control owner. Radio operations are submitted and collected on later steps,
// and a call that is not finished answers busy until it is. The class holds no
// thread, no handle to the host beyond the service pointers, and borrows the
// transmit samples until the playback closes.
//
// 5th-grade view: this is the plug board behind the radio desk. Each plug goes
// to a real radio, speaker or microphone if the host has one, and to nothing
// if it does not.

#include "shared/ale/protocol_observation.hpp"
#include "shared/station/station_engine.hpp"
#include "terminal/station_host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace modem_modules
{

using modem_app::terminal::ModuleStatus;

class HostEnvironment final : public modem_app::station::Environment
{
public:
    using CoreStatus = ::modem::common::Status;
    using CoreCode = ::modem::common::StatusCode;
    template <typename T> using CoreResult = ::modem::common::Result<T>;

    explicit HostEnvironment(const modem_app::terminal::LocalStationServices& services) noexcept : mRadio{services.radio}, mAudio{services.audio}, mReceive{services.receive}, mCore{*services.core} {}

    // --- Identity and facts the engine reads ---------------------------------

    [[nodiscard]] std::uint64_t issue_identity() noexcept override { return mCore.issue_identity(); }

    [[nodiscard]] bool available() const noexcept override
    {
        const auto phase = radio_state().phase;
        return phase == Phase::receive_confirmed || phase == Phase::transmit_confirmed;
    }

    [[nodiscard]] modem_app::station::RadioView radio() const noexcept override
    {
        const auto state = radio_state();
        return {engine_phase(state.phase), state.confirmed_hz, state.in_flight, state.split_scan};
    }

    [[nodiscard]] bool output_ready() const noexcept override
    {
        const auto& endpoints = audio_endpoints();
        const auto& applied = endpoints.actual_playback;
        if (!applied || endpoints.cleanup_pending)
        {
            return false;
        }
        const auto& format = applied->format;
        return format.sample_rate_hz == 48000U && format.encoding == modem_app::terminal::replay_pcm16_format.encoding && format.container_bits == 16U && format.valid_bits == 16U &&
               (format.channels == 1U || format.channels == 2U);
    }

    // --- The operator's receive request ---------------------------------------

    [[nodiscard]] bool has_receive() const noexcept { return mReceive != nullptr; }
    void request_receive(bool enabled) noexcept
    {
        if (mReceive != nullptr)
        {
            mReceive->request_enable(enabled);
        }
    }
    void revoke_receive() noexcept
    {
        if (mReceive != nullptr)
        {
            mReceive->revoke_request();
        }
    }
    // True when the host has acted on a request to stop and failed to retire the route.
    [[nodiscard]] bool receive_retire_failed() const noexcept
    {
        if (mReceive == nullptr)
        {
            return false;
        }
        const auto state = mReceive->enable_state();
        return !state.requested && state.settled && state.phase == modem_app::terminal::StationReceivePhase::faulted;
    }
    // True when the host has no receive route, or has retired it: nothing is requested,
    // the host has acted, and the route is stopped.
    [[nodiscard]] bool receive_retired() const noexcept
    {
        if (mReceive == nullptr)
        {
            return true;
        }
        const auto state = mReceive->enable_state();
        return !state.requested && state.settled && state.phase == modem_app::terminal::StationReceivePhase::stopped;
    }
    // The next thing the receiver heard: ok with it written, empty when there is none.
    [[nodiscard]] ModuleStatus poll_observation(modem_app::terminal::AleRxObservation& observation) noexcept
    {
        return mReceive != nullptr ? mReceive->poll_observation(observation) : ModuleStatus::empty;
    }
    [[nodiscard]] modem_app::terminal::StationReceiveState receive_state() const noexcept { return mReceive != nullptr ? mReceive->enable_state() : modem_app::terminal::StationReceiveState{}; }

    [[nodiscard]] bool live_input_ready() const noexcept override
    {
        return audio_input().phase == modem_app::terminal::AudioStreamPhase::running && mReceive != nullptr && mReceive->subscription_live();
    }

    [[nodiscard]] bool output_active() const noexcept override { return mOutputProgress.has_value(); }
    [[nodiscard]] bool waiting_rx() const noexcept override { return mReceiveResume; }
    [[nodiscard]] bool receive_fenced() const noexcept override { return mReceive != nullptr && mReceive->suspended(); }
    [[nodiscard]] std::uint64_t receive_generation() const noexcept override { return mContext ? mContext->generation : 0U; }
    [[nodiscard]] std::uint64_t source_gaps() const noexcept override { return mReceive != nullptr ? mReceive->source_gaps() : 0U; }

    void mark_capture_source() noexcept override { mCaptureSource = audio_input().source; }

    [[nodiscard]] bool capture_source_matches() const noexcept override
    {
        const auto& input = audio_input();
        return input.actual_format == modem_app::terminal::replay_pcm16_format && input.source.session == mCaptureSource.session && input.source.source == mCaptureSource.source;
    }

    // --- The scan radio ------------------------------------------------------

    [[nodiscard]] CoreResult<modem_app::AleConfirmedTune> tune_usb(std::uint64_t hz) noexcept override
    {
        const auto tuned = operate({modem_app::terminal::RadioOperation::tune_usb, hz});
        if (!tuned)
        {
            return tuned.error();
        }
        return modem_app::AleConfirmedTune{hz, true}; // The radio's owner checked exact confirmed USB.
    }

    [[nodiscard]] bool tune_in_flight() const noexcept override { return mTicket.has_value(); }
    [[nodiscard]] bool radio_pending() const noexcept override { return mTicket.has_value(); }

    // --- The scan capture ----------------------------------------------------

    [[nodiscard]] CoreStatus configure_channels(std::span<const modem_app::AleScanChannel> channels) noexcept override
    {
        if (channels.empty() || channels.size() > mChannels.size())
        {
            return {CoreCode::invalid_configuration, "Invalid channel plan"};
        }
        std::ranges::copy(channels, mChannels.begin());
        mChannelCount = channels.size();
        return CoreStatus::success();
    }

    [[nodiscard]] CoreStatus suspend_samples() noexcept override
    {
        mContext.reset();
        mNextContext.reset();
        mReceiveResume = false;
        if (mReceive == nullptr || !mReceive->subscription_live())
        {
            return CoreStatus::success();
        }
        return status(mReceive->suspend(), "Cannot fence the ALE receive route");
    }

    [[nodiscard]] CoreResult<std::uint64_t> admit_channel(std::size_t channel) noexcept override
    {
        if (channel >= mChannelCount || radio_state().confirmed_hz != mChannels[channel].frequency_hz)
        {
            return CoreStatus{CoreCode::unavailable, "The radio has not confirmed this channel"};
        }
        if (mReceive == nullptr)
        {
            return CoreStatus{CoreCode::unavailable, "ALE receive is not available"};
        }
        if (!mNextContext)
        {
            mNextContext = make_context(mChannels[channel]);
        }
        const auto admitted = status(mReceive->admit(*mNextContext), "ALE receive is waiting for fresh samples");
        if (!admitted.is_ok())
        {
            return admitted;
        }
        // The route admits at the actual current Audio cursor. A provider fence
        // reports that cursor before it has processed any new PCM.
        mNextContext->next_frame = audio_input().next_frame;
        mContext = std::exchange(mNextContext, std::nullopt);
        mCaptureTag = mContext->generation;
        return mCaptureTag;
    }

    [[nodiscard]] bool admission_pending() const noexcept override { return mNextContext.has_value(); }

    [[nodiscard]] std::optional<modem_app::AleScanActivity> activity() const noexcept override
    {
        if (!mContext || mReceive == nullptr || mReceive->suspended())
        {
            return std::nullopt;
        }
        const auto value = mReceive->activity();
        if (!value || value->generation != mContext->generation || value->through_frame <= mContext->next_frame)
        {
            return std::nullopt;
        }
        constexpr std::uint64_t word_frames = 48U * ::modem::m141::ale_redundant_word_ms;
        const auto word = value->last_word_end;
        return modem_app::AleScanActivity{mCaptureTag, value->through_frame, word && value->through_frame >= *word && value->through_frame - *word <= word_frames};
    }

    [[nodiscard]] CoreStatus capture_health() noexcept override
    {
        return live_input_ready() ? CoreStatus::success() : CoreStatus{CoreCode::unavailable, "ALE needs the active compatible sound card route"};
    }

    // --- The playback port ---------------------------------------------------

    [[nodiscard]] CoreStatus prepare(std::string_view, std::span<const float> samples) noexcept override
    {
        if (mAudio == nullptr || !output_ready())
        {
            return {CoreCode::unavailable, "ALE transmit requires 48 kHz PCM16 modem output"};
        }
        const auto granted = mAudio->begin_playback(audio_endpoints().playback_stream);
        if (!granted)
        {
            return status(granted.error(), "Modem output could not be reserved");
        }
        mPlayback = *granted;
        mOutputProgress = modem_app::terminal::AudioPlaybackProgress{.token = *granted};
        mSamples = samples;
        mSubmitted = 0U;
        mOutput = {};
        mFeeding = false;
        return CoreStatus::success();
    }

    [[nodiscard]] CoreStatus confirm_channel(std::uint64_t hz) noexcept override
    {
        const auto state = radio_state();
        if (state.phase != Phase::receive_confirmed || state.confirmed_hz != hz)
        {
            return {CoreCode::unavailable, "Radio RX/frequency support did not confirm the transmit channel"};
        }
        mKeyHz = hz;
        return CoreStatus::success();
    }

    [[nodiscard]] CoreStatus mute_receive(bool muted) noexcept override
    {
        if (!muted)
        {
            mReceiveResume = mContext.has_value();
            mNextContext.reset();
            return CoreStatus::success();
        }
        mReceiveResume = false;
        mNextContext.reset();
        return mReceive == nullptr ? CoreStatus::success() : status(mReceive->suspend(), "Cannot suspend ALE receive for transmit");
    }

    [[nodiscard]] CoreStatus key(std::optional<std::uint32_t> preparation_budget_ms = std::nullopt) noexcept override
    {
        const auto keyed =
            mTicket && mOperation.operation == modem_app::terminal::RadioOperation::key ? collect() : operate({modem_app::terminal::RadioOperation::key, mKeyHz, preparation_budget_ms.value_or(0U)});
        return keyed ? CoreStatus::success() : keyed.error();
    }

    [[nodiscard]] bool key_expired() const noexcept override { return radio_state().transmit_limit_expired; }

    [[nodiscard]] CoreStatus play() noexcept override
    {
        if (!mPlayback || radio_state().phase != Phase::transmit_confirmed)
        {
            return {CoreCode::unavailable, "Playback requires current confirmed radio TX"};
        }
        mFeeding = true;
        return CoreStatus::success();
    }

    [[nodiscard]] modem_app::AlePlaybackProgress progress() const noexcept override { return mOutput; }

    [[nodiscard]] CoreStatus unkey() noexcept override
    {
        mFeeding = false;
        // On cancellation of an in-flight key, consume its result without
        // starting audio before issuing the same owner's checked unkey.
        if (mTicket && mOperation.operation != modem_app::terminal::RadioOperation::unkey)
        {
            if (mOperation.operation == modem_app::terminal::RadioOperation::key)
            {
                const auto canceled = mRadio != nullptr ? mRadio->cancel_key(*mTicket) : ModuleStatus::unavailable;
                if (canceled != ModuleStatus::ok && canceled != ModuleStatus::stale)
                {
                    return status(canceled, "Radio transmit preparation cancellation is pending");
                }
            }
            const auto stale = collect();
            if (!stale && stale.error().code == CoreCode::busy)
            {
                return stale.error();
            }
        }
        const auto released = operate({modem_app::terminal::RadioOperation::unkey, 0U});
        return released ? CoreStatus::success() : released.error();
    }

    [[nodiscard]] CoreStatus close() noexcept override
    {
        mFeeding = false;
        if (!mPlayback)
        {
            return CoreStatus::success();
        }
        const auto closed = mAudio != nullptr ? mAudio->abort_playback(*mPlayback) : ModuleStatus::ok;
        if (closed == ModuleStatus::ok)
        {
            mPlayback.reset();
            mOutputProgress.reset();
        }
        return status(closed, "Checked Audio output abort failed");
    }

    // --- Operations the engine repeats until they finish ---------------------

    void service_playback() noexcept override
    {
        if (!mFeeding || !mPlayback || mAudio == nullptr)
        {
            return;
        }
        if (radio_state().phase != Phase::transmit_confirmed || key_expired())
        {
            mOutput.failed = true;
            mFeeding = false;
            return;
        }
        if (mSubmitted < mSamples.size() && !submit_next_block())
        {
            return;
        }
        if (mSubmitted == mSamples.size() && mOutput.terminal_buffer == 0U)
        {
            const auto ended = mAudio->finish_playback(*mPlayback, mSubmitted);
            if (ended == ModuleStatus::ok)
            {
                mOutput.terminal_buffer = 1U;
            }
            else if (ended != ModuleStatus::busy)
            {
                mOutput.failed = true;
                return;
            }
        }
        observe_playback();
    }

    [[nodiscard]] CoreStatus service_receive() noexcept override
    {
        if (!mReceiveResume)
        {
            return CoreStatus::success();
        }
        if (mReceive == nullptr)
        {
            return {CoreCode::unavailable, "ALE receive is not available"};
        }
        if (!mNextContext)
        {
            mNextContext = *mContext;
            mNextContext->generation = mCore.issue_identity();
        }
        const auto admitted = mReceive->admit(*mNextContext);
        if (admitted == ModuleStatus::ok)
        {
            mNextContext->next_frame = audio_input().next_frame;
            mContext = std::exchange(mNextContext, std::nullopt);
            mReceiveResume = false;
        }
        return status(admitted, "ALE receive could not resume on the confirmed channel");
    }

    [[nodiscard]] modem_app::station::FramePoll poll_frame(modem_app::station::ProtocolFrame& out) noexcept override
    {
        if (!mContext || mReceive == nullptr || mReceive->suspended())
        {
            return modem_app::station::FramePoll::empty;
        }
        modem_app::AleProtocolObservation observation{};
        const auto received = mReceive->poll_protocol(observation);
        if (received == ModuleStatus::ok && observation.channel_generation != mContext->generation)
        {
            return modem_app::station::FramePoll::stale;
        }
        switch (received)
        {
        case ModuleStatus::empty:
            return modem_app::station::FramePoll::empty;
        case ModuleStatus::ok:
            break;
        default:
            return modem_app::station::FramePoll::lost;
        }
        out.frame = observation.frame;
        out.local_quality = observation.local_quality;
        return modem_app::station::FramePoll::frame;
    }

    [[nodiscard]] CoreStatus refresh_receive() noexcept override
    {
        if (!mContext)
        {
            return {CoreCode::unavailable, "No receive context to restore"};
        }
        if (mReceive == nullptr)
        {
            return {CoreCode::unavailable, "ALE receive is not available"};
        }
        const auto suspended = mReceive->suspend();
        if (suspended != ModuleStatus::ok)
        {
            return status(suspended, "Cannot fence cancelled transmit reception");
        }
        mReceiveResume = true;
        mNextContext.reset();
        return CoreStatus::success();
    }

    [[nodiscard]] CoreStatus prepare_scan(std::optional<std::uint64_t> park_hz) noexcept override
    {
        const auto done = operate({modem_app::terminal::RadioOperation::prepare_ale_scan, park_hz.value_or(0U)});
        return done ? CoreStatus::success() : done.error();
    }

    [[nodiscard]] CoreStatus end_scan() noexcept override
    {
        if (mTicket && mOperation.operation != modem_app::terminal::RadioOperation::end_ale_scan)
        {
            const auto previous = collect();
            if (!previous && previous.error().code == CoreCode::busy)
            {
                return previous.error();
            }
        }
        const auto done = operate({modem_app::terminal::RadioOperation::end_ale_scan});
        return done ? CoreStatus::success() : done.error();
    }

    [[nodiscard]] CoreStatus retire_tune() noexcept override
    {
        if (!mTicket || mOperation.operation != modem_app::terminal::RadioOperation::tune_usb)
        {
            return CoreStatus::success();
        }
        const auto done = collect();
        return done || done.error().code != CoreCode::busy ? CoreStatus::success() : done.error();
    }

private:
    using Phase = modem_app::terminal::StationRadioPhase;

    [[nodiscard]] static CoreStatus status(ModuleStatus value, const char* message) noexcept
    {
        switch (value)
        {
        case ModuleStatus::ok:
            return CoreStatus::success();
        case ModuleStatus::busy:
            return {CoreCode::busy, message};
        case ModuleStatus::invalid:
            return {CoreCode::invalid_configuration, message};
        case ModuleStatus::unavailable:
        case ModuleStatus::unsupported:
        case ModuleStatus::empty:
            return {CoreCode::unavailable, message};
        default:
            return {CoreCode::io_error, message};
        }
    }

    [[nodiscard]] static modem_app::station::RadioPhase engine_phase(Phase phase) noexcept
    {
        using Engine = modem_app::station::RadioPhase;
        switch (phase)
        {
        case Phase::no_provider:
            return Engine::no_provider;
        case Phase::disconnected:
            return Engine::disconnected;
        case Phase::connecting:
            return Engine::connecting;
        case Phase::receive_confirmed:
            return Engine::receive_confirmed;
        case Phase::preparing_transmit:
            return Engine::preparing_transmit;
        case Phase::transmit_confirmed:
            return Engine::transmit_confirmed;
        case Phase::unknown:
            return Engine::unknown;
        case Phase::stopping:
            return Engine::stopping;
        case Phase::cleanup_pending:
            return Engine::cleanup_pending;
        }
        return Engine::unknown;
    }

    [[nodiscard]] modem_app::terminal::StationRadioState radio_state() const noexcept { return mRadio != nullptr ? mRadio->state() : modem_app::terminal::StationRadioState{}; }

    [[nodiscard]] const modem_app::terminal::AudioNativeSnapshot& audio_endpoints() const noexcept
    {
        static const modem_app::terminal::AudioNativeSnapshot none{};
        return mAudio != nullptr ? mAudio->endpoints() : none;
    }

    [[nodiscard]] const modem_app::terminal::AudioInputSnapshot& audio_input() const noexcept
    {
        static const modem_app::terminal::AudioInputSnapshot none{};
        return mAudio != nullptr ? mAudio->input() : none;
    }

    [[nodiscard]] modem_app::terminal::AleStationRxContext make_context(const modem_app::AleScanChannel& channel) noexcept
    {
        return {.generation = mCore.issue_identity(), .channel_identity = channel.identity, .confirmed_frequency_hz = channel.frequency_hz};
    }

    [[nodiscard]] CoreResult<modem_app::terminal::RadioCompletion> operate(const modem_app::terminal::RadioRequest& request) noexcept
    {
        if (mTicket)
        {
            if (request.operation != mOperation.operation || request.frequency_hz != mOperation.frequency_hz)
            {
                return CoreStatus{CoreCode::busy, "Radio is finishing a prior operation"};
            }
            return collect();
        }
        if (mRadio == nullptr)
        {
            return CoreStatus{CoreCode::unavailable, "The Radio provider is unavailable."};
        }
        const auto admitted = mRadio->submit(request);
        if (!admitted)
        {
            return radio_failure(admitted.error(), "Radio operation could not be admitted");
        }
        mTicket = *admitted;
        mOperation = request;
        return CoreStatus{CoreCode::busy, "Waiting for checked radio completion"};
    }

    [[nodiscard]] CoreResult<modem_app::terminal::RadioCompletion> collect() noexcept
    {
        const auto done = mRadio != nullptr ? mRadio->poll_operation() : std::unexpected(ModuleStatus::unavailable);
        if (!done)
        {
            mTicket.reset();
            return radio_failure(done.error(), "Radio operation could not be collected");
        }
        if (!*done)
        {
            return CoreStatus{CoreCode::busy, "Waiting for checked radio completion"};
        }
        const auto completed = **done;
        const bool valid = mTicket == completed.ticket && mOperation.operation == completed.operation;
        mTicket.reset();
        if (!valid)
        {
            return CoreStatus{CoreCode::io_error, "Radio operation completion did not match its ticket"};
        }
        if (completed.status != ModuleStatus::ok)
        {
            return radio_failure(completed.status, "Radio operation failed or was not confirmed");
        }
        return completed;
    }

    [[nodiscard]] CoreStatus radio_failure(ModuleStatus failure, const char* fallback) noexcept
    {
        // A checked recovery can clear the session diagnostic before ALE
        // publishes the failed transmission. Retain this operation's reason.
        const auto state = radio_state();
        if (state.diagnostic.front() == '\0')
        {
            return status(failure, fallback);
        }
        mRadioFailure = state.diagnostic;
        mRadioFailure.back() = '\0';
        return status(failure, mRadioFailure.data());
    }

    // Feeds the next block of the transmit samples to the output as PCM16.
    // False when the block could not be taken and the step must end.
    [[nodiscard]] bool submit_next_block() noexcept
    {
        const auto channels = audio_endpoints().actual_playback->format.channels;
        constexpr std::size_t max_frames = 1024U;
        const auto count = std::min(mSamples.size() - mSubmitted, max_frames);
        std::array<std::byte, max_frames * 4U> bytes{};
        for (std::size_t i = 0U; i < count; ++i)
        {
            const auto scaled = std::clamp(mSamples[mSubmitted + i] * 32768.0F, -32768.0F, 32767.0F);
            const auto pcm = static_cast<std::uint16_t>(static_cast<std::int16_t>(scaled));
            for (std::size_t ch = 0U; ch < channels; ++ch)
            {
                const auto offset = (i * channels + ch) * 2U;
                bytes[offset] = std::byte{static_cast<std::uint8_t>(pcm)};
                bytes[offset + 1U] = std::byte{static_cast<std::uint8_t>(pcm >> 8U)};
            }
        }
        const auto written = mAudio->submit_playback(*mPlayback, mSubmitted, std::span{bytes}.first(count * channels * 2U));
        if (written == ModuleStatus::ok)
        {
            mSubmitted += count;
        }
        else if (written != ModuleStatus::busy)
        {
            mOutput.failed = true;
            return false;
        }
        return true;
    }

    // Reads the output's progress after a feed and records completion or failure.
    void observe_playback() noexcept
    {
        const auto played = mAudio->playback_progress(*mPlayback);
        if (!played || played->fault != ModuleStatus::ok || played->phase == modem_app::terminal::AudioPlaybackPhase::faulted)
        {
            mOutput.failed = true;
            return;
        }
        mOutputProgress = *played;
        if (played->phase == modem_app::terminal::AudioPlaybackPhase::played)
        {
            mPlayback.reset();
            mOutputProgress.reset();
            mOutput.completed_buffers = 1U;
            mFeeding = false;
        }
        if (played->payload_underrun_events != 0U)
        {
            mOutput.failed = true;
            mFeeding = false;
        }
    }

    modem_app::terminal::StationRadioService* mRadio;
    modem_app::terminal::StationAudioService* mAudio;
    modem_app::terminal::StationReceiveService* mReceive;
    modem_app::terminal::StationHostCore& mCore;
    std::array<char, 96U> mRadioFailure{};
    std::array<modem_app::AleScanChannel, modem_app::station::max_channels> mChannels{};
    std::size_t mChannelCount{};
    std::optional<modem_app::terminal::RadioTicket> mTicket;
    modem_app::terminal::RadioRequest mOperation{};
    std::optional<modem_app::terminal::AleStationRxContext> mContext;
    std::optional<modem_app::terminal::AleStationRxContext> mNextContext;
    modem_app::terminal::AudioSourceStamp mCaptureSource{};
    std::uint64_t mCaptureTag{};
    std::uint64_t mKeyHz{};
    bool mReceiveResume{};
    std::optional<modem_app::terminal::AudioPlaybackToken> mPlayback;
    std::optional<modem_app::terminal::AudioPlaybackProgress> mOutputProgress;
    std::span<const float> mSamples{};
    std::size_t mSubmitted{};
    modem_app::AlePlaybackProgress mOutput{};
    bool mFeeding{};
};

} // namespace modem_modules
