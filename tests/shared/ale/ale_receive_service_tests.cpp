/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/receive_service.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <string_view>
#include <thread>

namespace modem_test
{

using modem_app::AleConfigurationGeneration;
using modem_app::AleObservationKind;
using modem_app::AleObservationOrigin;
using modem_app::AleObservationSink;
using modem_app::AleObservationTime;
using modem_app::AleObservationView;
using modem_app::AleReceiveClock;
using modem_app::AleReceiveEpoch;
using modem_app::AleReceiveInput;
using modem_app::AleReceiveProfile;
using modem_app::AleReceiveProfileDraft;
using modem_app::AleReceiveService;
using modem_app::AleSourceKind;
using modem_app::AleTransmitAction;
using modem_app::HostRequestToken;
using modem_app::HostSessionEventKind;
using modem_app::HostSessionModel;
using modem_app::HostSessionOperation;
using modem_app::HostSessionPhase;
using modem_app::Status;
using modem_app::StatusCode;

class FakeClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return time; }

    AleObservationTime time{};
};

class FakeInput final : public AleReceiveInput
{
public:
    [[nodiscard]] Status start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept override
    {
        ++starts;
        active_profile = &profile;
        active_sink = &sink;
        active_epoch = epoch;
        if (fail_start)
        {
            return {StatusCode::io_error, "Fake input start failed after acquisition"};
        }

        if (publish_on_start)
        {
            published_on_start = emit({AleObservationKind::sounding, {1U, 20U}, "HEARD", ""});
        }

        return Status::success();
    }

    [[nodiscard]] Status stop_and_drain() noexcept override
    {
        ++stops;
        if (fail_stop)
        {
            return {StatusCode::io_error, "Fake input stop failed before release"};
        }

        if (worker.joinable())
        {
            worker.request_stop();
            worker.join();
        }

        if (publish_on_stop)
        {
            published_on_stop = emit({AleObservationKind::partial_frame, {1U, 300U}, "LAST", ""});
        }

        active_profile = nullptr;
        active_sink = nullptr;
        return Status::success();
    }

    [[nodiscard]] Status emit(const AleObservationView& observation) const noexcept { return active_sink->publish(active_epoch, observation); }

    const AleReceiveProfile* active_profile{};
    AleObservationSink* active_sink{};
    AleReceiveEpoch active_epoch{};
    Status published_on_start{};
    Status published_on_stop{};
    std::size_t starts{};
    std::size_t stops{};
    bool fail_start{};
    bool fail_stop{};
    bool publish_on_start{};
    bool publish_on_stop{};
    std::jthread worker{};
};

static constexpr AleReceiveProfileDraft replay_profile{"FIELDSTATION012", AleSourceKind::replay, "segment.wav", "management", 7'102'000U};

static HostRequestToken start(AleReceiveService& service)
{
    const auto started = service.start(1U);
    REQUIRE(started.has_value());
    return started.value();
}

static void check_control(AleReceiveService& service, HostRequestToken token, HostSessionOperation operation, HostSessionEventKind kind, AleConfigurationGeneration generation)
{
    const auto outcome = service.poll_control_event();
    REQUIRE(outcome.has_value());
    CHECK(outcome.value().event.token == token);
    CHECK(outcome.value().event.operation == operation);
    CHECK(outcome.value().event.kind == kind);
    CHECK(outcome.value().generation == generation);
}

TEST_CASE("ALE can bind its receive adapter without enabling the terminal catalog", "[ale-terminal][ale-p00]")
{
    HostSessionModel terminal;
    CHECK(terminal.configure("m141ale", "2g-receive").error().code == StatusCode::unavailable);
    HostSessionModel empty{std::span<const modem_app::HostModuleDescriptor>{}};
    CHECK(empty.snapshot().selected_family.empty());
    CHECK(empty.configure("m110a", "600S").error().code == StatusCode::invalid_argument);

    FakeInput input;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    CHECK(service.snapshot().session.selected_family == "m141ale");
    CHECK(service.snapshot().session.configured_mode == "2g-receive");
}

