/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "reception_journal.hpp"
#include "shared/station/station_draft.hpp"
#include "terminal/module.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace modem_app::terminal
{

enum class OperatorAction : std::uint8_t
{
    open_replay,
    pause_resume,
    stop,
    settings,
    scan,
    sound,
    monitor_audio,
    call,
    send_message,
    route_ale,
    count
};

inline constexpr auto operator_action_count = static_cast<std::size_t>(OperatorAction::count);
inline constexpr std::size_t operator_activity_capacity = 2048U;
inline constexpr std::size_t operator_source_diagnostic_capacity = 64U;

struct OperatorSourceDiagnostic
{
    SessionStamp session{};
    std::uint64_t sequence{};
    std::uint64_t sample_index{};
    friend bool operator==(const OperatorSourceDiagnostic&, const OperatorSourceDiagnostic&) = default;
};

struct ActionState
{
    bool available{};
    std::string reason{};
};

struct SettingsResult
{
    bool applied{};
    std::string error{};
};

using ApplyStationSettings = std::function<SettingsResult(const StationDraft&)>;

enum class OperatorPhase : std::uint8_t
{
    idle,
    opening,
    replaying,
    receiving,
    paused,
    stopping,
    completed,
    stopped,
    faulted,
    stop_retry
};

enum class ProviderState : std::uint8_t
{
    none,
    loading,
    file_input,
    replay_pair,
    native_audio,
    cleanup_pending
};

// Snapshot data owns its text and observations and survives unloading the DLLs.
// Activity retains decoded observations in delivery order across sources.
// Station is the currently applied setting; replay_station is its captured value
// for the displayed recording, including after EOF, Stop, or a later Apply.
struct OperatorSnapshot
{
    std::uint64_t revision{};
    OperatorPhase phase{OperatorPhase::idle};
    ProviderState providers{ProviderState::none};
    StationDraft station{};
    std::optional<StationDraft> replay_station{};
    std::optional<SessionStamp> session{};
    std::string input_name{};
    bool live_input{};
    bool ale_route_active{};
    std::string ale_route_status{};
    // Where the ALE station runs, for the ALE tab and the status bar: on this PC with its
    // Audio and Radio, or on an embedded modem, with the modem's connection state.
    bool station_on_modem{};
    std::string station_source{};
    std::string station_detail{};
    std::uint64_t ale_dropped_source_frames{};
    std::uint64_t ale_source_gap_events{};
    std::uint64_t processed_frames{};
    std::uint64_t dropped_observations{};
    std::uint64_t omitted_activity{};
    std::shared_ptr<const std::vector<AleRxObservation>> retained_activity{};
    std::vector<OperatorSourceDiagnostic> source_diagnostics{};
    ReceptionLogSnapshot reception_log{};
    std::optional<SessionStamp> restored_activity_session{};
    std::size_t restored_activity_count{};
    std::string reception_restore_warning{};
    std::string status{};
    std::string fault{};
    // PC capture/replay failures do not describe an embedded station.
    bool fault_is_local_input{};
    std::array<ActionState, operator_action_count> actions{};
    ActionState apply_settings{};
    std::string station_settings_warning{};
    // Whether the link inactivity timeout can be changed, and why not when it
    // cannot: the station holds no settings record yet, or it is a modem whose
    // firmware has no such setting.
    ActionState link_timeout{false, "Apply a channel plan first. The link timeout is saved with the station's settings."};

    // True for a row restored from the saved reception log at start. Those rows
    // carry one session stamp this PC issued for the restore, and every other
    // row carries another PC-issued stamp: a modem's own input number never
    // stands in as one (reception_intake.hpp), so no new reception can match.
    [[nodiscard]] bool is_saved_reception(const AleRxObservation& observation) const noexcept
    {
        return restored_activity_session == observation.session;
    }

    [[nodiscard]] std::span<const AleRxObservation> activity() const noexcept
    {
        return retained_activity ? std::span<const AleRxObservation>{*retained_activity} : std::span<const AleRxObservation>{};
    }

    [[nodiscard]] const ActionState& action(OperatorAction action) const noexcept { return actions[static_cast<std::size_t>(action)]; }
};

} // namespace modem_app::terminal
