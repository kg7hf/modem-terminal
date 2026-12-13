/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "replay_session.hpp"

#include "identity.hpp"
#include "pcm16.hpp"

#include <limits>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace modem_app::terminal
{
ModuleResult<std::string> replay_path_utf8(const std::filesystem::path& path) noexcept
{
    const auto& native = path.native();
    if (native.empty() || native.find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
#ifdef _WIN32
    if (native.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    const auto length = static_cast<int>(native.size());
    const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, native.data(), length, nullptr, 0, nullptr, nullptr);
    if (bytes == 0)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    std::string output(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, native.data(), length, output.data(), bytes, nullptr, nullptr) != bytes)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    return output;
#else
    return native;
#endif
}

ModuleStatus ReplaySession::open(SessionStamp session, const ReplayPaths& paths, const std::optional<AleRxProfile>& profile) noexcept
{
    mStage = "validate WAV path";
    if (!paths.wav.is_absolute())
    {
        return ModuleStatus::invalid;
    }
    const auto path = replay_path_utf8(paths.wav);
    if (!path || path->size() > file_audio_path_max_bytes)
    {
        return ModuleStatus::invalid;
    }

    mStage = "prepare audio subscription";
    mAudioSource = {session, detail::issue_identity(), 1U};
    mAudioFanout.reset(mAudioSource);
    if (mAudioSource.source == 0U)
    {
        return ModuleStatus::unavailable;
    }

    mStage = "load file audio provider";
    const auto audio = mRegistry.load(paths.audio_module);
    if (!audio)
    {
        return audio.error();
    }
    mAudio = *audio;

    mStage = "create file audio provider";
    if (const auto status = mRegistry.create(mAudio, session, ModuleRole::file_audio); status != ModuleStatus::ok)
    {
        return status;
    }
    mStage = "configure WAV path";
    if (const auto status = mRegistry.configure_file(mAudio, session, *path, mAudioSource); status != ModuleStatus::ok)
    {
        return status;
    }

    if (profile)
    {
        if (const auto status = load_ale(session, paths.ale_module, *profile); status != ModuleStatus::ok)
        {
            return status;
        }
    }

    mStage = "open WAV input";
    if (const auto status = mRegistry.start(mAudio); status != ModuleStatus::ok || !profile)
    {
        return status;
    }
    mStage = "start ALE decoder";
    return mRegistry.start(mAle);
}

ModuleStatus ReplaySession::load_ale(SessionStamp session, const std::filesystem::path& path, const AleRxProfile& profile) noexcept
{
    mStage = "prepare ALE audio subscription";
    const auto ale_input = mAudioFanout.attach();
    if (!ale_input)
    {
        return ale_input.error();
    }
    mAleInput = *ale_input;

    mStage = "load ALE provider";
    const std::array dependencies{mAudio};
    const auto ale = mRegistry.load(path, dependencies);
    if (!ale)
    {
        return ale.error();
    }
    mAle = *ale;

    mStage = "create ALE provider";
    if (const auto status = mRegistry.create(mAle, session, ModuleRole::ale_receive); status != ModuleStatus::ok)
    {
        return status;
    }
    mStage = "configure ALE receive profile";
    auto configured = profile;
    configured.source_kind = AudioSourceKind::file;
    configured.source = mAudioSource;
    return mRegistry.configure_ale(mAle, session, configured);
}

ModuleStatus ReplaySession::retire_ale() noexcept
{
    if (mAleInput.value != 0U)
    {
        static_cast<void>(mAudioFanout.detach(mAleInput));
        mAleInput = {};
    }
    mPending.reset();
    mFinished = mFileEof;
    if (mAle.value == 0U)
    {
        return ModuleStatus::ok;
    }
    const auto status = mRegistry.close(mAle);
    if (status == ModuleStatus::ok)
    {
        mAle = {};
    }
    return status;
}

ModuleStatus ReplaySession::route_ale(SessionStamp session, const std::filesystem::path& path, const std::optional<AleRxProfile>& profile) noexcept
{
    if (const auto status = active(session); status != ModuleStatus::ok)
    {
        return status;
    }
    if (!profile)
    {
        mStage = "stop ALE subscriber";
        return retire_ale();
    }
    if (mAleInput.value != 0U)
    {
        return ModuleStatus::ok;
    }
    if (mAle.value != 0U || mFileEof)
    {
        return ModuleStatus::busy;
    }

    auto status = load_ale(session, path, *profile);
    if (status == ModuleStatus::ok)
    {
        mStage = "start ALE decoder";
        status = mRegistry.start(mAle);
    }
    if (status != ModuleStatus::ok)
    {
        const auto stopped = retire_ale();
        return stopped == ModuleStatus::ok ? status : stopped;
    }
    mAleOrigin = mFilePosition;
    mAleSequenceBase = mLastSequence;
    mProcessed = 0U;
    return ModuleStatus::ok;
}

bool ReplaySession::matched_completion(RequestToken token, ModuleStatus status) noexcept
{
    const auto completion = mHost.poll_completion();
    const auto outcome = status == ModuleStatus::ok ? Outcome::completed : Outcome::failed;
    return completion && completion->work.token == token && completion->outcome == outcome && completion->status == status;
}

ModuleResult<SessionStamp> ReplaySession::start(const ReplayPaths& paths, const std::optional<AleRxProfile>& profile) noexcept
{
    mStage = "admit replay Start";
    const auto session = mHost.configure();
    if (!session)
    {
        return std::unexpected(session.error());
    }
    const auto ticket = mHost.submit(*session, 1U, {CommandKind::start});
    if (!ticket)
    {
        return std::unexpected(ticket.error());
    }
    const auto work = mHost.take_work();
    if (!work || work->token != *ticket || mHost.commit(*ticket) != ModuleStatus::ok)
    {
        return std::unexpected(ModuleStatus::failed);
    }

    const auto status = open(*session, paths, profile);
    if (mHost.complete(*ticket, status == ModuleStatus::ok ? Outcome::completed : Outcome::failed, status) != ModuleStatus::ok || !matched_completion(*ticket, status))
    {
        mStage = "settle replay Start";
        return std::unexpected(ModuleStatus::failed);
    }
    if (status != ModuleStatus::ok)
    {
        return std::unexpected(status);
    }
    mStage = "replay";
    return *session;
}

ModuleStatus ReplaySession::active(SessionStamp session) const noexcept
{
    const auto state = mHost.snapshot();
    if (session.session == 0U || session != state.session)
    {
        return ModuleStatus::stale;
    }
    return state.phase == Phase::active ? ModuleStatus::ok : ModuleStatus::unavailable;
}

ModuleStatus ReplaySession::pause(SessionStamp session, bool paused) noexcept
{
    if (const auto status = active(session); status != ModuleStatus::ok)
    {
        return status;
    }
    if (mFileEof)
    {
        return ModuleStatus::unavailable;
    }
    mPaused = paused;
    return ModuleStatus::ok;
}

ModuleResult<ReplayStep> ReplaySession::step(SessionStamp session) noexcept
{
    if (const auto status = active(session); status != ModuleStatus::ok)
    {
        return std::unexpected(status);
    }
    if (mPaused)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    if (mFinished)
    {
        return ReplayStep::eof;
    }
    if (!mPending && !mFileEof)
    {
        mStage = "read WAV frames";
        const auto captured = mRegistry.read_capture(mAudio, session, mPcmBytes);
        if (!captured)
        {
            static_cast<void>(mHost.report_fault(session, captured.error()));
            return std::unexpected(captured.error());
        }
        const auto* source_block = std::get_if<AudioBlockInfo>(&*captured);
        const auto bytes = source_block == nullptr ? 0U : static_cast<std::size_t>(source_block->frames) * 2U;
        if (const auto published = mAudioFanout.publish(*captured, std::span<const std::byte>{mPcmBytes}.first(bytes)); published != ModuleStatus::ok)
        {
            static_cast<void>(mHost.report_fault(session, published));
            return std::unexpected(published);
        }

        if (source_block != nullptr)
        {
            mFilePosition = source_block->first_frame + source_block->frames;
            mFileMeter = measure_pcm16(*source_block, std::span<const std::byte>{mPcmBytes}.first(bytes));
        }
        else
        {
            mFileMeter.reset();
        }

        if (mAleInput.value == 0U)
        {
            mFileEof = std::holds_alternative<AudioEnd>(*captured);
            mFinished = mFileEof;
            return mFileEof ? ReplayStep::eof : ReplayStep::block;
        }

        // The ALE subscriber owns an unchanged copy of the source block.
        const auto delivered = mAudioFanout.take(mAleInput, mPcmBytes);
        if (!delivered)
        {
            static_cast<void>(mHost.report_fault(session, delivered.error()));
            return std::unexpected(delivered.error());
        }
        if (const auto* block = std::get_if<AudioBlockInfo>(&*delivered))
        {
            mPending = *block;
            mPending->first_frame -= mAleOrigin;
        }
        else if (std::holds_alternative<AudioEnd>(*delivered))
        {
            mFileEof = true;
        }
        else
        {
            static_cast<void>(mHost.report_fault(session, ModuleStatus::failed));
            return std::unexpected(ModuleStatus::failed);
        }
    }

    mStage = mFileEof ? "finish ALE input" : "consume ALE frames";
    const auto status =
        mFileEof ? mRegistry.finish_ale_file(mAle, session, mProcessed) : mRegistry.submit_ale(mAle, *mPending, std::span{mPcmBytes}.first(static_cast<std::size_t>(mPending->frames) * 2U));
    if (status != ModuleStatus::ok)
    {
        if (status != ModuleStatus::busy)
        {
            static_cast<void>(mHost.report_fault(session, status));
        }
        return std::unexpected(status);
    }
    if (mFileEof)
    {
        mFinished = true;
        return ReplayStep::eof;
    }
    mProcessed += mPending->frames;
    mPending.reset();
    return ReplayStep::block;
}

ModuleResult<std::optional<AleRxObservation>> ReplaySession::poll(SessionStamp session) noexcept
{
    if (const auto status = active(session); status != ModuleStatus::ok)
    {
        return std::unexpected(status);
    }
    if (mAleInput.value == 0U)
    {
        return std::optional<AleRxObservation>{};
    }
    mStage = "poll ALE observations";
    auto observation = mRegistry.poll_ale_observation(mAle, session);
    if (!observation)
    {
        static_cast<void>(mHost.report_fault(session, observation.error()));
        return std::unexpected(observation.error());
    }
    if (*observation)
    {
        auto& entry = **observation;
        if (entry.sequence <= mLastSequence - mAleSequenceBase || entry.sequence > std::numeric_limits<std::uint64_t>::max() - mAleSequenceBase ||
            entry.sample_index > mProcessed || (entry.frame && entry.frame->first_sample > mProcessed))
        {
            static_cast<void>(mHost.report_fault(session, ModuleStatus::failed));
            return std::unexpected(ModuleStatus::failed);
        }
        entry.sequence += mAleSequenceBase;
        entry.sample_index += mAleOrigin;
        if (entry.frame)
        {
            entry.frame->first_sample += mAleOrigin;
        }
        mLastSequence = entry.sequence;
    }
    return observation;
}

ModuleResult<AleRxProgress> ReplaySession::progress(SessionStamp session) noexcept
{
    if (const auto status = active(session); status != ModuleStatus::ok)
    {
        return std::unexpected(status);
    }
    if (mAleInput.value == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    mStage = "read ALE progress";
    const auto progress = mRegistry.ale_progress(mAle, session);
    if (!progress)
    {
        static_cast<void>(mHost.report_fault(session, progress.error()));
        return std::unexpected(progress.error());
    }
    if (progress->processed_frames != mProcessed || (progress->phase == AleRxPhase::eof) != mFinished)
    {
        static_cast<void>(mHost.report_fault(session, ModuleStatus::failed));
        return std::unexpected(ModuleStatus::failed);
    }
    return progress;
}

ModuleResult<AudioFanout*> ReplaySession::audio_subscriptions(SessionStamp session) noexcept
{
    const auto status = active(session);
    return status == ModuleStatus::ok ? ModuleResult<AudioFanout*>{&mAudioFanout} : std::unexpected(status);
}

ModuleResult<SubscriptionId> ReplaySession::attach_audio_observer(SessionStamp session) noexcept
{
    const auto status = active(session);
    return status == ModuleStatus::ok ? mAudioFanout.attach() : ModuleResult<SubscriptionId>{std::unexpected(status)};
}

ModuleStatus ReplaySession::detach_audio_observer(SessionStamp session, SubscriptionId subscription) noexcept
{
    const auto status = active(session);
    if (status != ModuleStatus::ok)
    {
        return status;
    }
    return subscription == mAleInput ? ModuleStatus::invalid : mAudioFanout.detach(subscription);
}

ModuleResult<AudioCaptureResult> ReplaySession::take_audio_observer(SessionStamp session, SubscriptionId subscription, std::span<std::byte> output) noexcept
{
    const auto status = active(session);
    if (status != ModuleStatus::ok || subscription == mAleInput)
    {
        return std::unexpected(status == ModuleStatus::ok ? ModuleStatus::invalid : status);
    }
    return mAudioFanout.take(subscription, output);
}

ModuleResult<AudioSubscriptionStats> ReplaySession::audio_observer_stats(SessionStamp session, SubscriptionId subscription) const noexcept
{
    const auto status = active(session);
    return status == ModuleStatus::ok ? mAudioFanout.stats(subscription) : ModuleResult<AudioSubscriptionStats>{std::unexpected(status)};
}

ModuleResult<AudioInputSnapshot> ReplaySession::input_snapshot(SessionStamp session) noexcept
{
    const auto status = active(session);
    if (status != ModuleStatus::ok)
    {
        return std::unexpected(status);
    }
    auto snapshot = mRegistry.input_snapshot(mAudio, session);
    if (snapshot)
    {
        if (mPaused)
        {
            snapshot->phase = AudioStreamPhase::paused;
        }
        snapshot->meter = snapshot->phase == AudioStreamPhase::running ? mFileMeter : std::nullopt;
    }
    return snapshot;
}

ModuleResult<std::optional<std::uint64_t>> ReplaySession::total_file_frames(SessionStamp session) noexcept
{
    const auto status = active(session);
    return status == ModuleStatus::ok ? mRegistry.file_total_frames(mAudio, session) : ModuleResult<std::optional<std::uint64_t>>{std::unexpected(status)};
}

ModuleStatus ReplaySession::stop() noexcept
{
    const auto state = mHost.snapshot();
    if (state.phase == Phase::idle || state.phase == Phase::stopped)
    {
        return ModuleStatus::ok;
    }
    mStage = "admit replay Stop";
    if (mStop.request == 0U)
    {
        const auto ticket = mHost.submit(state.session, 2U, {CommandKind::stop});
        if (!ticket)
        {
            return ticket.error();
        }
        mStop = *ticket;
    }
    else if (state.stop_retry_required)
    {
        if (const auto status = mHost.retry_stop(mStop); status != ModuleStatus::ok)
        {
            return status;
        }
    }
    const auto work = mHost.take_work();
    if (!work || work->token != mStop)
    {
        return ModuleStatus::failed;
    }

    mStage = "stop and drain replay providers";
    for (auto* module : {&mAle, &mAudio})
    {
        if (module->value == 0U)
        {
            continue;
        }
        const auto status = mRegistry.close(*module);
        if (status != ModuleStatus::ok)
        {
            return mHost.defer_stop(mStop, status) == ModuleStatus::ok ? status : ModuleStatus::failed;
        }
        *module = {};
    }
    if (mHost.complete(mStop, Outcome::completed, ModuleStatus::ok) != ModuleStatus::ok || !matched_completion(mStop, ModuleStatus::ok))
    {
        return ModuleStatus::failed;
    }
    mAudioFanout.reset();
    mAudioSource = {};
    mAleInput = {};
    mStop = {};
    mPending.reset();
    mFileMeter.reset();
    mFilePosition = 0U;
    mAleOrigin = 0U;
    mAleSequenceBase = 0U;
    mProcessed = 0U;
    mLastSequence = 0U;
    mPaused = false;
    mFileEof = false;
    mFinished = false;
    mStage = "stopped";
    return ModuleStatus::ok;
}

} // namespace modem_app::terminal
