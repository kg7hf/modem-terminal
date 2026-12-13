/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The host reporting service against a fake HTTP client port: admission,
// row identity, the producer watermark, outcomes and the checked close. The
// observations are synthetic snapshots shaped like the module's own; nothing
// here opens a socket.
#include "reporting_service.hpp"
#include "station_runtime.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <deque>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

constexpr std::string_view endpoint = "http://127.0.0.1:9/log";
constexpr SessionStamp live_producer{7U, 2U};

template <std::size_t N> void set_text(std::array<char, N>& field, std::string_view text)
{
    field = {};
    std::ranges::copy(text.substr(0, N), field.begin());
}

// A live complete TWAS sounding on a confirmed frequency with a recorded UTC.
AleRxObservation sounding(std::uint64_t sequence, SessionStamp producer = live_producer)
{
    AleRxObservation observation;
    observation.session = producer;
    observation.kind = AleRxObservationKind::sounding;
    observation.source_kind = AudioSourceKind::device;
    observation.sequence = sequence;
    set_text(observation.own_address, "KG7HF");
    set_text(observation.origin_address, "N5PWU");
    observation.confirmed_frequency_hz = 21096000U;
    observation.capture_tag = 0xC0FFEEU;
    observation.observed_utc_unix_milliseconds = 1795541067512; // 17:24:27.512 UTC
    ::modem_app::AleReceivedFrameDetails frame;
    frame.conclusion = ::modem_app::AleConclusion::twas;
    frame.origin_complete = true;
    frame.destination_complete = true;
    frame.local_quality = ::modem_app::AleLocalQuality{4U, 3U};
    observation.frame = frame;
    return observation;
}

const ReportingSettingsDraft station{"KG7HF", "HFN"};

// The HTTP client as the service sees it, scripted by the test.
class FakePort final : public ReportingPort
{
public:
    ModuleResult<HttpTicket> submit(const HttpPostRequest& request) noexcept override
    {
        ++submission_attempts;
        submitted.push_back(request);
        if (!submit_results.empty())
        {
            const auto result = submit_results.front();
            submit_results.pop_front();
            if (!result)
            {
                submitted.pop_back(); // refused: nothing was taken
                return result;
            }
        }
        return HttpTicket{++tickets};
    }
    ModuleResult<std::optional<HttpCompletion>> poll() noexcept override { return std::exchange(completion, std::nullopt); }
    ModuleResult<HttpClientFinal> close() noexcept override
    {
        ++closes;
        if (!close_results.empty())
        {
            const auto result = close_results.front();
            close_results.pop_front();
            return result;
        }
        return final_state;
    }

    [[nodiscard]] HttpCompletion answer(HttpOutcome outcome, std::optional<std::uint16_t> status = std::nullopt) const
    {
        HttpCompletion out{};
        out.ticket = HttpTicket{tickets};
        out.outcome = outcome;
        out.http_status = status;
        return out;
    }

    std::vector<HttpPostRequest> submitted{};
    std::deque<ModuleResult<HttpTicket>> submit_results{};
    std::optional<HttpCompletion> completion{};
    std::deque<ModuleResult<HttpClientFinal>> close_results{};
    HttpClientFinal final_state{};
    std::uint64_t tickets{};
    std::uint64_t submission_attempts{};
    int closes{};
};

[[nodiscard]] std::string body_of(const HttpPostRequest& request)
{
    std::string out(request.body_size, '\0');
    std::ranges::transform(std::span{request.body}.first(request.body_size), out.begin(), [](std::byte value) { return static_cast<char>(value); });
    return out;
}

struct Fixture
{
    Fixture()
    {
        service.apply_settings(station);
        service.begin_producer(live_producer);
    }
    [[nodiscard]] std::uint64_t add(std::uint64_t sequence)
    {
        REQUIRE(service.ingest(sounding(sequence)) == ReportingIngest::added);
        return service.rows().back().id;
    }
    ReportingService service{std::string{endpoint}};
    FakePort port{};
};

