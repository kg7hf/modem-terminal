/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/received_frame.hpp"
#include "shared/ale/station_types.hpp"
#include "shared/host/host_session.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace modem_app
{

struct AleReceivePolicy
{
    bool receive_only{true};
    bool automatic_replies{};
    bool automatic_sounding{};
};

struct AleReceiveProfileDraft
{
    std::string_view own_address{};
    AleSourceKind source{};
    std::string_view input_identity{};
    std::string_view channel_identity{};
    std::optional<std::uint64_t> declared_frequency_hz{};
    AleReceivePolicy policy{};
};

struct AleReceiveProfile
{
    AleAddressText own_address{};
    AleSourceKind source{};
    AleInputIdentity input_identity{};
    AleChannelIdentity channel_identity{};
    std::optional<std::uint64_t> declared_frequency_hz{};
    AleReceivePolicy policy{};
    AleConfigurationGeneration generation{};
};

// A pure draft check shared by Settings and the stopped-only apply boundary.
[[nodiscard]] Status validate_ale_receive_profile(const AleReceiveProfileDraft& draft) noexcept;

struct AleObservationView
{
    AleObservationKind kind{};
    AleSamplePosition position{};
    std::string_view origin_address{};
    std::string_view destination_address{};
    std::optional<std::uint64_t> confirmed_frequency_hz{};
    AleObservationOrigin origin{};
    // Present for received frames. The service copies the complete detail before returning.
    const AleReceivedFrameDetails* frame{};
    std::string_view confirmed_channel_identity{};
    std::uint64_t capture_tag{};
};

struct AleControlEvent
{
    HostSessionEvent event{};
    AleConfigurationGeneration generation{};
};

// Keep outcomes correlated across start, stop, and successive replay sessions.
[[nodiscard]] inline bool matches_ale_control_outcome(HostRequestToken token, const AleControlEvent& outcome) noexcept
{
    if (token != outcome.event.token)
    {
        return false;
    }

    switch (outcome.event.kind)
    {
    case HostSessionEventKind::completed:
    case HostSessionEventKind::cancelled:
    case HostSessionEventKind::failed:
    case HostSessionEventKind::faulted:
    case HostSessionEventKind::retry_required:
        return true;

    default:
        return false;
    }
}

struct AleReceiveCapabilities
{
    Status decoder{StatusCode::unavailable, "ALE decoder is not integrated"};
    Status transmit{StatusCode::unavailable, "Receive-only ALE service prohibits transmission"};
};

struct AleReceiveSnapshot
{
    HostSessionSnapshot session{};
    AleReceiveProfile profile{};
    AleReceiveCapabilities capabilities{};
    std::uint64_t dropped_observations{};
};

enum class AleTransmitAction : std::uint8_t
{
    call,
    sound_tis,
    sound_twas,
    reply,
    send_message,
    retry,
    terminate,
    stop_transmit
};

class AleObservationSink
{
public:
    AleObservationSink(const AleObservationSink&) = delete;
    AleObservationSink& operator=(const AleObservationSink&) = delete;
    AleObservationSink(AleObservationSink&&) = delete;
    AleObservationSink& operator=(AleObservationSink&&) = delete;

    // Exactly one producer per service. Views need remain valid only for the call.
    [[nodiscard]] virtual Status publish(AleReceiveEpoch epoch, const AleObservationView& observation) noexcept = 0;

protected:
    AleObservationSink() noexcept = default;
    ~AleObservationSink() = default;
};

class AleReceiveInput
{
public:
    AleReceiveInput(const AleReceiveInput&) = delete;
    AleReceiveInput& operator=(const AleReceiveInput&) = delete;
    AleReceiveInput(AleReceiveInput&&) = delete;
    AleReceiveInput& operator=(AleReceiveInput&&) = delete;

    [[nodiscard]] virtual Status decoder_status() const noexcept { return {StatusCode::unavailable, "ALE decoder is not integrated"}; }

    // The adapter owns sample storage and processing and may publish once startup
    // has committed. The profile is borrowed until successful Stop. At most one
    // producer publishes, even if the driver has several callback threads.
    // As for Stop, returned Status messages have static lifetime.
    [[nodiscard]] virtual Status start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept = 0;

    // Control owner only. Idempotent even after partial startup. Success proves
    // resources returned and all producer calls quiesced. Failure retains
    // ownership and allows explicit retry. Status messages have static lifetime.
    [[nodiscard]] virtual Status stop_and_drain() noexcept = 0;

protected:
    AleReceiveInput() noexcept = default;
    ~AleReceiveInput() = default;
};

// One owner serializes all control, snapshot and polling calls. Input and clock
// outlive the service and cannot reenter its owner calls. The only concurrent
// entry is publish() through the input's single producer. It never allocates,
// waits for the control owner, or lends the caller's storage to the event queue.
// Stop and drain the input before destroying the service. Consume control
// outcomes before discarding the service if the caller still needs those results.
class AleReceiveService final : private AleObservationSink
{
public:
    static constexpr std::size_t observation_capacity = 16U;

    AleReceiveService(AleReceiveInput& input, const AleReceiveClock& clock) noexcept;
    ~AleReceiveService() noexcept;
    AleReceiveService(const AleReceiveService&) = delete;
    AleReceiveService& operator=(const AleReceiveService&) = delete;
    AleReceiveService(AleReceiveService&&) = delete;
    AleReceiveService& operator=(AleReceiveService&&) = delete;

    [[nodiscard]] Result<AleConfigurationGeneration> apply_profile(const AleReceiveProfileDraft& draft) noexcept;
    // Every admitted start has a fresh session; outcome is polled separately.
    [[nodiscard]] Result<HostRequestToken> start(HostRequestId request) noexcept;
    [[nodiscard]] Result<HostRequestToken> stop(HostRequestToken request) noexcept;
    [[nodiscard]] Status retry_stop(HostRequestToken request) noexcept;
    [[nodiscard]] Status request_transmit(AleTransmitAction action) const noexcept;

    [[nodiscard]] AleReceiveSnapshot snapshot() const noexcept;
    [[nodiscard]] bool can_destroy() const noexcept;
    [[nodiscard]] Result<AleControlEvent> poll_control_event() noexcept;
    [[nodiscard]] bool has_pending_observations() const noexcept;
    [[nodiscard]] Result<AleReceiveObservation> poll_observation() noexcept;

private:
    [[nodiscard]] Status publish(AleReceiveEpoch epoch, const AleObservationView& observation) noexcept override;
    void execute_stop(HostRequestToken request) noexcept;

    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);

    AleReceiveInput& mInput;
    const AleReceiveClock& mClock;
    HostSessionModel mSession;
    AleReceiveProfile mProfile{};
    AleReceiveEpoch mProducerEpoch{};
    std::uint64_t mProducerSequence{};
    std::atomic<bool> mAcceptingObservations{};
    std::array<AleReceiveObservation, observation_capacity> mObservations{};
    std::atomic<std::uint64_t> mWritten{};
    std::atomic<std::uint64_t> mRead{};
    std::atomic<std::uint64_t> mDropped{};
};

} // namespace modem_app
