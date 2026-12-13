/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/receive_service.hpp"

namespace modem_app
{

// The control owner switches sources only through the existing Start/Stop
// sequence. If a backend retains resources, Stop retries still go to it.
class AleSourceSelector final : public AleReceiveInput
{
public:
    AleSourceSelector(AleReceiveInput& replay, AleReceiveInput* live) noexcept : mReplay{replay}, mLive{live} {}

    [[nodiscard]] Status decoder_status() const noexcept override { return mCurrent != nullptr ? mCurrent->decoder_status() : mReplay.decoder_status(); }

    [[nodiscard]] Status start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept override
    {
        if (mCurrent != nullptr)
        {
            return {StatusCode::busy, "Stop the active ALE input before switching sources"};
        }
        mCurrent = profile.source == AleSourceKind::live ? mLive : &mReplay;
        return mCurrent != nullptr ? mCurrent->start(profile, epoch, sink) : Status{StatusCode::unavailable, "Live ALE input is unavailable"};
    }

    [[nodiscard]] Status stop_and_drain() noexcept override
    {
        if (mCurrent == nullptr)
        {
            return Status::success();
        }

        const auto stopped = mCurrent->stop_and_drain();
        if (stopped.is_ok())
        {
            mCurrent = nullptr;
        }
        return stopped;
    }

private:
    AleReceiveInput& mReplay;
    AleReceiveInput* mLive;
    AleReceiveInput* mCurrent{};
};

} // namespace modem_app
