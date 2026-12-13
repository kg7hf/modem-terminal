/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/link_playback.hpp"

#include "modem/common/convert.hpp"
#include "modem/m141/modulation/ale_tx_render.hpp"

#include "modem/m141/profiles/ale_2g_profile.hpp"

#include <algorithm>
#include <utility>

namespace modem_app
{
namespace
{
constexpr std::chrono::seconds playback_overrun_allowance{5};
constexpr std::chrono::seconds maximum_key_settle{20};
} // namespace

AleLinkPlayback::AleLinkPlayback(AlePlaybackPort& port, const AleReceiveClock& clock, ::modem::m141::AleTxStorage storage) noexcept : mPort{port}, mClock{clock}, mStorage{storage} {}

AleLinkPlayback::~AleLinkPlayback() noexcept
{
    if (const auto stopped = stop_and_drain(); !stopped.is_ok())
    {
        ::modem::common::critical_error(stopped);
    }
}

Status AleLinkPlayback::configure_device(std::string_view name, std::chrono::milliseconds key_settle) noexcept
{
    if (mPhase != Phase::idle)
    {
        return {StatusCode::busy, "Drain ALE playback before changing devices"};
    }

    if (name.size() >= ale_input_identity_capacity || name.find('\0') != std::string_view::npos || key_settle.count() < 0 || key_settle > maximum_key_settle)
    {
        return {StatusCode::invalid_configuration, "Invalid ALE playback device or key settle interval"};
    }

    std::ranges::copy(name, mOutputDevice.begin());
    mOutputDeviceLength = name.size();
    mKeySettle = key_settle;
    return Status::success();
}

Status AleLinkPlayback::configure_call_scan_time(std::uint32_t duration_s) noexcept
{
    if (mPhase != Phase::idle)
    {
        return {StatusCode::busy, "Drain ALE playback before changing call scan time"};
    }
    if (!::modem::m141::valid_ale_call_scan_duration_s(duration_s))
    {
        return {StatusCode::invalid_argument, "ALE call scan time must be from 5 to 60 seconds"};
    }
    mCallScanDuration = duration_s;
    return Status::success();
}

Status AleLinkPlayback::bind_channel(const AleLinkChannelState& channel) noexcept
{
    if (mPhase != Phase::idle && channel != mChannel)
    {
        return {StatusCode::busy, "Drain ALE playback before changing channel permission"};
    }
    mChannel = channel;
    return Status::success();
}

bool AleLinkPlayback::ready() const noexcept
{
    return mOutputDeviceLength != 0U && mPort.available();
}

// 50K view: Prepare playback and confirm the transmit channel before keying.
// Detailed view: Render before acquiring the device. Check actual frequency
// after opening the named device, then advance the bounded post-key wait
// in poll_completion() so Stop can interrupt even the settling period.
// 5th-grade view: Get the sound ready and verify the channel before transmitting.
Status AleLinkPlayback::start(AleLinkTransmissionToken token, const ::modem::m141::Ale2GFrame& frame, std::size_t scanning_words,
                              std::optional<std::uint32_t> preparation_budget_ms) noexcept
{
    return start_frame(token, frame, 1U, preparation_budget_ms, scanning_words);
}

Status AleLinkPlayback::start_sounding(AleLinkTransmissionToken token, ::modem::m141::Ale2GWordType conclusion,
                                       std::string_view address, std::chrono::seconds duration) noexcept
{
    if (duration < std::chrono::seconds{::modem::m141::ale_min_sounding_duration_s} || duration > std::chrono::seconds{::modem::m141::ale_max_sounding_duration_s})
    {
        return {StatusCode::invalid_argument, "ALE sounding duration must be from 5 to 60 seconds"};
    }
    ::modem::m141::Ale2GFrame frame;
    if (const auto built = ::modem::m141::ale_build_sounding(frame, conclusion, address, 1U); !built.is_ok())
    {
        return built;
    }
    // The duration is inside 5 to 60 seconds here, so it fits 32 bits.
    const auto repetitions = ::modem::m141::ale_sounding_repetitions(frame, ::modem::common::narrow<std::uint32_t>(duration.count()));
    if (!repetitions)
    {
        return repetitions.error();
    }
    return start_frame(token, frame, repetitions.value(), {});
}

Status AleLinkPlayback::start_frame(AleLinkTransmissionToken token, const ::modem::m141::Ale2GFrame& frame,
                                    std::size_t repetitions, std::optional<std::uint32_t> preparation_budget_ms,
                                    std::size_t scanning_words) noexcept
{
    if (mPhase != Phase::idle || !ready() || !mChannel.live || !mChannel.tx_enabled || !mChannel.channel_tx_permitted || !mChannel.radio_ready || !mChannel.output_ready ||
        !mChannel.confirmed_frequency_hz || token.session != mChannel.session || token.channel_generation != mChannel.channel_generation)
    {
        return {StatusCode::unavailable, "ALE playback requires the current confirmed and transmit-enabled channel"};
    }

    // Include rendering and acquisition in the bound, not only Radio's wait.
    mPreparationDeadline = preparation_budget_ms ? std::optional{mClock.now().monotonic + std::chrono::milliseconds{*preparation_budget_ms}} : std::nullopt;
    mKeyBudget.reset();
    // A transmission that does not fit the transmit storage is refused here,
    // before the device is acquired or anything is keyed.
    const auto audio = mCallScanDuration && scanning_words != 0U ? ::modem::m141::render_ale_scanning_call_into(frame, scanning_words, *mCallScanDuration, mStorage)
                                                                 : ::modem::m141::render_ale_playback_into(frame, repetitions, mStorage);
    if (!audio)
    {
        return audio.error();
    }
    mAudioSamples = audio.value();
    mToken = token;
    mPhase = Phase::cleanup_required;
    const auto opened = mPort.prepare({mOutputDevice.data(), mOutputDeviceLength}, mStorage.samples.first(mAudioSamples));
    if (!opened.is_ok())
    {
        return opened;
    }

    const auto tuned = mPort.confirm_channel(*mChannel.confirmed_frequency_hz);
    if (!tuned.is_ok())
    {
        return tuned;
    }

    mMuted = true;
    const auto muted = mPort.mute_receive(true);
    if (!muted.is_ok())
    {
        return muted;
    }

    if (mPreparationDeadline)
    {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(*mPreparationDeadline - mClock.now().monotonic - mKeySettle);
        if (remaining.count() <= 0)
        {
            return {StatusCode::timeout, "ALE transmit preparation exceeded its turnaround budget"};
        }
        mKeyBudget = static_cast<std::uint32_t>(remaining.count());
    }
    mKeyMayBeSet = true;
    const auto keyed = mPort.key(mKeyBudget);
    if (keyed.code == StatusCode::busy && mPort.radio_pending())
    {
        mPhase = Phase::keying;
        return Status::success();
    }
    if (!keyed.is_ok())
    {
        return keyed;
    }

    const auto now = mClock.now().monotonic;
    if (mPreparationDeadline && now >= *mPreparationDeadline)
    {
        return {StatusCode::timeout, "ALE transmit preparation exceeded its turnaround budget"};
    }
    mDeadline = now + mKeySettle;
    mPhase = Phase::settling;
    return Status::success();
}

std::optional<AlePlaybackCompletion> AleLinkPlayback::poll_completion() noexcept
{
    if (mPhase == Phase::retiring)
    {
        return finish(*mTerminalStatus);
    }
    auto now = mClock.now().monotonic;
    if ((mPhase == Phase::keying || mPhase == Phase::settling) && mPreparationDeadline && now >= *mPreparationDeadline)
    {
        return finish({StatusCode::timeout, "ALE transmit preparation exceeded its turnaround budget"});
    }
    if (mPhase == Phase::keying)
    {
        const auto keyed = mPort.key(mKeyBudget);
        if (keyed.code == StatusCode::busy && mPort.radio_pending())
        {
            return std::nullopt;
        }
        if (!keyed.is_ok())
        {
            return finish(keyed);
        }
        now = mClock.now().monotonic;
        if (mPreparationDeadline && now >= *mPreparationDeadline)
        {
            return finish({StatusCode::timeout, "ALE transmit preparation exceeded its turnaround budget"});
        }
        mDeadline = now + mKeySettle;
        mPhase = Phase::settling;
    }
    if (mPhase != Phase::settling && mPhase != Phase::playing)
    {
        return std::nullopt;
    }
    if (mPort.key_expired())
    {
        return finish({StatusCode::timeout, "ALE TX watchdog expired"});
    }
    if (mPhase == Phase::settling)
    {
        if (now < mDeadline)
        {
            return std::nullopt;
        }
        const auto started = mPort.play();
        if (!started.is_ok())
        {
            return finish(started);
        }

        constexpr auto sample_rate_hz = ::modem::m141::ale_audio_sample_rate_hz.hertz();
        // Fixed-rate PCM: ceil(samples / samples-per-ms), with no floating-point
        // rounding or samples*1000 intermediate. The quotient leaves room for +1.
        static_assert(sample_rate_hz >= 1000U && sample_rate_hz % 1000U == 0U);
        constexpr auto samples_per_ms = sample_rate_hz / 1000U;
        const auto audio_ms = mAudioSamples / samples_per_ms + (mAudioSamples % samples_per_ms != 0U ? 1U : 0U);
        const auto audio_time = std::chrono::milliseconds{::modem::common::narrow<std::chrono::milliseconds::rep>(audio_ms)};
        mDeadline = now + audio_time + playback_overrun_allowance;
        mPhase = Phase::playing;
    }

    const auto progress = mPort.progress();
    if (progress.failed || now >= mDeadline)
    {
        return finish({StatusCode::io_error, "ALE playback failed to complete"});
    }
    if (progress.terminal_buffer != 0U && progress.completed_buffers >= progress.terminal_buffer)
    {
        return finish(Status::success());
    }
    return std::nullopt;
}

std::optional<AlePlaybackCompletion> AleLinkPlayback::finish(Status status) noexcept
{
    const auto token = *mToken;
    const auto stopped = stop_and_drain();
    if (stopped.code == StatusCode::busy && mPort.radio_pending())
    {
        mTerminalStatus = status;
        mPhase = Phase::retiring;
        return std::nullopt;
    }
    return AlePlaybackCompletion{token, stopped.is_ok() ? status : stopped};
}

// 50K view: Release the device and confirm RX on every exit.
// Detailed view: Normal completion has already observed the last payload
// buffer return. On cancellation or faults, unkey before closing the audio
// backend so a stalled driver cannot extend the transmission.
// 5th-grade view: Turn off the transmitter even if the sound device fails.
Status AleLinkPlayback::stop_and_drain() noexcept
{
    if (mPhase == Phase::idle)
    {
        return Status::success();
    }

    Status radio{};
    if (mKeyMayBeSet)
    {
        radio = mPort.unkey();
        if (!radio.is_ok())
        {
            // Stop feeding immediately, but retain the Audio grant until the
            // Radio owner has canceled preparation and confirmed receive.
            mPhase = Phase::cleanup_required;
            return radio;
        }
        mKeyMayBeSet = false;
    }
    const auto audio = mPort.close();
    if (!audio.is_ok())
    {
        mPhase = Phase::cleanup_required;
        return audio;
    }

    if (mMuted)
    {
        const auto resumed = mPort.mute_receive(false);
        if (!resumed.is_ok())
        {
            mPhase = Phase::cleanup_required;
            return resumed;
        }
        mMuted = false;
    }
    mAudioSamples = 0U;
    mToken.reset();
    mPreparationDeadline.reset();
    mKeyBudget.reset();
    mTerminalStatus.reset();
    mPhase = Phase::idle;
    return Status::success();
}

} // namespace modem_app