TEST_CASE("Only the activated producer adds rows, and its watermark outlives eviction", "[standalone-terminal][standalone-st11]")
{
    ReportingService service{std::string{endpoint}};
    service.apply_settings(station);
    CHECK(service.ingest(sounding(1U)) == ReportingIngest::inactive_producer); // never auto-activated
    service.begin_producer(live_producer);
    CHECK(service.ingest(sounding(0U)) == ReportingIngest::invalid_identity);
    REQUIRE(service.ingest(sounding(1U)) == ReportingIngest::added);
    CHECK(service.ingest(sounding(1U)) == ReportingIngest::stale); // the same delivery again

    auto call = sounding(2U);
    call.kind = AleRxObservationKind::call;
    CHECK(service.ingest(call) == ReportingIngest::not_a_sounding);
    CHECK(service.ingest(sounding(2U)) == ReportingIngest::stale); // the call took sequence 2

    // Fill past the window: the oldest rows go, their observations stay out.
    for (std::uint64_t sequence = 3U; sequence < 3U + reporting_row_capacity; ++sequence)
    {
        REQUIRE(service.ingest(sounding(sequence)) == ReportingIngest::added);
    }
    REQUIRE(service.rows().size() == reporting_row_capacity);
    CHECK(service.counters().evicted == 1U);
    CHECK(service.ingest(sounding(1U)) == ReportingIngest::stale);

    // A route rebound on the same capture keeps the watermark.
    service.begin_producer(live_producer);
    CHECK(service.ingest(sounding(5U)) == ReportingIngest::stale);

    // A new producer starts fresh, and the old one's late arrival is refused.
    constexpr SessionStamp next{8U, 1U};
    service.begin_producer(next);
    CHECK(service.ingest(sounding(500U)) == ReportingIngest::inactive_producer);
    REQUIRE(service.ingest(sounding(1U, next)) == ReportingIngest::added);

    // Row ids are never reused, whatever was evicted.
    std::vector<std::uint64_t> ids;
    std::ranges::transform(service.rows(), std::back_inserter(ids), &ReportingRowValue::id);
    CHECK(std::ranges::adjacent_find(ids, std::ranges::greater_equal{}) == ids.end());
}

TEST_CASE("A replay or an unconfigured reporter previews but never sends", "[standalone-terminal][standalone-st11]")
{
    ReportingService service{std::string{endpoint}};
    FakePort port;
    REQUIRE(service.transport_bound(port) == ModuleStatus::ok);
    constexpr SessionStamp replay{11U, 1U};
    service.begin_producer(replay);
    auto file = sounding(1U, replay);
    file.source_kind = AudioSourceKind::file;
    file.confirmed_frequency_hz.reset();
    file.declared_frequency_hz = 7185000U;
    file.observed_utc_unix_milliseconds.reset();
    REQUIRE(service.ingest(file) == ReportingIngest::added);
    const auto& row = service.rows().back();
    CHECK(row.state == ReportState::previewed);
    CHECK_FALSE(row.detail.empty());
    const auto refused = service.send(row.id);
    CHECK_FALSE(refused.applied);
    CHECK(refused.error.starts_with("This report is not eligible: "));

    const auto panel = service.panel();
    REQUIRE(panel.rows.size() == 1U);
    CHECK(panel.rows[0].source == "Recording replay");
    CHECK(panel.rows[0].utc == "No reception UTC");
    CHECK_FALSE(panel.rows[0].live_eligible);
    CHECK(port.submitted.empty());
}

TEST_CASE("A settings change gives a changed preview a fresh id and leaves sent rows alone", "[standalone-terminal][standalone-st11]")
{
    Fixture fixture;
    auto& service = fixture.service;
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
    const auto sent_id = fixture.add(1U);
    const auto waiting_id = fixture.add(2U);
    REQUIRE(service.send(sent_id).applied);
    const auto sent_body = service.rows().front().preview.form_body;

    service.apply_settings({"KG7HF", "ALE"});
    CHECK(service.rows().front().id == sent_id); // attempted: unchanged
    CHECK(service.rows().front().preview.form_body == sent_body);
    const auto renewed = service.rows().back().id;
    CHECK(renewed > waiting_id);
    CHECK(service.rows().back().preview.form_body.starts_with("nick=ALE+KG7HF&"));

    // A click queued on the old preview is refused, locally.
    fixture.port.completion = fixture.port.answer(HttpOutcome::http_response, 200U);
    service.tick();
    const auto stale = service.send(waiting_id);
    CHECK_FALSE(stale.applied);
    CHECK(stale.error == "That preview was replaced or removed. Select the current row.");
    CHECK(fixture.port.submitted.size() == 1U);

    // Applying the same settings again changes nothing.
    service.apply_settings({"KG7HF", "ALE"});
    CHECK(service.rows().back().id == renewed);
}

