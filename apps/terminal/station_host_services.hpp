/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "station_settings_store.hpp"

// The PC's side of what a local ALE station module is lent.
//
// 50K view: the local station module runs the ALE station but cannot reach the
// PC's Radio, sound card or receive route directly. The operator worker owns
// those, so this file adapts each of them to the narrow services the module is
// created with, and adds the host's identities and clock. The adapters only
// forward: they hold no rules of their own and run on the operator worker, the
// same one that calls the station.
//
// Detailed view: each adapter holds a reference to the session it forwards to
// and lives as long as the aggregate. A device the host has not bound is not an
// error here; the Radio adapter reports the no-provider phase, which is how the
// station learns it has no radio. The identity source issues process-unique
// identities from the framework's counter, keeps one installation identity in a
// small file so a station's events stay attributable to this PC across runs, and
// issues a fresh boot identity for each station instance.
//
// 5th-grade view: these are the cables between the radio desk and the real
// radio, sound card and clock on the table. They carry what the desk says and
// what the equipment answers, and nothing else.

#include "terminal/station_host.hpp"

#include <array>
#include <cstdint>
#include <filesystem>

namespace modem_app::terminal
{

class LiveAleRoute;
class NativeAudioSession;
class RadioSession;

class PcStationHostCore final : public StationHostCore
{
public:
    // With no path the installation identity is made for this run only.
    explicit PcStationHostCore(const std::filesystem::path& installation_file = {}) noexcept;

    [[nodiscard]] std::uint64_t issue_identity() noexcept override;
    [[nodiscard]] std::array<std::uint8_t, 16U> installation_id() const noexcept override { return mInstallation; }
    [[nodiscard]] std::uint64_t issue_boot_identity() noexcept override;
    [[nodiscard]] std::chrono::steady_clock::time_point monotonic_now() const noexcept override;

private:
    std::array<std::uint8_t, 16U> mInstallation{};
    std::uint64_t mBootSalt{};
    std::uint64_t mBootCount{};
};

class PcStationRadio final : public StationRadioService
{
public:
    explicit PcStationRadio(RadioSession& radio) noexcept : mRadio{radio} {}

    [[nodiscard]] StationRadioState state() const noexcept override;
    [[nodiscard]] ModuleResult<RadioTicket> submit(const RadioRequest& request) noexcept override;
    [[nodiscard]] ModuleResult<std::optional<RadioCompletion>> poll_operation() noexcept override;
    [[nodiscard]] ModuleStatus cancel_key(RadioTicket ticket) noexcept override;

private:
    RadioSession& mRadio;
};

class PcStationAudio final : public StationAudioService
{
public:
    explicit PcStationAudio(NativeAudioSession& audio) noexcept : mAudio{audio} {}

    [[nodiscard]] const AudioNativeSnapshot& endpoints() const noexcept override;
    [[nodiscard]] const AudioInputSnapshot& input() const noexcept override;
    [[nodiscard]] ModuleResult<AudioPlaybackToken> begin_playback(std::uint64_t stream) noexcept override;
    [[nodiscard]] ModuleStatus submit_playback(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes) noexcept override;
    [[nodiscard]] ModuleStatus finish_playback(AudioPlaybackToken token, std::uint64_t end_frame) noexcept override;
    [[nodiscard]] ModuleResult<AudioPlaybackProgress> playback_progress(AudioPlaybackToken token) const noexcept override;
    [[nodiscard]] ModuleStatus abort_playback(AudioPlaybackToken token) noexcept override;

    // The transmit output the station holds, for the operator screen: the progress
    // last read for the token the station began, until it has played or been aborted.
    [[nodiscard]] std::optional<AudioPlaybackProgress> output() const noexcept { return mOutput; }

private:
    NativeAudioSession& mAudio;
    mutable std::optional<AudioPlaybackProgress> mOutput{};
};

class PcStationReceive final : public StationReceiveService
{
public:
    PcStationReceive(LiveAleRoute& route, NativeAudioSession& audio) noexcept : mRoute{route}, mAudio{audio} {}

    // The operator's request to receive is recorded here and acted on by the control
    // owner, outside any station call, which then reports what it did.
    void request_enable(bool enabled) noexcept override;
    void revoke_request() noexcept override;
    [[nodiscard]] StationReceiveState enable_state() const noexcept override { return mEnable; }
    // The control owner's report after starting or retiring the route: the phase now
    // and the reason of a failure. It marks the latest request as acted on.
    void acknowledge(StationReceivePhase phase, std::string_view fault = {}) noexcept;
    [[nodiscard]] bool requested() const noexcept { return mEnable.requested; }
    [[nodiscard]] bool request_pending() const noexcept { return !mEnable.settled; }

    [[nodiscard]] ModuleStatus suspend() noexcept override;
    [[nodiscard]] ModuleStatus admit(const AleStationRxContext& context) noexcept override;
    [[nodiscard]] ModuleStatus poll_protocol(::modem_app::AleProtocolObservation& observation) noexcept override;
    [[nodiscard]] ModuleStatus poll_observation(AleRxObservation& observation) noexcept override;
    [[nodiscard]] ModuleResult<AleStationRxActivity> activity() const noexcept override;
    [[nodiscard]] std::uint64_t source_gaps() const noexcept override;
    [[nodiscard]] bool suspended() const noexcept override;
    [[nodiscard]] bool subscription_live() const noexcept override;

private:
    LiveAleRoute& mRoute;
    NativeAudioSession& mAudio;
    // Receive is asked for until the operator says otherwise.
    StationReceiveState mEnable{.requested = true, .settled = true};
};

// The adapters and the host core, one bundle for the life of the operator worker.
// The settings store is lent by whoever owns it and may be null.
class HostStationServices final
{
public:
    HostStationServices(RadioSession& radio, NativeAudioSession& audio, LiveAleRoute& route, const std::filesystem::path& installation_file, PcStationSettingsStore* store) noexcept
        : mCore{installation_file}, mRadio{radio}, mAudio{audio}, mReceive{route, audio}, mStore{store}
    {
    }

    [[nodiscard]] LocalStationServices services() noexcept { return {.radio = &mRadio, .audio = &mAudio, .receive = &mReceive, .core = &mCore, .store = mStore}; }
    // PC-only load detail, after the module has collected the store result.
    // It does not change the services or wire ABI lent to a station module.
    [[nodiscard]] bool incomplete_legacy_preferences() const noexcept { return mStore != nullptr && mStore->incomplete_legacy_preferences(); }
    [[nodiscard]] PcStationHostCore& core() noexcept { return mCore; }
    [[nodiscard]] PcStationReceive& receive() noexcept { return mReceive; }
    [[nodiscard]] std::optional<AudioPlaybackProgress> output() const noexcept { return mAudio.output(); }
    // What the operator screen needs to say why the station cannot start a scan.
    [[nodiscard]] StationRadioState radio_state() const noexcept { return mRadio.state(); }
    [[nodiscard]] bool live_input_ready() const noexcept { return mAudio.input().phase == AudioStreamPhase::running && mReceive.subscription_live(); }

private:
    PcStationHostCore mCore;
    PcStationRadio mRadio;
    PcStationAudio mAudio;
    PcStationReceive mReceive;
    PcStationSettingsStore* mStore;
};

} // namespace modem_app::terminal
