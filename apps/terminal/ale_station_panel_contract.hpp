/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace modem_app::terminal
{

inline constexpr std::size_t station_channel_capacity = 32U;
inline constexpr std::size_t station_group_capacity = 16U;

struct StationChannel
{
    std::string id;
    std::string name;
    std::uint64_t frequency_hz{};
    bool transmit_allowed{};
    friend bool operator==(const StationChannel&, const StationChannel&) = default;
};

struct StationScanGroup
{
    std::string id;
    std::string name;
    std::vector<std::string> channel_ids; // Ordered references to catalog IDs.
    std::uint32_t dwell_ms{1200U};
    bool transmit_allowed{};
    bool sounding_allowed{};
    friend bool operator==(const StationScanGroup&, const StationScanGroup&) = default;
};

struct StationPlanDraft
{
    std::vector<StationChannel> channels;
    std::vector<StationScanGroup> groups;
    std::string selected_group_id; // Empty means no operating group selected.
    std::optional<std::uint64_t> parked_vfo_b_hz; // Station policy; applied only by Scan.
    friend bool operator==(const StationPlanDraft&, const StationPlanDraft&) = default;
};

enum class StationPlanPhase : std::uint8_t
{
    unavailable, missing, loaded, pending, saved, applied, failed
};

struct StationPlanPersistence
{
    StationPlanPhase phase{StationPlanPhase::unavailable};
    std::string detail{};

    friend bool operator==(const StationPlanPersistence&, const StationPlanPersistence&) = default;
};

enum class StationScanAction : std::uint8_t
{
    start, hold, resume, stop
};

enum class StationSounding : std::uint8_t
{
    twas, tis
};

enum class StationScanPhase : std::uint8_t
{
    stopped, tuning, settling, scanning, signal_hold, manual_hold, faulted
};

enum class StationLinkPhase : std::uint8_t
{
    idle, calling, waiting_for_response, responding, waiting_for_ack, linked, retiring, faulted
};

enum class StationMessagePhase : std::uint8_t
{
    idle, pending, cancelling, transmitted, failed, cancelled
};

enum class StationAction : std::uint8_t
{
    configure_channels, scan_start, scan_hold, scan_resume, scan_stop, arm_transmit, disarm_transmit,
    sound_twas, sound_tis, call, unlink, call_with_message, send_message, count
};

struct StationActionState
{
    bool available{};
    std::string reason;
};

struct StationCommandResult
{
    ModuleStatus status{ModuleStatus::unavailable};
    std::string detail;
};

struct StationPeerLqa
{
    std::optional<std::uint8_t> ber_code;
    std::optional<std::uint8_t> sinad_db;
    std::optional<std::uint8_t> multipath_ms;
};

struct StationPanelSnapshot
{
    std::uint64_t revision{};
    std::uint64_t command_scope{};
    StationPlanDraft plan;
    StationPlanPersistence plan_persistence{};
    std::optional<std::size_t> current_channel; // Index into plan.channels.
    std::optional<std::uint64_t> confirmed_frequency_hz;
    StationScanPhase scan{StationScanPhase::stopped};
    StationLinkPhase link{StationLinkPhase::idle};
    bool transmit_armed{}; // Remembered global TX permission, not operational readiness.
    bool transmit_cleanup_pending{}; // Disable TX remains available to retry checked cleanup.
    std::string peer;
    std::optional<StationPeerLqa> peer_lqa;
    std::string detail;
    std::string transmit_permission_fault;
    std::array<StationActionState, static_cast<std::size_t>(StationAction::count)> actions;
    StationMessagePhase message{StationMessagePhase::idle};
};

class StationPanelCommands
{
public:
    // The worker owns copied command data. Admission does not imply completion.
    // Selection-affecting operations validate the copied scope again before acting.
    virtual StationCommandResult configure_channels(const StationPlanDraft& plan) = 0;
    virtual StationCommandResult scan(StationScanAction action) = 0;
    virtual StationCommandResult set_transmit_enabled(bool enabled) = 0;
    virtual StationCommandResult sound(std::uint64_t scope, StationSounding kind) = 0;
    virtual StationCommandResult call(std::uint64_t scope, std::string_view peer, bool request_lqa) = 0;
    virtual StationCommandResult unlink(std::uint64_t scope) = 0;
    // Starts a new individual call with AMD and no directed LQA request.
    virtual StationCommandResult call_with_message(std::uint64_t scope, std::string_view peer, std::string_view text) = 0;
    // Sends AMD to the already linked individual peer on the current scope.
    virtual StationCommandResult send_message(std::uint64_t scope, std::string_view peer, std::string_view text) = 0;

protected:
    ~StationPanelCommands() = default;
};

} // namespace modem_app::terminal