TEST_CASE("Send is manual, single and checked, and a refused submit never becomes sending", "[standalone-terminal][standalone-st11]")
{
    Fixture fixture;
    auto& service = fixture.service;
    auto measured = sounding(1U);
    measured.frame->estimated_snr = ::modem_app::AleEstimatedSnr{4.6, 98U, 32U};
    REQUIRE(service.ingest(measured) == ReportingIngest::added);
    const auto first = service.rows().back().id;
    const auto second = fixture.add(2U);
    CHECK(service.ingest(measured) == ReportingIngest::stale);
    CHECK(service.panel().rows[0].detail == "SN uses an ALE tone-band SNR estimate.");

    // No provider: the honest reason, nothing sent.
    CHECK(service.send(first).error == "The network provider is not installed.");
    REQUIRE(service.transport_absent("The network provider failed to start.") == ModuleStatus::ok);
    CHECK(service.panel().send_reason == "The network provider failed to start.");
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);

    // The provider refuses before sending: local, no ticket, still ready.
    fixture.port.submit_results.push_back(std::unexpected{ModuleStatus::busy});
    const auto busy = service.send(first);
    CHECK_FALSE(busy.applied);
    CHECK(busy.error == "The network provider is busy. Nothing was sent.");
    CHECK(service.rows().front().state == ReportState::ready);
    CHECK_FALSE(service.rows().front().attempted);
    CHECK_FALSE(service.rows().front().ticket);
    CHECK(service.counters().refused == 0U); // never counted as an HTTP refusal

    REQUIRE(service.send(first).applied);
    REQUIRE(fixture.port.submitted.size() == 1U);
    const auto& request = fixture.port.submitted.front();
    CHECK(std::string_view{request.url.data()} == endpoint);
    CHECK(std::string_view{request.content_type.data()} == "application/x-www-form-urlencoded");
    const auto body = body_of(request);
    CHECK(body == service.rows().front().preview.form_body);
    CHECK(body.find("shout=%5B17%3A24%3A27%5D%5BFRQ+21096000%5D") != std::string::npos);
    CHECK(body.find("BER+04+SN+05&email=linker") != std::string::npos);
    CHECK(service.rows().front().state == ReportState::sending);

    CHECK(service.send(first).error == "This report was already handed to the network. A report is never sent twice.");
    CHECK(service.send(second).error == "Another report is being sent.");
    CHECK_FALSE(service.panel().can_send_one);

    // The outgoing row is never evicted, however full the window gets.
    for (std::uint64_t sequence = 3U; sequence < 3U + 2U * reporting_row_capacity; ++sequence)
    {
        static_cast<void>(fixture.add(sequence));
    }
    CHECK(std::ranges::count(service.rows(), first, &ReportingRowValue::id) == 1);
    CHECK(fixture.port.submitted.size() == 1U); // ingesting never posts
}

TEST_CASE("Outcomes are read conservatively and never retried", "[standalone-terminal][standalone-st11]")
{
    struct Case
    {
        HttpOutcome outcome;
        std::optional<std::uint16_t> status;
        ReportState expected;
    };
    const std::vector<Case> cases{
        {HttpOutcome::http_response, 200U, ReportState::http_accepted},
        {HttpOutcome::http_response, 204U, ReportState::http_accepted},
        {HttpOutcome::http_response, 403U, ReportState::http_refused},
        {HttpOutcome::http_response, std::nullopt, ReportState::unknown}, // missing
        {HttpOutcome::http_response, 0U, ReportState::unknown},           // malformed
        {HttpOutcome::http_response, 700U, ReportState::unknown},         // malformed
        {HttpOutcome::not_sent, std::nullopt, ReportState::not_sent},
        {HttpOutcome::cancelled_before_send, std::nullopt, ReportState::cancelled_before_send},
        {HttpOutcome::unknown, std::nullopt, ReportState::unknown},
    };
    for (const auto& item : cases)
    {
        Fixture fixture;
        auto& service = fixture.service;
        REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
        const auto id = fixture.add(1U);
        REQUIRE(service.send(id).applied);
        service.tick(); // nothing ready yet
        CHECK(service.rows().front().state == ReportState::sending);
        fixture.port.completion = fixture.port.answer(item.outcome, item.status);
        service.tick();
        CHECK(service.rows().front().state == item.expected);
        // No state, not even not_sent, sends the same report again.
        CHECK_FALSE(service.send(id).applied);
        CHECK(fixture.port.submitted.size() == 1U);
        if (item.expected == ReportState::http_accepted)
        {
            const auto panel = service.panel();
            REQUIRE_FALSE(panel.rows.empty());
            const auto& row = panel.rows.front();
            CHECK(row.state.starts_with("HTTP accepted ("));
            CHECK(row.detail.find("does not confirm the report was published") != std::string::npos);
        }
    }
}

