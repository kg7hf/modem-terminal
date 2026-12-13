/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "resource_claim.hpp"
#include "session_host.hpp"

#include <catch2/catch_test_macros.hpp>

#include <utility>

namespace modem_test
{
namespace
{

using modem_app::terminal::Command;
using modem_app::terminal::CommandKind;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::Outcome;
using modem_app::terminal::Phase;
using modem_app::terminal::ResourceClaim;
using modem_app::terminal::Resources;
using modem_app::terminal::SessionHost;
using modem_app::terminal::SessionStamp;
using modem_app::terminal::SubscriptionDelivery;
using modem_app::terminal::SubscriptionId;

template <typename T> void expect_error(const std::expected<T, ModuleStatus>& result, ModuleStatus status)
{
    REQUIRE_FALSE(result);
    CHECK(result.error() == status);
}

constexpr Command tune{CommandKind::tune, 7102000U, 0U};

SessionStamp start_session(SessionHost& host)
{
    const auto session = host.configure();
    REQUIRE(session);
    const auto start = host.submit(*session, 1U, {CommandKind::start});
    REQUIRE(start);
    REQUIRE(host.snapshot().phase == Phase::starting);
    const auto work = host.take_work();
    REQUIRE(work);
    REQUIRE(work->token == *start);
    REQUIRE(host.complete(*start, Outcome::completed, ModuleStatus::ok) == ModuleStatus::ok);
    const auto completion = host.poll_completion();
    REQUIRE(completion);
    CHECK(completion->work.token == *start);
    CHECK(host.snapshot().phase == Phase::active);
    return *session;
}

TEST_CASE("Requests and resource claims remain bound to the correct owner and generation", "[standalone-terminal][standalone-st01]")
{
    SessionHost host;
    const auto first = start_session(host);
    auto claimed = ResourceClaim::acquire(first, Resources::radio_and_audio);
    REQUIRE(claimed);
    const auto original_claim = claimed->identity();
    SessionHost replacement;
    const auto other = replacement.configure();
    REQUIRE(other);
    expect_error(ResourceClaim::acquire(*other, Resources::audio), ModuleStatus::busy);
    expect_error(replacement.submit(first, 2U, tune), ModuleStatus::stale);

    const auto request = host.submit(first, 2U, tune);
    REQUIRE(request);
    const auto work = host.take_work();
    REQUIRE(work);
    REQUIRE(work->token == *request);
    CHECK(work->command.frequency_hz == tune.frequency_hz);
    CHECK(host.complete(*request, Outcome::cancelled, ModuleStatus::ok) == ModuleStatus::invalid);
    REQUIRE(host.commit(*request) == ModuleStatus::ok);
    CHECK(host.cancel(*request) == ModuleStatus::busy);
    REQUIRE(host.complete(*request, Outcome::completed, ModuleStatus::ok) == ModuleStatus::ok);
    const auto completion = host.poll_completion();
    REQUIRE(completion);
    CHECK(completion->work.token == *request);
    CHECK(host.complete(*request, Outcome::completed, ModuleStatus::ok) == ModuleStatus::stale);

    const auto cancelled = host.submit(first, 3U, tune);
    REQUIRE(cancelled);
    REQUIRE(host.take_work());
    REQUIRE(host.cancel(*cancelled) == ModuleStatus::ok);
    CHECK(host.cancellation_requested(*cancelled));
    CHECK(host.commit(*cancelled) == ModuleStatus::busy);
    REQUIRE(host.complete(*cancelled, Outcome::cancelled, ModuleStatus::ok) == ModuleStatus::ok);
    const auto cancelled_result = host.poll_completion();
    REQUIRE(cancelled_result);
    CHECK(cancelled_result->outcome == Outcome::cancelled);

    const auto stop = host.submit(first, 4U, {CommandKind::stop});
    REQUIRE(stop);
    REQUIRE(host.take_work());
    REQUIRE(host.complete(*stop, Outcome::completed, ModuleStatus::ok) == ModuleStatus::ok);
    const auto stopped = host.poll_completion();
    REQUIRE(stopped);
    CHECK(stopped->work.token == *stop);
    *claimed = ResourceClaim{};
    REQUIRE_FALSE(ResourceClaim::owns(original_claim, Resources::radio));
    auto new_claim = ResourceClaim::acquire(*other, Resources::radio_and_audio);
    REQUIRE(new_claim);
    CHECK(new_claim->identity() != original_claim);
    CHECK_FALSE(ResourceClaim::owns(original_claim, Resources::audio));
    CHECK(ResourceClaim::owns(new_claim->identity(), Resources::radio_and_audio));
    const auto next = host.configure();
    REQUIRE(next);
    CHECK(next->session != first.session);
    CHECK(next->generation > first.generation);
    CHECK(host.report_fault(first, ModuleStatus::failed) == ModuleStatus::stale);
}

TEST_CASE("Full command and required outcome stores reject atomically and leave Stop recoverable", "[standalone-terminal][standalone-st01]")
{
    SessionHost host;
    const auto session = start_session(host);
    const auto ui = host.subscribe(SubscriptionDelivery::required_completion);
    const auto script = host.subscribe(SubscriptionDelivery::required_completion);
    REQUIRE(ui);
    REQUIRE(script);
    std::uint64_t next = 2U;

    for (std::size_t batch = 0U; batch < SessionHost::completion_capacity; batch += SessionHost::command_capacity)
    {
        for (std::size_t index = 0U; index < SessionHost::command_capacity; ++index)
        {
            REQUIRE(host.submit(session, next, tune));
            ++next;
        }
        const auto before = host.snapshot();
        expect_error(host.submit(session, next, tune), ModuleStatus::busy);
        CHECK(host.snapshot().sequence == before.sequence);
        for (std::size_t index = 0U; index < SessionHost::command_capacity; ++index)
        {
            const auto work = host.take_work();
            REQUIRE(work);
            REQUIRE(work->token.request == next - SessionHost::command_capacity + index);
            REQUIRE(host.complete(work->token, Outcome::completed, ModuleStatus::ok) == ModuleStatus::ok);
            const auto owner_result = host.poll_completion();
            const auto ui_result = host.poll_completion(*ui);
            REQUIRE(owner_result);
            REQUIRE(ui_result);
            CHECK(owner_result->work.token == work->token);
            CHECK(ui_result->work.token == work->token);
        }
    }

    const auto before = host.snapshot();
    expect_error(host.submit(session, next, tune), ModuleStatus::busy);
    CHECK(host.snapshot().phase == before.phase);
    CHECK(host.snapshot().sequence == before.sequence);
    REQUIRE(host.report_fault(session, ModuleStatus::failed) == ModuleStatus::ok);
    REQUIRE(host.snapshot().fault == ModuleStatus::failed);

    const auto stop = host.submit(session, next, {CommandKind::stop});
    REQUIRE(stop);
    const auto stop_work = host.take_work();
    REQUIRE(stop_work);
    REQUIRE(stop_work->token == *stop);
    REQUIRE(host.defer_stop(*stop, ModuleStatus::busy) == ModuleStatus::ok);
    REQUIRE(host.snapshot().stop_retry_required);
    expect_error(host.poll_completion(), ModuleStatus::empty);
    expect_error(host.take_work(), ModuleStatus::busy);
    REQUIRE(host.retry_stop(*stop) == ModuleStatus::ok);
    const auto stop_retry = host.take_work();
    REQUIRE(stop_retry);
    REQUIRE(stop_retry->token == *stop);
    REQUIRE(host.complete(*stop, Outcome::completed, ModuleStatus::ok) == ModuleStatus::ok);
    const auto stopped = host.poll_completion();
    REQUIRE(stopped);
    CHECK(stopped->work.token == *stop);
    const auto ui_stopped = host.poll_completion(*ui);
    REQUIRE(ui_stopped);
    CHECK(ui_stopped->work.token == *stop);
    const auto oldest = host.poll_completion(*script);
    REQUIRE(oldest);
    CHECK(oldest->work.token.request == 2U);

    REQUIRE(host.detach(*script) == ModuleStatus::ok);
    const auto replacement = host.subscribe(SubscriptionDelivery::required_completion);
    REQUIRE(replacement);
    CHECK(*replacement != *script);
    expect_error(host.poll_completion(*script), ModuleStatus::stale);
    expect_error(host.poll_completion(*replacement), ModuleStatus::empty);
    REQUIRE(host.configure());
}

TEST_CASE("Loss and resync are per observer while accepted work continues", "[standalone-terminal][standalone-st01]")
{
    SessionHost host;
    const auto session = start_session(host);
    const auto ui = host.subscribe(SubscriptionDelivery::observation);
    const auto script = host.subscribe(SubscriptionDelivery::observation);
    const auto log = host.subscribe(SubscriptionDelivery::observation);
    REQUIRE(ui);
    REQUIRE(script);
    REQUIRE(log);

    std::size_t publications{};
    auto check_delivery = [&]
    {
        const auto ui_event = host.poll_observation(*ui);
        const auto log_event = host.poll_observation(*log);
        REQUIRE(ui_event);
        REQUIRE(log_event);
        CHECK(ui_event->sequence == log_event->sequence);
        ++publications;
    };
    for (std::uint64_t request = 2U; request <= SessionHost::observation_capacity + 2U; ++request)
    {
        const auto token = host.submit(session, request, tune);
        REQUIRE(token);
        check_delivery();
        REQUIRE(host.take_work());
        REQUIRE(host.complete(*token, Outcome::completed, ModuleStatus::ok) == ModuleStatus::ok);
        REQUIRE(host.poll_completion());
        check_delivery();
    }
    expect_error(host.poll_observation(*script), ModuleStatus::busy);
    const auto resynced = host.resync(*script);
    REQUIRE(resynced);
    CHECK(resynced->observations_lost == publications);
    CHECK(resynced->snapshot.sequence == host.snapshot().sequence);
    expect_error(host.poll_observation(*script), ModuleStatus::empty);
    REQUIRE(host.detach(*ui) == ModuleStatus::ok);
    const auto stop = host.submit(session, SessionHost::observation_capacity + 3U, {CommandKind::stop});
    REQUIRE(stop);
    const auto script_event = host.poll_observation(*script);
    const auto log_event = host.poll_observation(*log);
    REQUIRE(script_event);
    REQUIRE(log_event);
    CHECK(script_event->sequence == log_event->sequence);
    expect_error(host.poll_observation(*ui), ModuleStatus::stale);
    REQUIRE(host.take_work());
    REQUIRE(host.complete(*stop, Outcome::completed, ModuleStatus::ok) == ModuleStatus::ok);
}

} // namespace
} // namespace modem_test