TEST_CASE("ALE Start and Stop carry a request token and drain the receive producer", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    input.publish_on_start = true;
    input.publish_on_stop = true;
    const FakeClock clock;
    {
        AleReceiveService service{input, clock};
        CHECK(service.can_destroy());
        CHECK(service.start(1U).error().code == StatusCode::unavailable);
        CHECK(service.stop({1U, 1U}).error().code == StatusCode::unavailable);
        REQUIRE(service.apply_profile(replay_profile).has_value());
        CHECK(service.start(0U).error().code == StatusCode::invalid_argument);
        const auto started = start(service);
        CHECK(input.starts == 1U);
        CHECK(input.published_on_start.is_ok());
        CHECK_FALSE(service.can_destroy());
        CHECK(service.snapshot().session.active_family == "m141ale");
        CHECK(service.snapshot().session.active_mode == "2g-receive");
        CHECK(service.start(2U).error().code == StatusCode::unavailable);

        const HostRequestToken stop{started.session, 2U};
        REQUIRE(service.stop(stop).has_value());
        CHECK(input.published_on_stop.is_ok());
        CHECK(service.can_destroy());
        CHECK(service.snapshot().session.phase == HostSessionPhase::stopped);
        CHECK(service.stop(stop).error().code == StatusCode::unavailable);
        check_control(service, started, HostSessionOperation::start, HostSessionEventKind::admitted, 1U);
        check_control(service, started, HostSessionOperation::start, HostSessionEventKind::completed, 1U);
        check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::admitted, 1U);
        check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::completed, 1U);
        CHECK(service.poll_control_event().error().code == StatusCode::unavailable);
        const auto first = service.poll_observation();
        REQUIRE(first.has_value());
        CHECK(first.value().position.sample_index == 20U);
        const auto last = service.poll_observation();
        REQUIRE(last.has_value());
        CHECK(last.value().position.sample_index == 300U);
        CHECK(service.poll_observation().error().code == StatusCode::unavailable);
    }

    CHECK(input.stops == 1U);
    CHECK(input.active_sink == nullptr);
    CHECK(input.active_profile == nullptr);
}

TEST_CASE("ALE failed Start rolls back partial input acquisition", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    input.fail_start = true;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    const auto request = start(service);
    CHECK(input.stops == 1U);
    CHECK(input.active_sink == nullptr);
    CHECK(service.can_destroy());
    CHECK(service.snapshot().session.phase == HostSessionPhase::faulted);
    CHECK(service.snapshot().session.last_error.code == StatusCode::io_error);
    check_control(service, request, HostSessionOperation::start, HostSessionEventKind::admitted, 1U);
    check_control(service, request, HostSessionOperation::start, HostSessionEventKind::failed, 1U);
    input.fail_start = false;
    const auto restarted = start(service);
    CHECK(restarted.session != request.session);
    REQUIRE(service.stop({restarted.session, 2U}).has_value());
}

TEST_CASE("ALE keeps input ownership when failed Start rollback also fails", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    input.fail_start = true;
    input.fail_stop = true;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    const auto request = start(service);
    CHECK(service.snapshot().session.phase == HostSessionPhase::faulted);
    CHECK(service.snapshot().session.resources_retained);
    CHECK_FALSE(service.can_destroy());
    CHECK(input.active_sink != nullptr);
    CHECK(input.emit({}).code == StatusCode::invalid_argument);
    input.fail_stop = false;
    REQUIRE(service.stop({request.session, 2U}).has_value());
    CHECK(service.can_destroy());
    CHECK(input.active_sink == nullptr);
}

TEST_CASE("ALE failed Stop remains outstanding until a correlated retry drains input", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    input.fail_stop = true;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    const auto started = start(service);
    const HostRequestToken stop{started.session, 2U};
    REQUIRE(service.stop(stop).has_value());

    CHECK_FALSE(service.can_destroy());
    CHECK(service.snapshot().session.stop_retry_required);
    CHECK(service.snapshot().session.stop_request == stop);
    CHECK(input.active_sink != nullptr);
    CHECK(service.apply_profile(replay_profile).error().code == StatusCode::busy);
    CHECK(service.retry_stop({started.session, 3U}).code == StatusCode::invalid_argument);
    CHECK(service.stop({started.session, 3U}).error().code == StatusCode::unavailable);
    check_control(service, started, HostSessionOperation::start, HostSessionEventKind::admitted, 1U);
    check_control(service, started, HostSessionOperation::start, HostSessionEventKind::completed, 1U);
    check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::admitted, 1U);
    check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::retry_required, 1U);

    input.fail_stop = false;
    REQUIRE(service.retry_stop(stop).is_ok());
    CHECK(input.stops == 2U);
    CHECK(input.active_sink == nullptr);
    CHECK(service.can_destroy());
    check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::retrying, 1U);
    check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::completed, 1U);
}