TEST_CASE("A busy close keeps the binding and the ticket, and only a good close settles", "[standalone-terminal][standalone-st11]")
{
    Fixture fixture;
    auto& service = fixture.service;
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
    const auto first = fixture.add(1U);
    REQUIRE(service.send(first).applied);

    fixture.port.close_results.push_back(std::unexpected{ModuleStatus::busy});
    CHECK(service.close() == ModuleStatus::busy);
    CHECK(service.transport() == ReportingTransport::closing);
    CHECK(service.rows().front().state == ReportState::sending); // not a delivery result
    CHECK(service.rows().front().ticket);
    CHECK(service.counters().unknown == 0U);
    // The held port is never replaced or dropped while its close is owed.
    FakePort other;
    CHECK(service.transport_bound(other) == ModuleStatus::invalid);
    CHECK(service.transport_absent("gone") == ModuleStatus::invalid);
    CHECK(service.transport() == ReportingTransport::closing);

    // The good close hands back the completion the host never polled.
    HttpClientFinal final_state{};
    final_state.completion = fixture.port.answer(HttpOutcome::http_response, 200U);
    fixture.port.final_state = final_state;
    REQUIRE(service.close() == ModuleStatus::ok);
    CHECK(fixture.port.closes == 2);
    CHECK(service.rows().front().state == ReportState::http_accepted);
    CHECK(service.transport() == ReportingTransport::closed);
    CHECK(service.close() == ModuleStatus::ok); // once closed, nothing is owed
    CHECK(fixture.port.closes == 2);
    CHECK(other.closes == 0);
    CHECK(service.transport_bound(other) == ModuleStatus::invalid); // closed for this run

    const auto later = fixture.add(2U);
    CHECK(service.send(later).error == "Reporting is stopped for this run.");
    CHECK(fixture.port.submitted.size() == 1U);
}

TEST_CASE("Disable queued after Send wins and nothing is submitted", "[standalone-terminal][standalone-st11]")
{
    // The controller's worker takes its queued commands exactly this way.
    Fixture fixture;
    auto& service = fixture.service;
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
    const auto id = fixture.add(1U);
    ReportingRequests requests;
    REQUIRE(requests.request_send(id).applied);
    CHECK(requests.request_send(id).error == "A send is already waiting for the network provider.");
    requests.request_close(); // before the worker ran

    fixture.port.close_results.push_back(std::unexpected{ModuleStatus::busy});
    const auto first = requests.take();
    REQUIRE(first.close);
    CHECK_FALSE(first.send); // the queued send was discarded
    requests.closed(service.close() == ModuleStatus::ok);
    CHECK(requests.owed()); // busy: retried on the tick, never forgotten
    CHECK_FALSE(requests.fresh());
    CHECK(requests.request_send(id).error == "Reporting is stopping for this run.");

    const auto retry = requests.take();
    REQUIRE(retry.close);
    requests.closed(service.close() == ModuleStatus::ok);
    CHECK_FALSE(requests.owed());
    CHECK_FALSE(requests.fresh());
    CHECK(requests.request_send(id).error == "Reporting is stopping for this run.");
    requests.request_close(); // after the close, nothing more is owed
    CHECK_FALSE(requests.take().close);

    CHECK(fixture.port.submitted.empty());
    CHECK(service.rows().front().state == ReportState::ready);
    CHECK_FALSE(service.rows().front().attempted);
}

TEST_CASE("A close without an outcome keeps the report as unknown", "[standalone-terminal][standalone-st11]")
{
    Fixture fixture;
    auto& service = fixture.service;
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
    const auto id = fixture.add(1U);
    REQUIRE(service.send(id).applied);
    REQUIRE(service.close() == ModuleStatus::ok); // the final state carries no completion
    CHECK(service.rows().front().state == ReportState::unknown);
    CHECK(service.counters().unknown == 1U);
    CHECK(service.panel().unknown == 1U);
}

