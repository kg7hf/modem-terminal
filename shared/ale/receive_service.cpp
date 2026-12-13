/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/receive_service.hpp"

#include <algorithm>
#include <limits>
#include <type_traits>

namespace modem_app
{

static constexpr std::string_view ale_family_id = "m141ale";
static constexpr std::string_view ale_receive_mode = "2g-receive";
static constexpr std::array ale_receive_modes{HostModeDescriptor{ale_receive_mode, "2G receive"}};
static constexpr std::array ale_catalog{HostModuleDescriptor{ale_family_id, "M141 ALE", HostModuleAvailability::built_in, "Receive service", "ALE receive service binding", ale_receive_modes}};
static constexpr AleReceiveCapabilities ale_capabilities{};

static_assert(std::is_trivially_copyable_v<AleReceiveObservation>);

[[nodiscard]] static bool text_fits(std::string_view text, std::size_t capacity) noexcept
{
    return text.size() < capacity && text.find('\0') == std::string_view::npos;
}

[[nodiscard]] static bool is_individual_address(std::string_view address) noexcept
{
    return !address.empty() && text_fits(address, AleAddressText{}.size()) &&
           std::ranges::all_of(address, [](char character) noexcept { return (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9'); });
}

static void check_session_result(Status status) noexcept
{
    if (!status.is_ok())
    {
        ::modem::common::critical_error(status);
    }
}

AleReceiveService::AleReceiveService(AleReceiveInput& input, const AleReceiveClock& clock) noexcept : mInput{input}, mClock{clock}, mSession{ale_catalog} {}

AleReceiveService::~AleReceiveService() noexcept
{
    if (!can_destroy())
    {
        ::modem::common::critical_error({StatusCode::busy, "Stop and drain ALE input before destroying its observation sink"});
    }
}

Status validate_ale_receive_profile(const AleReceiveProfileDraft& draft) noexcept
{
    if (!draft.policy.receive_only || draft.policy.automatic_replies || draft.policy.automatic_sounding)
    {
        return ale_capabilities.transmit;
    }

    if (!is_individual_address(draft.own_address) || draft.input_identity.empty() || !text_fits(draft.input_identity, ale_input_identity_capacity) || draft.channel_identity.empty() ||
        !text_fits(draft.channel_identity, ale_channel_identity_capacity) || draft.declared_frequency_hz == 0U || (draft.source != AleSourceKind::live && draft.source != AleSourceKind::replay))
    {
        return {StatusCode::invalid_configuration, "Invalid ALE address, source, input, channel or declared frequency"};
    }

    return Status::success();
}

// 50K view: Validate and copy one stopped configuration as a unit.
// Detailed view: Control records borrow their generation from the active
// profile, so require their queue to drain before replacing it. Observations own
// their full epoch and metadata and may remain queued across profile changes.
// 5th-grade view: Keep the old settings until every new setting is valid.
Result<AleConfigurationGeneration> AleReceiveService::apply_profile(const AleReceiveProfileDraft& draft) noexcept
{
    if (!can_destroy() || mSession.snapshot().queued_events != 0U)
    {
        return Status{StatusCode::busy, "Stop input and drain control outcomes before applying an ALE profile"};
    }

    const auto validated = validate_ale_receive_profile(draft);
    if (!validated.is_ok())
    {
        return validated;
    }

    if (mProfile.generation == std::numeric_limits<AleConfigurationGeneration>::max())
    {
        return Status{StatusCode::unavailable, "ALE configuration generations exhausted"};
    }

    AleReceiveProfile next{};
    std::ranges::copy(draft.own_address, next.own_address.begin());
    std::ranges::copy(draft.input_identity, next.input_identity.begin());
    std::ranges::copy(draft.channel_identity, next.channel_identity.begin());
    next.source = draft.source;
    next.declared_frequency_hz = draft.declared_frequency_hz;
    next.generation = mProfile.generation + 1U;

    const auto configured = mSession.configure(ale_family_id, ale_receive_mode);
    if (!configured)
    {
        return configured.error();
    }

    mProfile = next;
    return mProfile.generation;
}

// 50K view: Bind the receive input to one new session and return its admission.
// Detailed view: The model reserves completion before any backend call. Publish
// the immutable epoch before the producer can start. Roll back even a partially
// acquired input on failure and retain ownership if that rollback fails.
// 5th-grade view: Give each run a fresh ticket and tell the owner how it opened.
Result<HostRequestToken> AleReceiveService::start(HostRequestId request) noexcept
{
    if (mProfile.generation == 0U || !can_destroy())
    {
        return Status{StatusCode::unavailable, "Apply an ALE profile and stop existing input before starting"};
    }

    if (request == 0U || request == std::numeric_limits<HostRequestId>::max())
    {
        return Status{StatusCode::invalid_argument, "Start request must leave a nonzero request ID for Stop"};
    }

    const auto state = mSession.snapshot();
    auto session = state.configured_session;
    if (state.phase != HostSessionPhase::configured)
    {
        const auto configured = mSession.configure(ale_family_id, ale_receive_mode);
        if (!configured)
        {
            return configured.error();
        }

        session = configured.value();
    }

    const auto admitted = mSession.request_start(session, request);
    if (!admitted)
    {
        return admitted.error();
    }

    const auto work = mSession.take_work();
    const auto token = admitted.value();
    if (!work || work.value().token != token || work.value().operation != HostSessionOperation::start)
    {
        ::modem::common::critical_error({StatusCode::internal_error, "Admitted ALE Start is missing from the control queue"});
    }

    mProducerEpoch = {session, mProfile.generation};
    mProducerSequence = 0U;
    mAcceptingObservations.store(true, std::memory_order_release);
    const auto started = mInput.start(mProfile, mProducerEpoch, *this);
    if (started.is_ok())
    {
        check_session_result(mSession.complete(token, HostSessionEventKind::completed));
    }
    else
    {
        mAcceptingObservations.store(false, std::memory_order_release);
        const auto rolled_back = mInput.stop_and_drain();
        check_session_result(mSession.complete(token, HostSessionEventKind::failed, rolled_back.is_ok() ? started : rolled_back, !rolled_back.is_ok()));
    }

    return token;
}

Result<HostRequestToken> AleReceiveService::stop(HostRequestToken request) noexcept
{
    const auto admitted = mSession.request_stop(request.session, request.request);
    if (!admitted)
    {
        return admitted.error();
    }

    execute_stop(admitted.value());
    return admitted;
}

Status AleReceiveService::retry_stop(HostRequestToken request) noexcept
{
    const auto state = mSession.snapshot();
    if (!state.stop_retry_required || state.stop_request != request)
    {
        return {StatusCode::invalid_argument, "No failed ALE Stop with this correlation ID"};
    }

    // The outstanding Stop reserves its completion; an attempted retry also
    // needs room for both retrying and a possible new retry-required event.
    constexpr auto retry_event_limit = HostSessionModel::event_capacity - 3U;
    if (state.queued_events > retry_event_limit)
    {
        return {StatusCode::busy, "Drain control events before retrying ALE Stop"};
    }

    const auto admitted = mSession.retry_stop(request);
    if (!admitted.is_ok())
    {
        return admitted;
    }

    execute_stop(request);
    return Status::success();
}

void AleReceiveService::execute_stop(HostRequestToken request) noexcept
{
    const auto work = mSession.take_work();
    if (!work || work.value().token != request || work.value().operation != HostSessionOperation::stop)
    {
        ::modem::common::critical_error({StatusCode::internal_error, "Admitted ALE Stop is missing from the control queue"});
    }

    const auto stopped = mInput.stop_and_drain();
    if (!stopped.is_ok())
    {
        check_session_result(mSession.report_stop_failure(request, stopped));
        return;
    }

    mAcceptingObservations.store(false, std::memory_order_release);
    check_session_result(mSession.complete(request, HostSessionEventKind::completed));
}

Status AleReceiveService::request_transmit(AleTransmitAction) const noexcept
{
    return ale_capabilities.transmit;
}

AleReceiveSnapshot AleReceiveService::snapshot() const noexcept
{
    const AleReceiveCapabilities capabilities{mInput.decoder_status(), ale_capabilities.transmit};
    return {mSession.snapshot(), mProfile, capabilities, mDropped.load(std::memory_order_relaxed)};
}

bool AleReceiveService::can_destroy() const noexcept
{
    return mSession.can_destroy();
}

Result<AleControlEvent> AleReceiveService::poll_control_event() noexcept
{
    const auto event = mSession.poll_event();
    if (!event)
    {
        return event.error();
    }

    return AleControlEvent{event.value(), mProfile.generation};
}

// 50K view: The producer publishes one owned observation without waiting.
// Detailed view: The consumer releases a slot only after copying it. If no
// slot is available, drop that observation and keep its sequence gap and count.
// 5th-grade view: Copy into the next free slot or count one missed observation.
Status AleReceiveService::publish(AleReceiveEpoch epoch, const AleObservationView& observation) noexcept
{
    if (!mAcceptingObservations.load(std::memory_order_acquire) || epoch != mProducerEpoch)
    {
        return {StatusCode::invalid_argument, "Stale or inactive ALE observation epoch"};
    }

    if (!text_fits(observation.origin_address, AleAddressText{}.size()) || !text_fits(observation.destination_address, AleAddressText{}.size()) || observation.confirmed_frequency_hz == 0U ||
        (observation.confirmed_frequency_hz && mProfile.source == AleSourceKind::replay) || !text_fits(observation.confirmed_channel_identity, ale_channel_identity_capacity) ||
        (observation.capture_tag != 0U && (!observation.confirmed_frequency_hz || observation.confirmed_channel_identity.empty())))
    {
        return {StatusCode::invalid_argument, "Invalid ALE observation identity or confirmed frequency"};
    }

    const auto written = mWritten.load(std::memory_order_relaxed);
    ++mProducerSequence;
    if (written - mRead.load(std::memory_order_acquire) >= observation_capacity)
    {
        mDropped.fetch_add(1U, std::memory_order_relaxed);
        return {StatusCode::busy, "ALE observation queue full"};
    }

    auto& event = mObservations.at(written % observation_capacity);
    event = {};
    event.epoch = epoch;
    event.sequence = mProducerSequence;
    event.kind = observation.kind;
    event.origin = observation.origin;
    event.source = mProfile.source;
    event.position = observation.position;
    event.time = mClock.now();
    event.own_address = mProfile.own_address;
    std::ranges::copy(observation.origin_address, event.origin_address.begin());
    std::ranges::copy(observation.destination_address, event.destination_address.begin());
    event.input_identity = mProfile.input_identity;
    event.channel_identity = mProfile.channel_identity;
    event.declared_frequency_hz = mProfile.declared_frequency_hz;
    event.confirmed_frequency_hz = observation.confirmed_frequency_hz;
    event.capture_tag = observation.capture_tag;
    if (!observation.confirmed_channel_identity.empty())
    {
        event.channel_identity.fill('\0');
        std::ranges::copy(observation.confirmed_channel_identity, event.channel_identity.begin());
        event.declared_frequency_hz = std::nullopt;
    }

    if (observation.frame != nullptr)
    {
        event.frame = *observation.frame;
    }

    mWritten.store(written + 1U, std::memory_order_release);
    return Status::success();
}

bool AleReceiveService::has_pending_observations() const noexcept
{
    const auto read = mRead.load(std::memory_order_relaxed);
    return read != mWritten.load(std::memory_order_acquire);
}

Result<AleReceiveObservation> AleReceiveService::poll_observation() noexcept
{
    const auto read = mRead.load(std::memory_order_relaxed);
    if (read == mWritten.load(std::memory_order_acquire))
    {
        return Status{StatusCode::unavailable, "No queued ALE observation"};
    }

    const auto event = mObservations.at(read % observation_capacity);
    mRead.store(read + 1U, std::memory_order_release);
    return event;
}

} // namespace modem_app
