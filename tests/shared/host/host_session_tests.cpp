/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// =============================================================================
// host_session_tests - the portable host session model (shared/host/host_session.hpp): its
// catalog and configuration, start and stop, queue and event backpressure with their
// reserves, races, faults, request IDs and epochs, host commands, diagnostics, and a
// long run of lifecycles. No audio, sockets, clocks or hardware. Moved to Catch2
// (2026-10-16) with the shared receive rules (reported_capture_gap,
// SecondReceiverFollower).
// =============================================================================

#include "shared/host/host_session.hpp"
#include "modem/common/diagnostics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <limits>
#include <string_view>

namespace modem_test
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticDelivery;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticQueue;
using ::modem::common::DiagnosticRecord;
using ::modem::common::DiagnosticService;
using ::modem::common::DiagnosticTarget;
using ::modem::common::StatusCode;
using ::modem_app::HostRequestId;
using ::modem_app::HostRequestToken;
using ::modem_app::HostSessionEvent;
using ::modem_app::HostSessionEventKind;
using ::modem_app::HostSessionId;
using ::modem_app::HostSessionModel;
using ::modem_app::HostSessionOperation;
using ::modem_app::HostSessionPhase;

struct SessionEvents
{
    std::array<HostSessionEvent, HostSessionModel::event_capacity> records{};
    std::size_t size{};

    [[nodiscard]] std::size_t count(HostRequestToken token, HostSessionEventKind kind) const noexcept
    {
        std::size_t found = 0U;

        for (std::size_t i = 0U; i < size; ++i)
        {
            if (records[i].token == token && records[i].kind == kind)
            {
                ++found;
            }
        }

        return found;
    }
};

static SessionEvents drain_events(HostSessionModel& model) noexcept
{
    SessionEvents events{};

    while (events.size < events.records.size())
    {
        const auto event = model.poll_event();

        if (!event)
        {
            break;
        }

        events.records[events.size++] = event.value();
    }

    CHECK(!model.poll_event());
    return events;
}

static bool start_fixture(HostSessionModel& model, HostRequestId& next) noexcept
{
    const auto configured = model.configure("m110a", "600S");

    if (!configured)
    {
        CHECK(configured);
        return false;
    }

    const auto start = model.request_start(configured.value(), next++);

    if (!start)
    {
        CHECK(start);
        return false;
    }

    const auto work = model.take_work();

    if (!work)
    {
        CHECK(work);
        return false;
    }

    const auto status = model.complete(work.value().token, HostSessionEventKind::completed);
    CHECK(status.is_ok());
    const auto events = drain_events(model);
    CHECK(events.count(start.value(), HostSessionEventKind::admitted) == 1U);
    CHECK(events.count(start.value(), HostSessionEventKind::completed) == 1U);
    return status.is_ok();
}