TEST_CASE("Automatic reporting sends only new eligible live soundings and off preserves the flight", "[standalone-terminal][standalone-st11]")
{
    Fixture fixture;
    auto& service = fixture.service;
    static_cast<void>(fixture.add(1U)); // old manual preview must never become automatic backlog
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
    service.apply_settings({"KG7HF", "HFN", true});
    service.tick();
    CHECK(fixture.port.submitted.empty());
    auto replay = sounding(2U);
    replay.source_kind = AudioSourceKind::file;
    CHECK(service.ingest(replay) == ReportingIngest::added);
    auto call = sounding(3U);
    call.kind = AleRxObservationKind::call;
    CHECK(service.ingest(call) == ReportingIngest::not_a_sounding);
    auto partial = sounding(4U);
    partial.frame->chain_broken = true;
    CHECK(service.ingest(partial) == ReportingIngest::added);
    CHECK_FALSE(service.automatic_pending());

    const auto first = fixture.add(5U);
    const auto next = fixture.add(6U);
    CHECK(service.automatic_pending());
    CHECK(service.panel().queued == 2U);
    CHECK(service.panel().rows.back().state == "Queued automatically");
    CHECK(fixture.port.submitted.empty()); // ingest never reaches the port
    service.tick();
    REQUIRE(fixture.port.submitted.size() == 1U);
    CHECK(service.rows()[3].id == first);
    CHECK(service.rows()[3].attempted);
    CHECK_FALSE(service.automatic_pending()); // the ticket owns polling, no idle busy spin
    service.tick();
    CHECK(fixture.port.submitted.size() == 1U);

    service.apply_settings(station); // disable clears only pending automatic admission
    CHECK(service.sending());
    CHECK(service.panel().queued == 1U);
    fixture.port.completion = fixture.port.answer(HttpOutcome::unknown);
    service.tick();
    CHECK(service.counters().unknown == 1U);
    CHECK_FALSE(service.sending());
    service.apply_settings({"KG7HF", "HFN", true});
    service.tick();
    CHECK(fixture.port.submitted.size() == 1U); // neither unknown nor the old waiting row is retried
    CHECK_FALSE(service.automatic_pending());
    REQUIRE(service.send(next).applied); // no ticket was admitted for this row while it waited
    CHECK(fixture.port.submitted.size() == 2U);
    CHECK_FALSE(service.send(first).applied);
    CHECK(service.close() == ModuleStatus::ok);
}

TEST_CASE("Automatic reporting serializes completions and cancels old identity candidates before close", "[standalone-terminal][standalone-st11]")
{
    Fixture fixture;
    auto& service = fixture.service;
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
    service.apply_settings({"KG7HF", "HFN", true});
    static_cast<void>(fixture.add(1U));
    static_cast<void>(fixture.add(2U));
    service.tick();
    REQUIRE(fixture.port.submitted.size() == 1U);
    fixture.port.completion = fixture.port.answer(HttpOutcome::http_response, 200U);
    service.tick();
    CHECK(fixture.port.submitted.size() == 1U); // settling a ticket never admits the next in the same tick
    CHECK(service.automatic_pending());
    service.tick();
    REQUIRE(fixture.port.submitted.size() == 2U);
    fixture.port.completion = fixture.port.answer(HttpOutcome::http_response, 403U);
    service.tick();
    service.tick();
    CHECK(fixture.port.submitted.size() == 2U);
    CHECK(service.counters().accepted == 1U);
    CHECK(service.counters().refused == 1U);

    const auto old_preview = fixture.add(3U);
    fixture.port.submit_results.push_back(std::unexpected{ModuleStatus::busy});
    CHECK_FALSE(service.send(old_preview).applied); // manual Send consumes pending auto even on local refusal
    CHECK_FALSE(service.automatic_pending());
    CHECK(service.counters().automatic_skipped == 1U);
    const auto attempts = fixture.port.submission_attempts;
    service.tick();
    CHECK(fixture.port.submission_attempts == attempts);
    service.apply_settings({"KG7HF", "ALE", true});
    CHECK_FALSE(service.automatic_pending());
    CHECK_FALSE(service.rows().back().automatic_queued);
    CHECK(service.rows().back().id != old_preview);
    CHECK_FALSE(service.send(old_preview).applied);
    service.tick();
    CHECK(fixture.port.submitted.size() == 2U);
    static_cast<void>(fixture.add(4U));
    REQUIRE(service.automatic_pending());
    fixture.port.close_results.push_back(std::unexpected{ModuleStatus::busy});
    CHECK(service.close() == ModuleStatus::busy); // close wins before this candidate is admitted
    CHECK_FALSE(service.automatic_pending());
    CHECK(service.panel().queued == 0U);
    service.apply_settings({"KG7HF", "HFN", true});
    service.tick();
    CHECK(fixture.port.submitted.size() == 2U);
    CHECK(service.close() == ModuleStatus::ok);
    static_cast<void>(fixture.add(5U));
    CHECK_FALSE(service.automatic_pending());
    service.tick();
    CHECK(fixture.port.submitted.size() == 2U);
}

