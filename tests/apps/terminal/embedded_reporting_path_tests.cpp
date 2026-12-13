/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The embedded reporting path, end to end below the screen: a stand-in modem
// that only retains its events (the firmware pushes none), the PC's remote
// provider reading them back, the reception intake, the producer activation
// and the reporting service, into a fake HTTP client port. Nothing here opens
// a serial port or a socket, and nothing is posted anywhere.
//
// The provider, the intake, embedded_live_producer(), reportable_reception()
// and the reporting service are the shipped code. The two steps between them
// are OperatorController's own (take_heard: adopt the producer, then append),
// repeated here in Host::take() because the controller reaches its station
// only through a loaded module and a real COM port.
#include "fake_modem.hpp"
#include "framework/identity.hpp"
#include "reception_intake.hpp"
#include "reporting_service.hpp"
#include "station_runtime.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;
namespace remote = modem_app::remote;
namespace st = modem_app::station;

constexpr std::string_view endpoint = "http://127.0.0.1:9/log";

// The HTTP client as the reporting service sees it. It takes every request and
// keeps it; the test answers each one as accepted.
class HttpSink final : public ReportingPort
{
public:
    ModuleResult<HttpTicket> submit(const HttpPostRequest& request) noexcept override
    {
        std::string body(request.body_size, '\0');
        std::ranges::transform(std::span{request.body}.first(request.body_size), body.begin(), [](std::byte value) { return static_cast<char>(value); });
        bodies.push_back(std::move(body));
        outstanding = true;
        return HttpTicket{++tickets};
    }
    ModuleResult<std::optional<HttpCompletion>> poll() noexcept override
    {
        if (!outstanding)
        {
            return std::optional<HttpCompletion>{};
        }
        outstanding = false;
        HttpCompletion done{};
        done.ticket = HttpTicket{tickets};
        done.outcome = HttpOutcome::http_response;
        done.http_status = std::uint16_t{200U};
        return std::optional<HttpCompletion>{done};
    }
    ModuleResult<HttpClientFinal> close() noexcept override { return HttpClientFinal{}; }

    std::vector<std::string> bodies{};
    std::uint64_t tickets{};
    bool outstanding{};
};