TEST_CASE("ALE profile applies atomically only after input and old control results drain", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    const auto before = service.snapshot();
    auto draft = replay_profile;
    draft.input_identity = "changed.wav";
    draft.own_address = "BAD*";
    CHECK(service.apply_profile(draft).error().code == StatusCode::invalid_configuration);
    draft.own_address = "NORTH";
    draft.declared_frequency_hz = 0U;
    CHECK(service.apply_profile(draft).error().code == StatusCode::invalid_configuration);
    draft.declared_frequency_hz = 14'109'000U;
    CHECK(service.snapshot().profile.generation == before.profile.generation);
    CHECK(service.snapshot().profile.input_identity == before.profile.input_identity);
    CHECK(service.snapshot().session.configured_session == before.session.configured_session);

    const auto started = start(service);
    CHECK(service.apply_profile(draft).error().code == StatusCode::busy);
    const HostRequestToken stop{started.session, 2U};
    REQUIRE(service.stop(stop).has_value());
    CHECK(service.apply_profile(draft).error().code == StatusCode::busy);
    CHECK(service.snapshot().profile.generation == before.profile.generation);
    check_control(service, started, HostSessionOperation::start, HostSessionEventKind::admitted, 1U);
    check_control(service, started, HostSessionOperation::start, HostSessionEventKind::completed, 1U);
    check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::admitted, 1U);
    check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::completed, 1U);
    const auto applied = service.apply_profile(draft);
    REQUIRE(applied.has_value());
    CHECK(applied.value() == 2U);
    CHECK(std::string_view{service.snapshot().profile.own_address.data()} == "NORTH");
    CHECK(std::string_view{before.profile.own_address.data()} == replay_profile.own_address);
    CHECK(input.starts == 1U);
}

TEST_CASE("ALE copies observation and profile fields and rejects stale epochs after restart", "[ale-terminal][ale-p00]")
{
    using namespace std::chrono_literals;
    FakeInput input;
    FakeClock clock;
    clock.time = {std::chrono::steady_clock::time_point{15ms}, std::chrono::system_clock::time_point{30ms}};
    AleReceiveService service{input, clock};
    auto draft = replay_profile;
    std::array input_name{'r', 'x', '1'};
    draft.input_identity = {input_name.data(), input_name.size()};
    REQUIRE(service.apply_profile(draft).has_value());
    input_name.fill('x');
    const auto old = start(service);
    const auto epoch = input.active_epoch;
    const auto sink = input.active_sink;
    std::array origin{'A', 'B', 'C'};
    AleObservationView observation{AleObservationKind::sounding, {2U, 91U}, {origin.data(), origin.size()}, "DEST"};
    REQUIRE(input.emit(observation).is_ok());
    origin.fill('Z');
    REQUIRE(service.stop({old.session, 2U}).has_value());
    CHECK(sink->publish(epoch, observation).code == StatusCode::invalid_argument);
    for (std::size_t event = 0U; event < 4U; ++event)
    {
        REQUIRE(service.poll_control_event().has_value());
    }

    draft.input_identity = "receiver";
    draft.source = AleSourceKind::live;
    REQUIRE(service.apply_profile(draft).has_value());
    const auto current = start(service);
    CHECK(service.stop({old.session, 3U}).error().code == StatusCode::invalid_argument);
    CHECK(sink->publish(epoch, observation).code == StatusCode::invalid_argument);
    CHECK(sink->publish({current.session, epoch.generation}, observation).code == StatusCode::invalid_argument);
    observation.confirmed_frequency_hz = 14'109'000U;
    REQUIRE(input.emit(observation).is_ok());
    REQUIRE(service.stop({current.session, 2U}).has_value());

    const auto old_event = service.poll_observation();
    REQUIRE(old_event.has_value());
    CHECK(old_event.value().epoch == epoch);
    CHECK(old_event.value().sequence == 1U);
    CHECK(old_event.value().origin == AleObservationOrigin::injected);
    CHECK(old_event.value().source == AleSourceKind::replay);
    CHECK(old_event.value().position.segment == 2U);
    CHECK(old_event.value().position.sample_index == 91U);
    CHECK(old_event.value().time.monotonic == clock.time.monotonic);
    CHECK(old_event.value().time.utc == clock.time.utc);
    CHECK(std::string_view{old_event.value().origin_address.data()} == "ABC");
    CHECK(std::string_view{old_event.value().destination_address.data()} == "DEST");
    CHECK(std::string_view{old_event.value().input_identity.data()} == "rx1");
    CHECK(old_event.value().declared_frequency_hz == replay_profile.declared_frequency_hz);
    CHECK_FALSE(old_event.value().confirmed_frequency_hz.has_value());
    const auto new_event = service.poll_observation();
    REQUIRE(new_event.has_value());
    CHECK(new_event.value().epoch == input.active_epoch);
    CHECK(new_event.value().sequence == 1U);
    CHECK(new_event.value().source == AleSourceKind::live);
    CHECK(new_event.value().confirmed_frequency_hz == 14'109'000U);
    CHECK(new_event.value().declared_frequency_hz == 7'102'000U);
}

