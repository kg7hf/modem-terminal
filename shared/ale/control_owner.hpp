/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/m141/modulation/ale_tx_render_host.hpp"
#include "shared/ale/control_service.hpp"
#include "shared/ale/source_selector.hpp"

namespace modem_app
{

[[nodiscard]] HostSessionError copy_ale_control_error(Status status) noexcept;
[[nodiscard]] AleReplayProgress replay_progress(const AleReplaySnapshot& replay, bool stopped, bool failed) noexcept;

struct RadioReceiveSession
{
    RadioReceiveSession(std::unique_ptr<AleRadioPorts> ports, AleLiveInput& capture, const AleReceiveClock& clock) noexcept
        : ports(std::move(ports)), scan(this->ports->scan_radio(), capture, clock), playback(this->ports->playback(), clock, tx_storage.view()), link(playback)
    {
    }

    std::unique_ptr<AleRadioPorts> ports;
    AleScanCoordinator scan;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback;
    AleLinkController link;
    std::uint64_t protocol_drops{};
    bool hold_on_settle{};
    bool arm_requested{};
    bool answer_requested{};
    bool resume_after_link{};
    bool directed_request{};
};

class AleControlOwner final
{
public:
    AleControlOwner(const AleReceiveClock& clock, std::filesystem::path profile_path, bool preview, AleCaptureDevice* capture, AleRadioFactory* radios) noexcept;
    [[nodiscard]] Status prepare_replay(const std::filesystem::path& path, const AleReceiveProfileDraft& draft, AleReplayPacing pacing) noexcept;
    [[nodiscard]] bool can_destroy() const noexcept { return !mRadio && mService.can_destroy(); }
    [[nodiscard]] HostSessionError stop_input() noexcept;
    [[nodiscard]] bool stop_required() const noexcept;
    [[nodiscard]] HostSessionError execute(const AleControlCommand& command) noexcept;
    [[nodiscard]] const AleStationProfile& station_profile() const noexcept { return mStationProfile; }
    [[nodiscard]] AleReplayProgress replay() const noexcept { return replay_progress(mInput.replay_snapshot(), mStopped, mFailed); }
    [[nodiscard]] auto snapshot() const noexcept { return mService.snapshot(); }
    [[nodiscard]] Result<AleReceiveObservation> observation() noexcept
    {
        const auto observation = mService.poll_observation();

        if (observation)
        {
            mReport.observe(observation.value());

            if (mRadio)
            {
                mRadio->scan.observe(observation.value());
            }
        }

        return observation;
    }

    [[nodiscard]] AleReplaySummary replay_summary() const noexcept { return mReport.snapshot(); }

    void update_replay_summary(const AleReplaySnapshot& replay) noexcept
    {
        if (mSelectedSource == AleSourceKind::replay && mReport.snapshot().epoch.session != 0U)
        {
            mReport.update(replay, mService.snapshot().dropped_observations);
        }
    }

    [[nodiscard]] AleReplaySnapshot replay_state() const noexcept { return mInput.replay_snapshot(); }

    [[nodiscard]] AleScanSnapshot scan() const noexcept { return mRadio && mLastScan.error.is_ok() ? mRadio->scan.snapshot() : mLastScan; }
    [[nodiscard]] bool radio_owned() const noexcept { return mRadio.has_value(); }
    [[nodiscard]] AleLinkStatus link_status() const noexcept
    {
        if (!mRadio)
        {
            return {};
        }
        return {mRadio->link.snapshot(), mRadio->arm_requested, mRadio->answer_requested, mRadio->directed_request, mLive->dropped_protocol_observations()};
    }
    void update_radio() noexcept;
    [[nodiscard]] AleSourceKind source() const noexcept { return mSelectedSource; }
    [[nodiscard]] AleLiveSnapshot live() noexcept { return mLive ? mLive->live_snapshot() : AleLiveSnapshot{}; }
    [[nodiscard]] std::optional<std::uint8_t> receive_level() const noexcept { return mReceiveLevel; }
    [[nodiscard]] const auto& path() const noexcept { return mPath; }

private:
    void update_scan() noexcept;
    [[nodiscard]] AleLinkChannelState link_channel() const noexcept;
    [[nodiscard]] Status sync_link() noexcept;
    [[nodiscard]] Status inhibit_link() noexcept;
    [[nodiscard]] Status resume_after_link() noexcept;
    void observe_link_result(Status status, bool was_tx_enabled) noexcept;
    void latch_link_input_fault(Status fault) noexcept;
    void hold_link_channel() noexcept;
    [[nodiscard]] HostSessionError execute_link(const AleControlCommand& command) noexcept;
    [[nodiscard]] HostSessionError start() noexcept;
    [[nodiscard]] HostSessionError listen() noexcept;
    [[nodiscard]] HostSessionError launch_scan(bool fixed) noexcept;
    [[nodiscard]] HostSessionError apply(const AleStationProfile& candidate, bool persist) noexcept;
    [[nodiscard]] HostSessionError restore() noexcept;
    [[nodiscard]] AleReceiveProfileDraft replay_draft(const AleStationProfile& configuration) const noexcept;

    std::filesystem::path mProfilePath;
    bool mPreview{};
    AleStationProfile mStationProfile{.name = "Default"};
    const AleReceiveClock& mClock;
    AleRadioFactory* mRadios{};
    AleReplayInput mInput;
    std::optional<AleLiveInput> mLive;
    AleSourceSelector mInputSelector;
    AleReceiveService mService{mInputSelector, mClock};
    std::optional<RadioReceiveSession> mRadio;
    AleScanSnapshot mLastScan{};
    AleReplayReport mReport;
    AleSourceKind mSelectedSource{};
    std::optional<std::uint8_t> mReceiveLevel;
    HostRequestId mNextRequest{1U};
    std::filesystem::path mPath{};
    AleInputIdentity mInputIdentity{};
    bool mStopRequired{};
    bool mDirectReplay{};
    bool mStopped{};
    bool mFailed{};
};

} // namespace modem_app
