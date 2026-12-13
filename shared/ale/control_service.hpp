/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/link_playback.hpp"
#include "shared/ale/live_input.hpp"
#include "shared/ale/quality_history.hpp"
#include "shared/ale/replay_report.hpp"
#include "shared/ale/station_profile.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <optional>

namespace modem_app
{

// Called only by the serialized owner. The two adapters borrow the same radio
// and outlive the scan coordinator and playback controller. Stop outcomes
// and published snapshots use process-lifetime Status message text.
class AleRadioPorts
{
public:
    virtual ~AleRadioPorts() = default;
    [[nodiscard]] virtual AleScanRadio& scan_radio() noexcept = 0;
    [[nodiscard]] virtual AlePlaybackPort& playback() noexcept = 0;
    [[nodiscard]] virtual Status confirm_receive() noexcept = 0;
    [[nodiscard]] virtual Status unkey() noexcept = 0;
};

class AleRadioFactory
{
public:
    // A failed creation retains no device or callback. Success supplies a nonnull bundle,
    // without active work or callback ownership. A produced bundle is
    // owned by the service until successful Stop and drain.
    [[nodiscard]] virtual Result<std::unique_ptr<AleRadioPorts>> create(AleLiveInput& capture, std::string_view identity) noexcept = 0;

protected:
    ~AleRadioFactory() = default;
};

class AleSystemClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {std::chrono::steady_clock::now(), std::chrono::system_clock::now()}; }
};

enum class AleControlAction : std::uint8_t
{
    restore,
    apply,
    open,
    listen,
    set_level,
    start_scan,
    tune_hold,
    hold_scan,
    resume_scan,
    arm_link,
    inhibit_link,
    toggle_answer,
    call_link,
    call_lqa,
    terminate_link,
    cancel_link,
    compare_replay,
    export_replay,
    start,
    pause,
    resume,
    stop,
    restart,
};

struct AleControlExpectedCall
{
    AleAddressText origin{};
    AleAddressText destination{};
};

struct AleControlCommand
{
    AleControlAction action{};
    AleStationProfile profile{};
    std::filesystem::path path{};
    AleInputIdentity recording_name{};
    std::uint8_t receive_level{};
    AleControlExpectedCall expected{};
    AleAddressText peer{};
    AleInputIdentity output_device{};
};

struct AleControlScope
{
    std::uint64_t owner{};
    std::uint64_t revision{};
    AleReceiveEpoch epoch{};
    std::uint64_t channel_generation{};
    friend constexpr bool operator==(const AleControlScope&, const AleControlScope&) noexcept = default;
};

struct AleControlTicket
{
    AleControlScope scope{};
    std::uint64_t request{};
    friend constexpr bool operator==(const AleControlTicket&, const AleControlTicket&) noexcept = default;
};

struct AleControlResult
{
    AleControlTicket ticket{};
    AleControlAction action{};
    HostSessionError error{};
    std::optional<AleStationProfile> profile{};
};

enum class AleReplayState : std::uint8_t
{
    no_input,
    ready,
    playing,
    paused,
    eof,
    stopped,
    cancelled,
    failed,
};

struct AleReplayProgress
{
    AleReplayState state{};
    std::uint64_t position{};
    std::uint64_t total{};
    Status error{};
};

struct AleLinkStatus
{
    AleLinkSnapshot link{};
    bool arm_requested{};
    bool answer_requested{};
    bool directed_request{};
    std::uint64_t protocol_drops{};
};

struct AleControlSnapshot
{
    AleControlScope scope{};
    AleReceiveSnapshot receive{};
    AleReplayProgress replay{};
    AleReplaySnapshot report_state{};
    AleReplaySummary replay_summary{};
    AleSourceKind source{};
    AleLiveSnapshot live{};
    AleScanSnapshot scan{};
    AleLinkStatus link{};
    bool radio_owned{};
    bool stop_required{};
    std::optional<std::uint8_t> receive_level{};
    std::filesystem::path path{};
};

inline constexpr std::size_t ale_control_observation_capacity = 96U;
inline constexpr std::size_t ale_control_path_limit = 511U;

struct AleControlUpdate
{
    AleControlSnapshot snapshot{};
    // Both optional results are copied independently. Taking an update may
    // acknowledge the ordinary result and the reserved Stop result together.
    std::optional<AleControlResult> ordinary_result{};
    std::optional<AleControlResult> stop_result{};
    std::optional<AleQualityHistory> quality{};
    std::array<AleReceiveObservation, ale_control_observation_capacity> observations{};
    std::size_t observation_count{};
    std::uint64_t dropped_observations{};
};

// A single control owner invokes run() or step()/shutdown(). Producers and
// callers of submit()/collect() never call a device or advance the protocol
// clock. Injected capture, factory and clock are borrowed through successful
// shutdown, including retries. The radio bundle is owned by the service.
class AleControlService
{
public:
    explicit AleControlService(const AleReceiveClock& clock, std::filesystem::path profile_path = {}, bool preview = false, AleCaptureDevice* capture = nullptr,
                               AleRadioFactory* radios = nullptr) noexcept;
    ~AleControlService() noexcept;
    AleControlService(const AleControlService&) = delete;
    AleControlService& operator=(const AleControlService&) = delete;
    AleControlService(AleControlService&&) = delete;
    AleControlService& operator=(AleControlService&&) = delete;

    [[nodiscard]] bool available() const noexcept;
    [[nodiscard]] AleControlScope scope() const noexcept;
    [[nodiscard]] Result<AleControlTicket> submit(AleControlScope expected, AleControlCommand command) noexcept;
    [[nodiscard]] AleControlUpdate collect() noexcept;

    // Initial-idle preparation for a replay-only client, before run/step.
    // The owner serializes it against submission. The copied receive draft
    // preserves accelerated CLI metadata.
    [[nodiscard]] Status prepare_replay(const std::filesystem::path& path, const AleReceiveProfileDraft& draft, AleReplayPacing pacing) noexcept;
    void step() noexcept;
    [[nodiscard]] HostSessionError run() noexcept;
    void request_shutdown() noexcept;
    // Closes admission and attempts checked cleanup. Failure retains the
    // entire owner and is retryable. The caller must drain before destruction.
    [[nodiscard]] HostSessionError shutdown() noexcept;

private:
    struct State;
    std::unique_ptr<State> mState;
};

} // namespace modem_app