TEST_CASE("ALE diagnostic overflow counts dropped records without waiting for the consumer", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    const auto started = start(service);
    constexpr std::size_t excess = 3U;
    constexpr std::size_t published = AleReceiveService::observation_capacity + excess;
    std::array<StatusCode, published> results{};
    std::jthread producer(
        [&]() noexcept
        {
            for (std::size_t sample = 0U; sample < results.size(); ++sample)
            {
                results.at(sample) = input.emit({AleObservationKind::sounding, {1U, sample}, "HEARD", ""}).code;
            }
        });
    producer.join();

    for (std::size_t event = 0U; event < AleReceiveService::observation_capacity; ++event)
    {
        CHECK(results.at(event) == StatusCode::ok);
        const auto result = service.poll_observation();
        REQUIRE(result.has_value());
        CHECK(result.value().sequence == event + 1U);
        CHECK(result.value().position.sample_index == event);
    }

    for (std::size_t event = AleReceiveService::observation_capacity; event < results.size(); ++event)
    {
        CHECK(results.at(event) == StatusCode::busy);
    }

    CHECK(service.snapshot().dropped_observations == excess);
    REQUIRE(input.emit({AleObservationKind::sounding, {1U, published}, "HEARD", ""}).is_ok());
    const auto recovered = service.poll_observation();
    REQUIRE(recovered.has_value());
    CHECK(recovered.value().sequence == published + 1U);
    REQUIRE(service.stop({started.session, 2U}).has_value());
    CHECK(service.snapshot().session.queued_events == 4U);
}

TEST_CASE("ALE control backpressure preserves admitted outcomes and reserves Stop", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    constexpr auto iterations = HostSessionModel::event_capacity / 4U - 1U;
    std::array<HostRequestToken, iterations> admitted{};
    for (auto& token : admitted)
    {
        token = start(service);
        REQUIRE(service.stop({token.session, 2U}).has_value());
    }

    CHECK(service.start(1U).error().code == StatusCode::busy);
    CHECK(input.starts == iterations);
    CHECK(service.apply_profile(replay_profile).error().code == StatusCode::busy);
    for (const auto token : admitted)
    {
        const HostRequestToken stop{token.session, 2U};
        check_control(service, token, HostSessionOperation::start, HostSessionEventKind::admitted, 1U);
        check_control(service, token, HostSessionOperation::start, HostSessionEventKind::completed, 1U);
        check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::admitted, 1U);
        check_control(service, stop, HostSessionOperation::stop, HostSessionEventKind::completed, 1U);
    }

    const auto restarted = start(service);
    REQUIRE(service.stop({restarted.session, 2U}).has_value());
}