TEST_CASE("Automatic reporting exposes local skips and bounds the pending queue without retry", "[standalone-terminal][standalone-st11]")
{
    Fixture fixture;
    auto& service = fixture.service;
    service.apply_settings({"KG7HF", "HFN", true});
    static_cast<void>(fixture.add(1U));
    CHECK_FALSE(service.rows().back().automatic_queued);
    CHECK(service.panel().automatic_skipped == 1U); // unavailable provider is not an eternal queued caption
    REQUIRE(service.transport_bound(fixture.port) == ModuleStatus::ok);
    const auto refused = fixture.add(2U);
    fixture.port.submit_results.push_back(std::unexpected{ModuleStatus::busy});
    service.tick();
    CHECK(fixture.port.submission_attempts == 1U);
    CHECK_FALSE(service.automatic_pending());
    CHECK_FALSE(service.rows().back().attempted);
    CHECK(service.panel().automatic_skipped == 2U);
    CHECK(service.counters().refused == 0U); // local skip is not an HTTP rejection
    CHECK(service.rows().back().detail.starts_with("Automatic send skipped:"));
    service.tick();
    CHECK(fixture.port.submission_attempts == 1U);
    REQUIRE(service.send(refused).applied); // explicit manual recovery is still available
    for (std::uint64_t sequence = 3U; sequence < 3U + reporting_row_capacity; ++sequence)
    {
        static_cast<void>(fixture.add(sequence));
    }
    CHECK(service.rows().size() == reporting_row_capacity);
    CHECK(service.rows().front().id == refused); // never evict the in-flight row
    CHECK(service.panel().queued == reporting_row_capacity);
    CHECK(service.panel().automatic_skipped == 3U); // the oldest queued automatic row was evicted once
    CHECK(fixture.port.submitted.size() == 1U);
    CHECK(service.close() == ModuleStatus::ok);
    CHECK(service.panel().queued == 0U);
    service.tick();
    CHECK(fixture.port.submitted.size() == 1U);
}

TEST_CASE("An embedded modem's live reception names its own source, which then adds rows", "[standalone-terminal][standalone-st11]")
{
    // The PC's stamp for the modem's input, as the reception intake issues it.
    constexpr SessionStamp modem_source{41U, 1U};
    HeardReception heard{};
    heard.observation = sounding(1U, modem_source);
    heard.delivery = modem_app::station::EventDelivery::live; // qualified: this file's settings are named station
    heard.source = modem_app::station::Source::live;

    ReportingService service{std::string{endpoint}};
    service.apply_settings(station);
    CHECK(service.ingest(heard.observation) == ReportingIngest::inactive_producer); // what every embedded reception got before
    const auto producer = embedded_live_producer(heard);
    REQUIRE(producer.has_value());
    CHECK(*producer == modem_source);
    service.begin_producer(*producer);
    CHECK(service.ingest(heard.observation) == ReportingIngest::added);

    // A recovered, replayed, injected or unidentified reception activates nothing.
    auto recovered = heard;
    recovered.delivery = modem_app::station::EventDelivery::recovered;
    CHECK_FALSE(embedded_live_producer(recovered).has_value());
    auto replayed = heard;
    replayed.source = modem_app::station::Source::replay;
    CHECK_FALSE(embedded_live_producer(replayed).has_value());
    auto injected = heard;
    injected.source = modem_app::station::Source::injected;
    CHECK_FALSE(embedded_live_producer(injected).has_value());
    auto unidentified = heard;
    unidentified.observation.session = {0U, 1U};
    CHECK_FALSE(embedded_live_producer(unidentified).has_value());
}

} // namespace
} // namespace modem_test