// A complete TWAS sounding as the modem's receiver publishes it, heard on its
// input `input_epoch`, with the modem's own UTC for the capture.
st::StationEvent sounding_event(std::uint64_t boot, std::uint64_t sequence, std::string_view origin, std::uint64_t input_epoch = 1U)
{
    auto event = FakeModem::reception_event(boot, sequence);
    event.meta.input_epoch = input_epoch;
    event.meta.channel_generation = 5U; // the confirmed tune it was heard on
    event.meta.source = st::Source::live;
    event.meta.sample = st::SamplePosition{1U, 48'000U * sequence};
    event.meta.time_basis = st::TimeBasis::capture;
    event.meta.utc = st::UtcTime{1'795'541'067'512 + static_cast<std::int64_t>(sequence) * 60'000, st::UtcSource::synchronized_external, 3U, 8U};
    auto* reception = std::get_if<st::Reception>(&event.body);
    REQUIRE(reception != nullptr);
    reception->observation_kind = st::ObservationKind::sounding;
    REQUIRE(reception->own.assign("KG7HF"));
    REQUIRE(reception->origin.assign(origin));
    reception->destination = {};
    reception->conclusion = st::Conclusion::twas;
    reception->flags = 0x03U; // origin and destination complete
    reception->first_sample = st::SamplePosition{1U, 48'000U * sequence};
    return event;
}

// The PC side of an embedded station, as far as reporting goes.
struct Host
{
    FakeModem modem{};
    ManualClock clock{};
    remote::RemoteClient client{modem, clock, remote::ClientIdentity{}};
    ReceptionIntake intake{};
    ExchangeEventContext context{};
    ReportingService service{std::string{endpoint}};
    HttpSink sink{};
    std::optional<SessionStamp> producer{};
    st::EventCursor cursor{};
    std::vector<HeardReception> heard{};

    Host()
    {
        REQUIRE(service.transport_bound(sink) == ModuleStatus::ok);
        service.apply_settings({"KG7HF", "HFN", true}); // automatic reporting on
        context.session = {detail::issue_identity(), 1U};
        context.exchange_id_base = 1'000U;
    }

    void run(std::uint64_t milliseconds)
    {
        for (std::uint64_t elapsed = 0U; elapsed < milliseconds; elapsed += 10U)
        {
            clock.advance_ms(10U);
            client.service();
            take();
        }
    }

    void connect()
    {
        client.connect("COM9");
        run(500U);
        REQUIRE(client.connection().phase == remote::ConnectionPhase::connected);
    }

    void lose_connection()
    {
        modem.fail_reads = true;
        client.service();
        REQUIRE(client.connection().phase == remote::ConnectionPhase::failed);
        modem.fail_reads = false;
    }

    // StationRuntime's event read and OperatorController::take_heard, in order.
    void take()
    {
        context.device = client.info().device_id;
        std::array<st::StationEvent, 8> out;
        for (;;)
        {
            const auto batch = client.read_events(cursor, out);
            if (batch.status == st::EventBatchStatus::reset_required)
            {
                cursor = {};
                continue;
            }
            if (batch.status != st::EventBatchStatus::ok || batch.written == 0U)
            {
                break;
            }
            for (std::size_t index = 0U; index < batch.written; ++index)
            {
                admit(out[index]);
            }
            cursor = batch.next_cursor;
        }
        service.tick(); // hands one queued report to the port
        service.tick(); // takes its answer
    }

    void admit(const st::StationEvent& event)
    {
        auto adapted = intake.admit(event, context, "Modem", true, clock.utc_unix_ms());
        if (!adapted)
        {
            return;
        }
        heard.push_back({std::move(adapted->observation), adapted->delivery, adapted->meta.source, adapted->time_basis});
        const auto& row = heard.back();
        // adopt_embedded_producer()
        if (const auto named = embedded_live_producer(row); named && (!producer || !(*producer == *named)))
        {
            producer = named;
            service.begin_producer(*named);
        }
        // append()
        if (reportable_reception(&row))
        {
            static_cast<void>(service.ingest(row.observation));
        }
    }

    [[nodiscard]] std::size_t posts_naming(std::string_view station) const
    {
        return static_cast<std::size_t>(std::ranges::count_if(sink.bodies, [station](const std::string& body) { return body.find(station) != std::string::npos; }));
    }
};

TEST_CASE("A sounding an embedded modem hears in this session is reported once; what was in its ring before is never reported", "[standalone-terminal][standalone-st11][embedded-report]")
{
    Host host;
    const auto boot = host.modem.state.boot;
    // Heard before the PC connected: in the ring, to be shown, never to be posted.
    host.modem.push_event(sounding_event(boot, 1U, "K1OLD"), true, false);
    host.modem.push_event(sounding_event(boot, 2U, "K2OLD"), true, false);
    host.connect();
    host.run(2'000U);
    REQUIRE(host.heard.size() == 2U); // both shown
    CHECK(host.heard[0].delivery == st::EventDelivery::recovered);
    CHECK(host.sink.bodies.empty());
    CHECK(host.service.rows().empty()); // not even a preview: no producer was activated by history

    // Heard now. The modem retains it and pushes nothing; the PC reads it back.
    host.modem.retain_event(sounding_event(boot, 3U, "VE3WHZ"));
    host.run(2'000U);
    REQUIRE(host.heard.size() == 3U);
    CHECK(host.heard[2].delivery == st::EventDelivery::live);
    REQUIRE(host.service.rows().size() == 1U);
    INFO(host.service.rows()[0].detail);
    REQUIRE(host.service.rows()[0].preview.eligible);
    REQUIRE(host.sink.bodies.size() == 1U);
    CHECK(host.posts_naming("VE3WHZ") == 1U);
    CHECK(host.posts_naming("K1OLD") == 0U);
    CHECK(host.posts_naming("K2OLD") == 0U);
    CHECK(host.service.counters().accepted == 1U);

    // Time passes, the PC keeps polling the same ring: nothing is posted twice.
    host.run(5'000U);
    CHECK(host.sink.bodies.size() == 1U);

    // A second new sounding from the same input: the same producer, one more post.
    host.modem.retain_event(sounding_event(boot, 4U, "KB1RGE"));
    host.run(2'000U);
    CHECK(host.sink.bodies.size() == 2U);
    CHECK(host.posts_naming("KB1RGE") == 1U);
    CHECK(host.posts_naming("VE3WHZ") == 1U);
}

TEST_CASE("After a reconnect, what the modem heard while the PC was away is shown and not reported", "[standalone-terminal][standalone-st11][embedded-report]")
{
    Host host;
    const auto boot = host.modem.state.boot;
    host.connect();
    host.modem.retain_event(sounding_event(boot, 1U, "VE3WHZ"));
    host.run(2'000U);
    REQUIRE(host.sink.bodies.size() == 1U);

    host.lose_connection();
    host.modem.retain_event(sounding_event(boot, 2U, "K1AWAY"));
    host.modem.retain_event(sounding_event(boot, 3U, "K2AWAY"));
    host.modem.state.session = 9U;
    host.client.connect("COM9");
    host.run(2'000U);
    REQUIRE(host.client.connection().phase == remote::ConnectionPhase::connected);
    REQUIRE(host.heard.size() == 3U); // the absence is shown, each event once
    CHECK(host.sink.bodies.size() == 1U);
    CHECK(host.posts_naming("K1AWAY") == 0U);
    CHECK(host.posts_naming("K2AWAY") == 0U);
    CHECK(host.posts_naming("VE3WHZ") == 1U); // and the earlier report is not sent again

    host.modem.retain_event(sounding_event(boot, 4U, "KB1RGE"));
    host.run(2'000U);
    REQUIRE(host.heard.size() == 4U);
    CHECK(host.sink.bodies.size() == 2U);
    CHECK(host.posts_naming("KB1RGE") == 1U);
}

TEST_CASE("A replayed or injected reception read in this session is not reported, and a call is not a sounding report", "[standalone-terminal][standalone-st11][embedded-report]")
{
    Host host;
    const auto boot = host.modem.state.boot;
    host.connect();

    auto replayed = sounding_event(boot, 1U, "K1PLAY");
    replayed.meta.source = st::Source::replay;
    host.modem.retain_event(replayed);
    auto injected = sounding_event(boot, 2U, "K2TEST");
    injected.meta.source = st::Source::injected;
    host.modem.retain_event(injected);
    auto call = sounding_event(boot, 3U, "K3CALL");
    auto* call_body = std::get_if<st::Reception>(&call.body);
    REQUIRE(call_body != nullptr);
    call_body->observation_kind = st::ObservationKind::call;
    host.modem.retain_event(call);
    host.run(3'000U);
    REQUIRE(host.heard.size() == 3U);
    CHECK(host.sink.bodies.empty());

    host.modem.retain_event(sounding_event(boot, 4U, "VE3WHZ"));
    host.run(2'000U);
    CHECK(host.sink.bodies.size() == 1U);
    CHECK(host.posts_naming("VE3WHZ") == 1U);
}

TEST_CASE("The report an embedded sounding makes has the fields a sounding heard on this PC makes", "[standalone-terminal][standalone-st11][embedded-report]")
{
    Host host;
    const auto boot = host.modem.state.boot;
    host.connect();
    host.modem.retain_event(sounding_event(boot, 1U, "VE3WHZ"));
    host.run(2'000U);
    REQUIRE(host.heard.size() == 1U);
    REQUIRE(host.sink.bodies.size() == 1U);

    // The same observation given to a second service the way this PC's own
    // receiver gives one: an activated producer and ingest. The body is the same.
    ReportingService native{std::string{endpoint}};
    HttpSink native_sink;
    REQUIRE(native.transport_bound(native_sink) == ModuleStatus::ok);
    native.apply_settings({"KG7HF", "HFN", true});
    native.begin_producer(host.heard[0].observation.session);
    REQUIRE(native.ingest(host.heard[0].observation) == ReportingIngest::added);
    native.tick();
    REQUIRE(native_sink.bodies.size() == 1U);
    CHECK(native_sink.bodies[0] == host.sink.bodies[0]);
}

} // namespace
} // namespace modem_test