TEST_CASE("ALE drains copied observations concurrently and joins the producer on Stop", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    const auto started = start(service);
    constexpr std::array addresses{"ONE", "TWO", "THREE", "FOUR"};
    constexpr std::size_t batches = AleReceiveService::observation_capacity;
    std::array<StatusCode, addresses.size() * batches> statuses{};
    Status final{};
    std::barrier batch_ready{2};
    input.worker = std::jthread(
        [&](const std::stop_token& stop) noexcept
        {
            for (std::size_t batch = 0U; batch < batches; ++batch)
            {
                for (std::size_t i = 0U; i < addresses.size(); ++i)
                {
                    const auto sample = batch * addresses.size() + i;
                    statuses.at(sample) = input.emit({AleObservationKind::call, {1U, sample}, addresses.at(i), "TARGET"}).code;
                }

                batch_ready.arrive_and_wait();
            }

            while (!stop.stop_requested())
            {
                std::this_thread::yield();
            }

            final = input.emit({AleObservationKind::partial_frame, {1U, statuses.size()}, "DRAINED", ""});
        });

    batch_ready.arrive_and_wait();
    for (std::size_t batch = 0U; batch < batches; ++batch)
    {
        // The producer may write the next batch while the owner copies this one.
        for (std::size_t i = 0U; i < addresses.size(); ++i)
        {
            const auto sample = batch * addresses.size() + i;
            const auto event = service.poll_observation();
            CHECK(event.has_value());
            if (event)
            {
                CHECK(event.value().sequence == sample + 1U);
                CHECK(event.value().position.sample_index == sample);
                CHECK(std::string_view{event.value().origin_address.data()} == addresses.at(i));
                CHECK(std::string_view{event.value().destination_address.data()} == "TARGET");
            }
        }

        if (batch + 1U < batches)
        {
            batch_ready.arrive_and_wait();
        }
    }

    REQUIRE(service.stop({started.session, 2U}).has_value());
    CHECK(service.can_destroy());
    CHECK_FALSE(input.worker.joinable());
    CHECK(final.is_ok());
    for (const auto status : statuses)
    {
        CHECK(status == StatusCode::ok);
    }

    const auto tail = service.poll_observation();
    REQUIRE(tail.has_value());
    CHECK(tail.value().sequence == statuses.size() + 1U);
    CHECK(std::string_view{tail.value().origin_address.data()} == "DRAINED");
    CHECK(service.poll_observation().error().code == StatusCode::unavailable);
}

TEST_CASE("ALE refuses Stop retry before invoking input when control events are full", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    input.fail_stop = true;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(replay_profile).has_value());
    const auto started = start(service);
    const HostRequestToken stop{started.session, 2U};
    REQUIRE(service.stop(stop).has_value());
    while (service.snapshot().session.queued_events < HostSessionModel::event_capacity - 2U)
    {
        REQUIRE(service.retry_stop(stop).is_ok());
    }

    const auto stop_calls = input.stops;
    CHECK(service.retry_stop(stop).code == StatusCode::busy);
    CHECK(input.stops == stop_calls);
    CHECK_FALSE(service.can_destroy());
    CHECK(service.snapshot().session.stop_request == stop);
    REQUIRE(service.poll_control_event().has_value());
    input.fail_stop = false;
    REQUIRE(service.retry_stop(stop).is_ok());
    CHECK(service.can_destroy());
}

TEST_CASE("ALE exposes unavailable decoding and blocks all transmit intent at admission", "[ale-terminal][ale-p00]")
{
    FakeInput input;
    const FakeClock clock;
    AleReceiveService service{input, clock};
    const auto capabilities = service.snapshot().capabilities;
    CHECK(capabilities.decoder.code == StatusCode::unavailable);
    CHECK(capabilities.transmit.code == StatusCode::unavailable);

    constexpr std::array actions{AleTransmitAction::call,         AleTransmitAction::sound_tis, AleTransmitAction::sound_twas, AleTransmitAction::reply,
                                 AleTransmitAction::send_message, AleTransmitAction::retry,     AleTransmitAction::terminate,  AleTransmitAction::stop_transmit};
    for (const auto action : actions)
    {
        const auto denied = service.request_transmit(action);
        CHECK(denied.code == StatusCode::unavailable);
        CHECK(std::string_view{denied.message} == capabilities.transmit.message);
    }

    auto draft = replay_profile;
    draft.policy.receive_only = false;
    CHECK(service.apply_profile(draft).error().code == StatusCode::unavailable);
    draft.policy = {.automatic_replies = true};
    CHECK(service.apply_profile(draft).error().code == StatusCode::unavailable);
    draft.policy = {.automatic_sounding = true};
    CHECK(service.apply_profile(draft).error().code == StatusCode::unavailable);
    REQUIRE(service.apply_profile(replay_profile).has_value());
    CHECK(service.snapshot().profile.policy.receive_only);
    CHECK_FALSE(service.snapshot().profile.policy.automatic_replies);
    CHECK_FALSE(service.snapshot().profile.policy.automatic_sounding);
    CHECK(input.starts == 0U);
    CHECK(input.stops == 0U);
}

} // namespace modem_test