static void stop_fixture(HostSessionModel& model, HostRequestId& next) noexcept
{
    const auto stop = model.request_stop(model.snapshot().configured_session, next++);
    REQUIRE(stop);
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(work.value().operation == HostSessionOperation::stop);
    CHECK(model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    CHECK(model.can_destroy());
    static_cast<void>(drain_events(model));
}

TEST_CASE("The catalog and configuration", "[host_session]")
{
    HostSessionModel model;
    CHECK(model.can_destroy());
    CHECK(model.snapshot().phase == HostSessionPhase::unconfigured);
    CHECK(model.snapshot().selected_family == "m110a");
    CHECK(!model.select_family("unknown").is_ok());
    CHECK(model.snapshot().selected_family == "m110a");
    CHECK(model.select_family("m110b").is_ok());
    CHECK(model.snapshot().active_family.empty());
    CHECK(!model.configure("m110b", "600S"));
    CHECK(!model.configure("unknown", "600S"));
    CHECK(!model.configure("m110a", "unknown"));
    CHECK(model.snapshot().configured_session == 0U);
    const auto configured = model.configure("m110a", "600S");
    REQUIRE(configured);
    CHECK(model.snapshot().selected_family == "m110b");
    CHECK(model.snapshot().configured_family == "m110a");
    CHECK(model.snapshot().configured_mode == "600S");
    CHECK(model.snapshot().active_session == 0U);
    CHECK(!model.request_start(0U, 1U));
    CHECK(!model.request_start(configured.value(), 0U));
    CHECK(!model.poll_event());
}

TEST_CASE("Start, selection and progress", "[host_session]")
{
    HostSessionModel model;
    const auto configured = model.configure("m110a", "600S");
    REQUIRE(configured);
    const auto start = model.request_start(configured.value(), 1U);
    REQUIRE(start);
    CHECK(model.snapshot().phase == HostSessionPhase::starting);
    CHECK(model.snapshot().active_family.empty());
    CHECK(!model.configure("m110a", "600L"));
    const auto admitted = model.poll_event();
    REQUIRE(admitted);
    CHECK(admitted.value().kind == HostSessionEventKind::admitted);
    CHECK(!model.poll_event());
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(work.value().token == start.value());
    CHECK(work.value().family_id == "m110a");
    CHECK(work.value().mode_id == "600S");
    CHECK(!model.take_work());
    CHECK(!model.can_destroy());
    CHECK(model.report_progress(start.value(), 1U, 2U).is_ok());
    CHECK(!model.report_progress(start.value(), 0U, 2U).is_ok());
    CHECK(!model.report_progress(start.value(), 2U, 3U).is_ok());
    CHECK(!model.report_progress(start.value(), 3U, 2U).is_ok());
    CHECK(model.snapshot().active_session == 0U);
    CHECK(model.complete(start.value(), HostSessionEventKind::completed).is_ok());
    CHECK(!model.complete(start.value(), HostSessionEventKind::completed).is_ok());
    const auto events = drain_events(model);
    REQUIRE(events.size == 2U);
    CHECK(events.records[0].kind == HostSessionEventKind::progress);
    CHECK(events.records[1].kind == HostSessionEventKind::completed);
    CHECK(events.records[1].completed_units == 1U);
    CHECK(events.records[1].total_units == 2U);
    CHECK(model.select_family("m141ale").is_ok());
    CHECK(model.snapshot().active_family == "m110a");
    CHECK(model.snapshot().selected_family == "m141ale");
    CHECK(model.snapshot().phase == HostSessionPhase::active);
    HostRequestId next = 2U;
    stop_fixture(model, next);
}

TEST_CASE("Modes and the terminal identity", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    CHECK(!model.request_mode(session, next, "m110b", "600S"));
    CHECK(!model.request_mode(session, next, "m110a", "unknown"));
    CHECK(!model.request_mode(session + 1U, next, "m110a", "1200S"));
    CHECK(!model.poll_event());
    const auto request = model.request_mode(session, next++, "m110a", "1200S");
    REQUIRE(request);
    CHECK(model.snapshot().active_mode == "600S");
    CHECK(!model.request_mode(session, request.value().request, "m110a", "600S"));
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(work.value().mode_id == "1200S");
    CHECK(!model.complete(work.value().token, HostSessionEventKind::progress).is_ok());
    CHECK(!model.complete(work.value().token, HostSessionEventKind::failed).is_ok());
    CHECK(!model.complete(work.value().token, HostSessionEventKind::cancelled).is_ok());
    CHECK(model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    CHECK(model.snapshot().active_mode == "1200S");
    CHECK(!model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    const auto events = drain_events(model);
    CHECK(events.size == 2U);
    CHECK(events.count(request.value(), HostSessionEventKind::admitted) == 1U);
    CHECK(events.count(request.value(), HostSessionEventKind::completed) == 1U);
    stop_fixture(model, next);
}

TEST_CASE("A full queue still admits a stop", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    std::array<HostRequestToken, HostSessionModel::command_capacity - 1U> requests{};

    for (auto& token : requests)
    {
        const auto request = model.request_mode(session, next++, "m110a", "1200S");
        REQUIRE(request);
        token = request.value();
    }

    const auto rejected = model.request_mode(session, next, "m110a", "1200S");
    CHECK(!rejected);
    CHECK(rejected.error().code == StatusCode::busy);
    const auto stop = model.request_stop(session, next++);
    REQUIRE(stop);
    CHECK(model.snapshot().outstanding_commands == HostSessionModel::command_capacity);
    CHECK(model.snapshot().phase == HostSessionPhase::stopping);
    CHECK(!model.request_cancel(stop.value()).is_ok());
    CHECK(!model.request_mode(session, next, "m110a", "600S"));
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(work.value().operation == HostSessionOperation::stop);
    CHECK(model.snapshot().active_family == "m110a");
    CHECK(!model.can_destroy());
    CHECK(model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    CHECK(model.can_destroy());
    const auto events = drain_events(model);

    for (const auto token : requests)
    {
        CHECK(events.count(token, HostSessionEventKind::admitted) == 1U);
        CHECK(events.count(token, HostSessionEventKind::cancelled) == 1U);
        CHECK(events.count(token, HostSessionEventKind::completed) == 0U);
    }

    CHECK(events.count(stop.value(), HostSessionEventKind::completed) == 1U);
    CHECK(model.snapshot().phase == HostSessionPhase::stopped);
}

TEST_CASE("Event backpressure keeps the fault reserve", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    std::size_t accepted = 0U;

    for (std::size_t i = 0U; i < HostSessionModel::event_capacity; ++i)
    {
        const auto request = model.request_mode(session, next, "m110a", "600L");

        if (!request)
        {
            CHECK(request.error().code == StatusCode::busy);
            break;
        }

        ++next;
        ++accepted;
        const auto work = model.take_work();
        REQUIRE(work);
        CHECK(model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    }

    CHECK(accepted > 0U);
    CHECK(accepted < HostSessionModel::event_capacity);
    const auto before = model.snapshot().queued_events;
    CHECK(!model.request_mode(session, next, "m110a", "600S"));
    CHECK(model.snapshot().queued_events == before);
    CHECK(model.report_fault(session, {StatusCode::io_error, "injected backend fault"}).is_ok());
    const auto stop = model.request_stop(session, next++);
    REQUIRE(stop);
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    const auto events = drain_events(model);
    CHECK(events.size == accepted * 2U + 3U);
    CHECK(events.count({session, 0U}, HostSessionEventKind::faulted) == 1U);
    CHECK(events.count(stop.value(), HostSessionEventKind::completed) == 1U);
    CHECK(model.can_destroy());
}

TEST_CASE("Progress backpressure keeps the terminal event", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    const auto request = model.request_mode(session, next++, "m110a", "1200L");
    REQUIRE(request);
    REQUIRE(model.take_work());
    std::uint64_t last = 0U;

    for (std::uint64_t i = 1U; i <= HostSessionModel::event_capacity; ++i)
    {
        const auto status = model.report_progress(request.value(), i, 100U);

        if (!status.is_ok())
        {
            CHECK(status.code == StatusCode::busy);
            break;
        }

        last = i;
    }

    CHECK(last > 0U);
    CHECK(!model.mark_committed(request.value()).is_ok());
    CHECK(model.request_cancel(request.value()).is_ok());
    CHECK(model.complete(request.value(), HostSessionEventKind::cancelled).is_ok());
    const auto events = drain_events(model);
    CHECK(events.count(request.value(), HostSessionEventKind::cancelled) == 1U);
    CHECK(events.records[events.size - 1U].completed_units == last);
    CHECK(events.records[events.size - 1U].total_units == 100U);
    stop_fixture(model, next);
}

TEST_CASE("Cancellation and completion races", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    const auto queued = model.request_mode(session, next++, "m110a", "1200S");
    REQUIRE(queued);
    CHECK(model.request_cancel(queued.value()).is_ok());
    CHECK(model.request_cancel(queued.value()).is_ok());
    const auto admission = drain_events(model);
    CHECK(admission.count(queued.value(), HostSessionEventKind::cancelled) == 0U);
    CHECK(model.snapshot().outstanding_commands == 1U);
    CHECK(!model.take_work());
    const auto cancelled = drain_events(model);
    CHECK(cancelled.count(queued.value(), HostSessionEventKind::cancelled) == 1U);
    CHECK(!model.request_cancel(queued.value()).is_ok());
    const auto running = model.request_mode(session, next++, "m110a", "1200L");
    REQUIRE(running);
    REQUIRE(model.take_work());
    CHECK(model.request_cancel(running.value()).is_ok());
    CHECK(model.cancellation_requested(running.value()));
    CHECK(model.snapshot().cancellation_requested);
    CHECK(!model.mark_committed(running.value()).is_ok());
    CHECK(model.snapshot().outstanding_commands == 1U);
    CHECK(model.complete(running.value(), HostSessionEventKind::completed).is_ok());
    CHECK(model.snapshot().active_mode == "1200L");
    CHECK(!model.complete(running.value(), HostSessionEventKind::cancelled).is_ok());
    const auto completed = drain_events(model);
    CHECK(completed.count(running.value(), HostSessionEventKind::completed) == 1U);
    CHECK(completed.count(running.value(), HostSessionEventKind::cancelled) == 0U);
    const auto committed = model.request_mode(session, next++, "m110a", "2400S");
    REQUIRE(committed);
    REQUIRE(model.take_work());
    CHECK(model.mark_committed(committed.value()).is_ok());
    CHECK(model.mark_committed(committed.value()).is_ok());
    CHECK(model.snapshot().committed);
    CHECK(!model.request_cancel(committed.value()).is_ok());
    CHECK(model.complete(committed.value(), HostSessionEventKind::completed).is_ok());
    const auto committed_events = drain_events(model);
    CHECK(committed_events.count(committed.value(), HostSessionEventKind::committed) == 1U);
    stop_fixture(model, next);
}

TEST_CASE("Stop, drain failure and restart", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    const auto running = model.request_mode(session, next++, "m110a", "1200S");
    REQUIRE(running);
    REQUIRE(model.take_work());
    const auto queued = model.request_mode(session, next++, "m110a", "2400S");
    REQUIRE(queued);
    const auto stop = model.request_stop(session, next++);
    REQUIRE(stop);
    CHECK(model.cancellation_requested(running.value()));
    CHECK(!model.take_work());
    CHECK(!model.complete(stop.value(), HostSessionEventKind::completed).is_ok());
    CHECK(!model.configure("m110a", "600S"));
    CHECK(model.complete(running.value(), HostSessionEventKind::cancelled).is_ok());
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(work.value().token == stop.value());
    CHECK(!model.complete(stop.value(), HostSessionEventKind::failed, {StatusCode::timeout, "drain timeout"}).is_ok());
    CHECK(model.report_stop_failure(stop.value(), {StatusCode::timeout, "drain timeout"}).is_ok());
    CHECK(model.snapshot().phase == HostSessionPhase::faulted);
    CHECK(model.snapshot().resources_retained);
    CHECK(model.snapshot().active_session == session);
    CHECK(!model.can_destroy());
    CHECK(!model.configure("m110a", "600S"));
    const auto events = drain_events(model);
    CHECK(events.count(running.value(), HostSessionEventKind::cancelled) == 1U);
    CHECK(events.count(queued.value(), HostSessionEventKind::cancelled) == 1U);
    CHECK(events.count(stop.value(), HostSessionEventKind::retry_required) == 1U);
    CHECK(events.count(stop.value(), HostSessionEventKind::failed) == 0U);
    CHECK(!model.take_work());
    CHECK(model.retry_stop(stop.value()).is_ok());
    REQUIRE(model.take_work());
    CHECK(model.complete(stop.value(), HostSessionEventKind::completed).is_ok());
    CHECK(drain_events(model).count(stop.value(), HostSessionEventKind::completed) == 1U);
    CHECK(!model.request_start(session, next));
    const auto configured = model.configure("m110a", "600S");
    REQUIRE(configured);
    CHECK(configured.value() != session);
    CHECK(!model.request_start(session, next));
    const auto restarted = model.request_start(configured.value(), next++);
    REQUIRE(restarted);
    const auto restarted_work = model.take_work();
    REQUIRE(restarted_work);
    CHECK(!model.complete(running.value(), HostSessionEventKind::completed).is_ok());
    CHECK(model.complete(restarted_work.value().token, HostSessionEventKind::completed).is_ok());
    static_cast<void>(drain_events(model));
    stop_fixture(model, next);
}

TEST_CASE("Start failure and a stop before dispatch", "[host_session]")
{
    HostSessionModel model;
    const auto configured = model.configure("m110a", "600S");
    REQUIRE(configured);
    const auto start = model.request_start(configured.value(), 1U);
    REQUIRE(start);
    REQUIRE(model.take_work());
    std::array<char, 16U> reason{'s', 't', 'a', 'r', 't', ' ', 'f', 'a', 'i', 'l', 'e', 'd', '\0'};
    CHECK(model.complete(start.value(), HostSessionEventKind::failed, {StatusCode::io_error, reason.data()}).is_ok());
    reason[0] = 'X';
    CHECK(model.snapshot().phase == HostSessionPhase::faulted);
    CHECK(std::string_view{model.snapshot().last_error.message.data()} == "start failed");
    CHECK(model.snapshot().active_session == 0U);
    CHECK(model.can_destroy());
    CHECK(model.select_family("m110d").is_ok());
    CHECK(std::string_view{model.snapshot().last_error.message.data()} == "start failed");
    static_cast<void>(drain_events(model));
    const auto second = model.configure("m110a", "600S");
    REQUIRE(second);
    const auto waiting = model.request_start(second.value(), 2U);
    REQUIRE(waiting);
    const auto stop = model.request_stop(second.value(), 3U);
    REQUIRE(stop);
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(work.value().operation == HostSessionOperation::stop);
    CHECK(model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    const auto events = drain_events(model);
    CHECK(events.count(waiting.value(), HostSessionEventKind::cancelled) == 1U);
    CHECK(events.count(stop.value(), HostSessionEventKind::completed) == 1U);
    CHECK(model.can_destroy());
}

TEST_CASE("A fault keeps committed work", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    const auto request = model.request_mode(session, next++, "m110a", "1200S");
    REQUIRE(request);
    REQUIRE(model.take_work());
    CHECK(model.mark_committed(request.value()).is_ok());
    CHECK(model.report_fault(session, {StatusCode::io_error, "lost backend"}).is_ok());
    CHECK(model.report_fault(session, {StatusCode::io_error, "duplicate fault"}).is_ok());
    CHECK(model.snapshot().phase == HostSessionPhase::faulted);
    CHECK(!model.cancellation_requested(request.value()));
    CHECK(!model.request_mode(session, next, "m110a", "600S"));
    const auto stop = model.request_stop(session, next++);
    REQUIRE(stop);
    CHECK(!model.take_work());
    CHECK(model.complete(request.value(), HostSessionEventKind::completed).is_ok());
    CHECK(model.snapshot().phase == HostSessionPhase::stopping);
    const auto work = model.take_work();
    REQUIRE(work);
    CHECK(model.complete(work.value().token, HostSessionEventKind::completed).is_ok());
    const auto events = drain_events(model);
    CHECK(events.count({session, 0U}, HostSessionEventKind::faulted) == 1U);
    CHECK(events.count(request.value(), HostSessionEventKind::completed) == 1U);
    CHECK(events.count(stop.value(), HostSessionEventKind::completed) == 1U);
    CHECK(model.can_destroy());
}

TEST_CASE("Request ID exhaustion and event epochs", "[host_session]")
{
    HostSessionModel model;
    const auto first = model.configure("m110a", "600S");
    REQUIRE(first);
    constexpr auto maximum = std::numeric_limits<HostRequestId>::max();
    CHECK(!model.request_start(first.value(), maximum));
    const auto start = model.request_start(first.value(), maximum - 1U);
    REQUIRE(start);
    REQUIRE(model.take_work());
    CHECK(model.complete(start.value(), HostSessionEventKind::completed).is_ok());
    CHECK(!model.request_command(first.value(), maximum));
    const auto stop = model.request_stop(first.value(), maximum);
    REQUIRE(stop);
    REQUIRE(model.take_work());

    for (std::size_t attempt = 0U; attempt < 3U; ++attempt)
    {
        CHECK(model.report_stop_failure(stop.value(), {StatusCode::timeout, "injected drain timeout"}).is_ok());
        CHECK(model.snapshot().stop_request == stop.value());
        CHECK(model.snapshot().stop_retry_required);
        CHECK(model.snapshot().outstanding_commands == 1U);
        CHECK(!model.can_destroy());
        CHECK(!model.take_work());
        CHECK(!model.request_stop(first.value(), maximum));
        CHECK(!model.request_cancel(stop.value()).is_ok());
        CHECK(!model.retry_stop({first.value() + 1U, maximum}).is_ok());
        CHECK(model.retry_stop(stop.value()).is_ok());
        const auto work = model.take_work();
        REQUIRE(work);
        CHECK(work.value().token == stop.value());
    }

    CHECK(model.complete(stop.value(), HostSessionEventKind::completed).is_ok());
    CHECK(!model.retry_stop(stop.value()).is_ok());
    const auto second = model.configure("m110a", "600L");
    REQUIRE(second);
    CHECK(second.value() != first.value());
    CHECK(!model.request_start(first.value(), 1U));
    const auto restarted = model.request_start(second.value(), 1U);
    REQUIRE(restarted);
    REQUIRE(model.take_work());
    CHECK(model.complete(restarted.value(), HostSessionEventKind::failed, {StatusCode::io_error, "injected"}).is_ok());
    const auto events = drain_events(model);
    CHECK(events.count(stop.value(), HostSessionEventKind::admitted) == 1U);
    CHECK(events.count(stop.value(), HostSessionEventKind::retry_required) == 3U);
    CHECK(events.count(stop.value(), HostSessionEventKind::completed) == 1U);
    CHECK(events.count(stop.value(), HostSessionEventKind::failed) == 0U);
    CHECK(events.count(restarted.value(), HostSessionEventKind::failed) == 1U);
    CHECK(model.can_destroy());
}

TEST_CASE("Host commands and the retained start", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    const auto session = model.snapshot().active_session;
    const auto command = model.request_command(session, next++);
    REQUIRE(command);
    CHECK(model.request_pending(command.value()));
    CHECK(model.can_cancel(command.value()));
    REQUIRE(model.take_work());
    CHECK(model.mark_committed(command.value()).is_ok());
    CHECK(!model.can_cancel(command.value()));
    CHECK(model.complete(command.value(), HostSessionEventKind::failed, {StatusCode::unavailable, "command rejected"}).is_ok());
    CHECK(!model.request_pending(command.value()));
    CHECK(model.snapshot().phase == HostSessionPhase::active);
    CHECK(model.observe_mode(session, "2400L").is_ok());
    CHECK(model.snapshot().active_mode == "2400L");
    CHECK(!model.observe_mode(session + 1U, "600S").is_ok());
    CHECK(!model.observe_mode(session, "bad").is_ok());
    const auto events = drain_events(model);
    CHECK(events.count(command.value(), HostSessionEventKind::failed) == 1U);
    CHECK(events.count({session, 0U}, HostSessionEventKind::state_changed) == 1U);
    stop_fixture(model, next);
    const auto configured = model.configure("m110a", "600S");
    REQUIRE(configured);
    const auto start = model.request_start(configured.value(), 1U);
    REQUIRE(start);
    REQUIRE(model.take_work());
    CHECK(model.complete(start.value(), HostSessionEventKind::failed, {StatusCode::io_error, "start cleanup failed"}, true).is_ok());
    CHECK(model.snapshot().resources_retained);
    CHECK(model.snapshot().active_session == 0U);
    CHECK(!model.can_destroy());
    CHECK(!model.configure("m110a", "600S"));
    next = 2U;
    stop_fixture(model, next);
}

TEST_CASE("256 lifecycle cycles", "[host_session]")
{
    HostSessionModel model;
    HostRequestId next = 1U;
    HostSessionId previous = 0U;

    for (std::size_t iteration = 0U; iteration < 256U; ++iteration)
    {
        REQUIRE(start_fixture(model, next));
        CHECK(model.snapshot().active_session > previous);
        previous = model.snapshot().active_session;
        stop_fixture(model, next);
        CHECK(model.snapshot().outstanding_commands == 0U);
        CHECK(model.snapshot().queued_events == 0U);
    }
}

// A diagnostic target that keeps the default enabled() and forwards every
// record to a fixed queue, returning the queue's delivery result.
class QueueDiagnosticTarget final : public DiagnosticTarget
{
public:
    explicit QueueDiagnosticTarget(DiagnosticQueue& queue) noexcept : mQueue(queue) {}

    [[nodiscard]] DiagnosticDelivery try_emit(const DiagnosticRecord& value) noexcept override { return mQueue.push(value); }

private:
    DiagnosticQueue& mQueue;
};

TEST_CASE("Optional diagnostics and owned records", "[host_session]")
{
    DiagnosticService absent{};
    DiagnosticRecord record{};
    record.control_time_us = 123456U;
    record.session = 9U;
    record.request = 3U;
    record.message[0] = 'x';
    CHECK(!absent.accepts(DiagnosticLevel::info, DiagnosticCategory::host));
    CHECK(absent.emit(record) == DiagnosticDelivery::disabled);
    DiagnosticQueue queue;
    QueueDiagnosticTarget target{queue};
    DiagnosticService service{};
    service.target = &target;

    for (std::size_t i = 0U; i < DiagnosticQueue::capacity; ++i)
    {
        record.sequence = i + 1U;
        CHECK(service.emit(record) == DiagnosticDelivery::accepted);
    }

    CHECK(service.emit(record) == DiagnosticDelivery::dropped);
    CHECK(queue.dropped() == 1U);
    record.message[0] = 'z';

    for (std::size_t i = 0U; i < DiagnosticQueue::capacity; ++i)
    {
        const auto item = queue.pop();
        REQUIRE(item);
        CHECK(item.value().sequence == i + 1U);
        CHECK(item.value().message[0] == 'x');
        CHECK(item.value().control_time_us == 123456U);
    }

    CHECK(!queue.pop());
    record.level = DiagnosticLevel::off;
    CHECK(service.emit(record) == DiagnosticDelivery::invalid);
    HostSessionModel model;
    HostRequestId next = 1U;
    REQUIRE(start_fixture(model, next));
    // Saturating or omitting diagnostics has no relation to functional credits.
    stop_fixture(model, next);
}

} // namespace modem_test
