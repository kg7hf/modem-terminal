/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_session.hpp"

#include <limits>

namespace modem_app::terminal
{

ModuleStatus RecordingSession::start(AudioFanout& fanout, const std::filesystem::path& library, std::string_view destination,
                                     const AudioInputSnapshot& input) noexcept
{
    if (active())
    {
        return ModuleStatus::busy;
    }
    mAccepted = 0U;
    mProgress = {};
    mEnd = RecordingEnd::none;
    if (library.empty() || !input.actual_format || input.source.source == 0U || destination.empty())
    {
        return ModuleStatus::unavailable;
    }
    const auto loaded = mRegistry.load(library);
    if (!loaded)
    {
        return loaded.error();
    }
    mModule = *loaded;
    mSource = input.source;
    auto status = mRegistry.create(mModule, mSource.session, ModuleRole::recording);
    if (status == ModuleStatus::ok)
    {
        status = mRegistry.configure_recording(mModule, mSource, destination, *input.actual_format);
    }
    if (status == ModuleStatus::ok)
    {
        const auto subscribed = fanout.attach();
        if (subscribed)
        {
            mFanout = &fanout;
            mSubscription = *subscribed;
            status = mRegistry.start(mModule);
            if (status == ModuleStatus::ok)
            {
                return status;
            }
        }
        else
        {
            status = subscribed.error();
        }
    }
    mProgress.fault = status;
    end(RecordingEnd::failed);
    const auto cleanup = stop();
    return cleanup == ModuleStatus::ok ? status : cleanup;
}

void RecordingSession::end(RecordingEnd reason) noexcept
{
    if (mEnd == RecordingEnd::none)
    {
        mEnd = reason;
    }
    if (mFanout != nullptr)
    {
        static_cast<void>(mFanout->detach(mSubscription));
        mFanout = nullptr;
        mSubscription = {};
        mPending.reset();
    }
}

ModuleStatus RecordingSession::feed() noexcept
{
    if (!mPending)
    {
        const auto event = mFanout->take(mSubscription, mBytes);
        if (!event)
        {
            return event.error();
        }
        if (const auto* block = std::get_if<AudioBlockInfo>(&*event))
        {
            if (block->source != mSource)
            {
                end(RecordingEnd::discontinuity);
                return ModuleStatus::ok;
            }
            mPending = *block;
        }
        else
        {
            if (std::holds_alternative<AudioDiscontinuity>(*event))
            {
                end(RecordingEnd::discontinuity);
            }
            else if (std::holds_alternative<AudioEnd>(*event))
            {
                end(RecordingEnd::stopped);
            }
            return ModuleStatus::ok;
        }
    }
    const auto& block = *mPending;
    if (block.frames > std::numeric_limits<std::uint64_t>::max() - mAccepted)
    {
        return ModuleStatus::failed;
    }
    const auto bytes = static_cast<std::size_t>(block.frames) * block.format.channels * (block.format.container_bits / 8U);
    const auto status = mRegistry.submit_recording(mModule, block, std::span{mBytes}.first(bytes));
    if (status == ModuleStatus::ok)
    {
        mAccepted += block.frames;
        mPending.reset();
    }
    return status;
}

ModuleStatus RecordingSession::step() noexcept
{
    if (!active())
    {
        return ModuleStatus::ok;
    }
    if (finalizing())
    {
        return stop();
    }
    const auto status = feed();
    if (status != ModuleStatus::ok && status != ModuleStatus::busy)
    {
        mProgress.fault = status;
        end(RecordingEnd::failed);
        return status;
    }
    if (finalizing())
    {
        return stop();
    }
    const auto actual = mRegistry.recording_progress(mModule, mSource.session);
    if (!actual)
    {
        mProgress.fault = actual.error();
        end(RecordingEnd::failed);
        return actual.error();
    }
    mProgress = *actual;
    if (mProgress.fault != ModuleStatus::ok)
    {
        end(RecordingEnd::failed);
        return mProgress.fault;
    }
    return status;
}

ModuleStatus RecordingSession::stop(bool source_fault) noexcept
{
    end(source_fault ? RecordingEnd::discontinuity : RecordingEnd::stopped);
    if (!active())
    {
        return ModuleStatus::ok;
    }
    const auto final = mRegistry.close_recording(mModule, mSource.session);
    if (!final)
    {
        return final.error();
    }
    mModule = {};
    if (final->committed_frames <= mAccepted)
    {
        mProgress.committed_frames = final->committed_frames;
    }
    if (final->fault != ModuleStatus::ok)
    {
        mProgress.fault = final->fault;
    }
    else if (final->committed_frames != mAccepted)
    {
        mProgress.fault = ModuleStatus::failed;
    }
    return ModuleStatus::ok;
}

} // namespace modem_app::terminal
