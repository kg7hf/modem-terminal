/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fake_modem.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>

namespace modem_test
{
namespace
{

struct Rig
{
    FakeModem modem{};
    ManualClock clock{};
    remote::RemoteClient client{modem, clock, remote::ClientIdentity{}};

    // Runs the client for `milliseconds` of fake time in 10 ms turns.
    void run(std::uint64_t milliseconds)
    {
        for (std::uint64_t elapsed = 0U; elapsed < milliseconds; elapsed += 10U)
        {
            clock.advance_ms(10U);
            client.service();
        }
    }

    void connect()
    {
        client.connect("COM9");
        run(200U);
    }

    [[nodiscard]] unsigned count(st::Operation operation) const { return static_cast<unsigned>(std::ranges::count(modem.request_ops, static_cast<std::uint16_t>(operation))); }

    // A request built from the current snapshot, as the screen would.
    st::StationRequestView request_for(st::Operation operation, std::uint64_t correlation)
    {
        st::Snapshot snapshot;
        const auto copy = client.copy_snapshot(0U, snapshot);
        REQUIRE(copy.status == st::SnapshotStatus::current);
        st::StationRequestView view{};
        view.correlation = correlation;
        view.operation = operation;
        view.binding = snapshot.binding;
        view.scope = snapshot.scope;
        return view;
    }

    std::vector<st::StationCommandResult> results()
    {
        std::array<st::StationCommandResult, 8> buffer;
        const auto taken = client.poll_results(buffer);
        return {buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(taken.written)};
    }
};

} // namespace

TEST_CASE("Connecting resets the port, shakes hands and reads the modem without sending any station command", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    CHECK(rig.modem.opens == 1U);
    CHECK(rig.modem.resets == 1U);
    const auto connection = rig.client.connection();
    REQUIRE(connection.phase == remote::ConnectionPhase::connected);
    CHECK(connection.port == "COM9");

    // The only traffic is the session's own: Hello, heartbeat, UTC, snapshot, history.
    for (const auto code : rig.modem.request_ops)
    {
        const auto operation = static_cast<st::Operation>(code);
        CHECK_FALSE(st::is_station_command(operation));
    }
    CHECK(rig.count(st::Operation::hello) == 1U);
    CHECK(rig.count(st::Operation::heartbeat) >= 1U);
    CHECK(rig.count(st::Operation::get_snapshot) >= 1U);
    CHECK(rig.modem.request_headers.front().session == 0U); // Hello is the only pre-session request.
    CHECK(rig.modem.request_headers.front().boot == 0U);
    for (std::size_t index = 1U; index < rig.modem.request_headers.size(); ++index)
    {
        CHECK(rig.modem.request_headers[index].session == rig.modem.state.session);
        CHECK(rig.modem.request_headers[index].boot == rig.modem.state.boot);
        CHECK(rig.modem.request_headers[index].request > rig.modem.request_headers[index - 1U].request);
    }

    const auto info = rig.client.info();
    CHECK(info.location == st::StationLocation::remote);
    CHECK(info.binding != 0U);
    CHECK(info.connection == st::Readiness::ready);
    CHECK(info.firmware.view() == "fake-firmware 1");
    CHECK(info.session_id == rig.modem.state.session);
    CHECK(info.boot_id == rig.modem.state.boot);
    CHECK(info.capabilities.size() == rig.modem.state.capabilities.size());

    st::Snapshot snapshot;
    const auto copy = rig.client.copy_snapshot(0U, snapshot);
    CHECK(copy.status == st::SnapshotStatus::current);
    CHECK(snapshot.binding == info.binding);
    CHECK(snapshot.scope == rig.modem.state.scope);
    CHECK(rig.client.copy_snapshot(copy.revision, snapshot).status == st::SnapshotStatus::unchanged);
}

TEST_CASE("The handshake works when the modem's bytes arrive one at a time", "[remote-serial][client]")
{
    Rig rig;
    rig.modem.read_chunk = 1U;
    rig.client.connect("COM9");
    rig.run(3000U);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::connected);
}

TEST_CASE("The PC's UTC is given to the modem from a measured GetTime, once the session is up", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    CHECK(rig.count(st::Operation::get_time) == 1U);
    CHECK(rig.count(st::Operation::set_utc) == 1U);
    CHECK(rig.modem.last_set_utc_reference == rig.modem.last_get_time_request);
    CHECK(rig.modem.last_set_utc_expected_revision == 0U);
    CHECK(rig.modem.last_set_utc_anchor_ms > 1'799'000'000'000U);
    CHECK(rig.client.connection().utc_synchronized);
    // It is repeated after the period, with the revision the modem now holds.
    rig.run(301'000U);
    CHECK(rig.count(st::Operation::set_utc) == 2U);
    CHECK(rig.modem.last_set_utc_expected_revision == 1U);
}

TEST_CASE("A PC clock step during the exchange is not sent as a measurement", "[remote-serial][client]")
{
    Rig rig;
    rig.client.connect("COM9");
    // The clock steps by a second between the two readings of the exchange.
    rig.run(20U);
    rig.clock.step_utc(1000);
    rig.run(200U);
    // Whatever was measured across the step is not trusted; a later exchange succeeds.
    rig.run(31'000U);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::connected);
}

TEST_CASE("A command is sent once, answered accepted then completed, and the state follows", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    auto view = rig.request_for(st::Operation::set_receive_enabled, 11U);
    view.enabled = true;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.run(300U);
    const auto done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[0].correlation == 11U);
    CHECK(done[0].outcome.phase == st::Phase::accepted);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    CHECK(done[1].origin == st::ResultOrigin::station);
    CHECK(done[1].binding == view.binding);
    CHECK(rig.count(st::Operation::set_receive_enabled) == 1U);
    st::Snapshot snapshot;
    REQUIRE(rig.client.copy_snapshot(0U, snapshot).status == st::SnapshotStatus::current);
    CHECK(snapshot.receive == st::ReceivePhase::receiving);
}

namespace
{

st::Settings pc_settings()
{
    st::Settings settings{};
    REQUIRE(settings.profile_name.assign("Field list"));
    REQUIRE(settings.own.assign("KG7HF"));
    st::Channel channel{};
    REQUIRE(channel.id.assign("C0"));
    REQUIRE(channel.name.assign("Twenty"));
    channel.frequency_hz = 14'109'000U;
    channel.tx_allowed = true;
    REQUIRE(settings.channels.push_back(channel));
    return settings;
}

} // namespace

TEST_CASE("The modem's settings record is read when asked, and a modem with none says so", "[remote-serial][client][settings]")
{
    Rig rig;
    rig.modem.state.settings = st::SettingsRecord{5U, pc_settings()};
    rig.connect();
    auto view = rig.request_for(st::Operation::read_settings, 31U);
    view.settings_selector = st::SettingsSelector::active;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.run(300U);
    auto done = rig.results();
    REQUIRE(!done.empty());
    REQUIRE(done.back().outcome.phase == st::Phase::completed);
    REQUIRE(done.back().settings.has_value());
    CHECK(done.back().settings->revision == 5U);
    CHECK(done.back().settings->settings == pc_settings());

    rig.modem.state.settings.reset();
    view.correlation = 32U;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(!done.empty());
    CHECK(done.back().outcome.phase == st::Phase::rejected);
    CHECK_FALSE(done.back().settings.has_value());
}

TEST_CASE("A durable Apply of the PC settings goes out once with its mode and settings, and completes", "[remote-serial][client][settings]")
{
    Rig rig;
    rig.modem.state.settings = st::SettingsRecord{2U, st::Settings{}};
    rig.connect();
    const auto sent = pc_settings();
    auto view = rig.request_for(st::Operation::apply_settings, 41U);
    view.apply_mode = st::ApplyMode::durable;
    view.candidate = &sent;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.run(300U);
    const auto done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[0].outcome.phase == st::Phase::accepted);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    CHECK(rig.modem.state.apply_count == 1U);
    CHECK(rig.modem.state.last_apply_mode == 1U); // Durable: saved on the modem, then made active.
    REQUIRE(rig.modem.state.last_applied.has_value());
    // What arrived is what the PC holds, field for field, in the schema this
    // modem reads: it is firmware from before the link timeout, so schema 1.
    CHECK(rig.modem.state.last_applied->schema == st::settings_schema_without_link_timeout);
    CHECK(st::at_current_schema(*rig.modem.state.last_applied) == sent);
    CHECK(st::at_current_schema(rig.modem.state.settings->settings) == sent);
}

TEST_CASE("The client asks for ALE1 1.0 to 1.2 and takes the version the modem grants", "[remote-serial][client][link-timeout]")
{
    Rig rig;
    const auto minor = static_cast<std::uint8_t>(GENERATE(0, 1, 2));
    INFO(static_cast<int>(minor));
    rig.modem.state.highest_minor = minor;
    rig.connect();
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    CHECK(rig.modem.state.asked_min_minor == 0U);
    CHECK(rig.modem.state.asked_max_minor == 2U);
    CHECK(rig.modem.state.session_minor == minor);

    // The link timeout is offered by a 1.2 modem and by no other.
    const auto info = rig.client.info();
    CHECK(((info.station_features & st::feature_link_timeout) != 0U) == (minor == 2U));
    // A 1.1 or 1.2 modem lists the two radio operations, and they are kept, each
    // by its own number. A 1.0 modem lists neither. Nothing else above
    // ReadEvents is reported.
    const auto is_radio = [](const st::Capability& capability) { return capability.operation == st::Operation::read_radio || capability.operation == st::Operation::apply_radio; };
    const auto radio = static_cast<std::size_t>(std::ranges::count_if(info.capabilities.values(), is_radio));
    CHECK(radio == (minor >= 1U ? 2U : 0U));
    CHECK(info.capabilities.size() == rig.modem.state.capabilities.size() + radio);
    CHECK(std::ranges::none_of(info.capabilities.values(), [&is_radio](const st::Capability& capability) { return capability.operation > st::Operation::read_events && !is_radio(capability); }));
}

TEST_CASE("A Hello answer whose version and link timeout feature disagree is refused", "[remote-serial][client][link-timeout]")
{
    Rig rig;
    SECTION("the feature without ALE1 1.2")
    {
        rig.modem.state.highest_minor = 1U;
        rig.modem.state.answer_features = st::feature_link_timeout;
    }
    SECTION("ALE1 1.2 without the feature")
    {
        rig.modem.state.highest_minor = 2U;
        rig.modem.state.answer_features = std::uint16_t{0U};
    }
    SECTION("a version above the one asked for")
    {
        rig.modem.state.highest_minor = 2U;
        rig.modem.state.answer_minor = std::uint8_t{3U};
    }
    rig.client.connect("COM9");
    rig.run(500U);
    CHECK(rig.client.connection().phase != remote::ConnectionPhase::connected);
    CHECK(rig.client.info().connection != st::Readiness::ready);
}

TEST_CASE("A modem with the link timeout is sent and read at schema 2, value included", "[remote-serial][client][settings][link-timeout]")
{
    Rig rig;
    rig.modem.state.highest_minor = 2U;
    auto held = pc_settings();
    held.link_timeout_seconds = 600U;
    rig.modem.state.settings = st::SettingsRecord{5U, held};
    rig.connect();

    auto read = rig.request_for(st::Operation::read_settings, 61U);
    read.settings_selector = st::SettingsSelector::active;
    REQUIRE(rig.client.submit(read) == st::SubmitStatus::accepted);
    rig.run(300U);
    auto done = rig.results();
    REQUIRE(!done.empty());
    REQUIRE(done.back().settings.has_value());
    CHECK(done.back().settings->settings == held);
    CHECK(done.back().settings->settings.link_timeout_seconds == 600U);

    const auto seconds = GENERATE(0U, 1U, 30U, 3600U);
    INFO(seconds);
    auto sent = pc_settings();
    sent.link_timeout_seconds = seconds;
    auto apply = rig.request_for(st::Operation::apply_settings, 62U);
    apply.apply_mode = st::ApplyMode::durable;
    apply.candidate = &sent;
    REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    REQUIRE(rig.modem.state.last_applied.has_value());
    CHECK(rig.modem.state.last_applied->schema == st::settings_schema);
    CHECK(*rig.modem.state.last_applied == sent);

    // A record the PC still holds at schema 1 means the default and goes out at schema 2.
    auto earlier = pc_settings();
    earlier.schema = st::settings_schema_without_link_timeout;
    apply.correlation = 63U;
    apply.candidate = &earlier;
    REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    CHECK(*rig.modem.state.last_applied == pc_settings());
}

TEST_CASE("A settings record that is not in the schema of the session is not taken as the station's settings", "[remote-serial][client][settings][link-timeout]")
{
    Rig rig;
    auto held = pc_settings();
    std::string_view expected = "The modem's settings are not in the schema of this session.";
    SECTION("schema 1 in an ALE1 1.2 session")
    {
        rig.modem.state.highest_minor = 2U;
        rig.modem.state.read_schema = st::settings_schema_without_link_timeout;
    }
    SECTION("schema 2 in an ALE1 1.0 session")
    {
        rig.modem.state.highest_minor = 0U;
        rig.modem.state.read_schema = st::settings_schema;
    }
    SECTION("schema 2 in an ALE1 1.1 session")
    {
        rig.modem.state.highest_minor = 1U;
        rig.modem.state.read_schema = st::settings_schema;
    }
    SECTION("a schema above the current one in an ALE1 1.2 session")
    {
        rig.modem.state.highest_minor = 2U;
        rig.modem.state.read_schema = std::uint16_t{3U};
    }
    SECTION("schema 0 in an ALE1 1.0 session")
    {
        rig.modem.state.highest_minor = 0U;
        rig.modem.state.read_schema = std::uint16_t{0U};
    }
    SECTION("the session's schema with a link timeout above an hour")
    {
        rig.modem.state.highest_minor = 2U;
        held.link_timeout_seconds = st::max_link_timeout_seconds + 1U;
        expected = "The modem's settings are not valid: the link timeout is out of range.";
    }
    rig.modem.state.settings = st::SettingsRecord{5U, held};
    rig.connect();

    auto read = rig.request_for(st::Operation::read_settings, 91U);
    read.settings_selector = st::SettingsSelector::active;
    REQUIRE(rig.client.submit(read) == st::SubmitStatus::accepted);
    rig.run(300U);

    // The record is not handed on, with the default filled in or otherwise: the
    // session ends and the command is settled with the reason.
    const auto connection = rig.client.connection();
    CHECK(connection.phase == remote::ConnectionPhase::failed);
    CHECK(connection.diagnostic == expected);
    const auto done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK_FALSE(done[0].settings.has_value());
    CHECK(done[0].origin == st::ResultOrigin::provider);
    CHECK(done[0].outcome.phase == st::Phase::unknown);
    CHECK(done[0].outcome.diagnostic.view() == expected);
}

TEST_CASE("A modem from before the link timeout is sent schema 1, and a value it cannot hold is refused here and never sent", "[remote-serial][client][settings][link-timeout]")
{
    Rig rig;
    rig.modem.state.highest_minor = static_cast<std::uint8_t>(GENERATE(0, 1));
    rig.modem.state.settings = st::SettingsRecord{5U, pc_settings()};
    rig.connect();

    // Its record reads as the current schema with the default timeout.
    auto read = rig.request_for(st::Operation::read_settings, 71U);
    read.settings_selector = st::SettingsSelector::active;
    REQUIRE(rig.client.submit(read) == st::SubmitStatus::accepted);
    rig.run(300U);
    auto done = rig.results();
    REQUIRE(!done.empty());
    REQUIRE(done.back().settings.has_value());
    CHECK(done.back().settings->settings.schema == st::settings_schema);
    CHECK(done.back().settings->settings.link_timeout_seconds == st::default_link_timeout_seconds);
    CHECK(done.back().settings->settings == pc_settings());

    // The default goes out as a schema 1 record, which this modem accepts.
    const auto plain = pc_settings();
    auto apply = rig.request_for(st::Operation::apply_settings, 72U);
    apply.apply_mode = st::ApplyMode::durable;
    apply.candidate = &plain;
    REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    CHECK(rig.modem.state.apply_count == 1U);
    CHECK(rig.modem.state.last_applied->schema == st::settings_schema_without_link_timeout);

    // Any other value, and the disabled timer, are refused by name. Nothing is sent.
    for (const auto seconds : {0U, 29U, 600U})
    {
        INFO(seconds);
        auto wanted = pc_settings();
        wanted.link_timeout_seconds = seconds;
        apply.correlation = 80U + seconds;
        apply.candidate = &wanted;
        REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
        rig.run(300U);
        done = rig.results();
        REQUIRE(done.size() == 1U);
        CHECK(done[0].origin == st::ResultOrigin::provider);
        CHECK(done[0].outcome.phase == st::Phase::rejected);
        CHECK(done[0].outcome.status == st::Status::unsupported);
        CHECK(done[0].outcome.diagnostic.view() == "This modem's firmware has no link timeout setting.");
        REQUIRE(done[0].outcome.errors.size() == 1U);
        CHECK(done[0].outcome.errors.values()[0].field == 34U); // 27 to 33 are the modem's radio setup
        CHECK(done[0].outcome.errors.values()[0].status == st::Status::unsupported);
    }
    CHECK(rig.modem.state.apply_count == 1U);
    CHECK(rig.count(st::Operation::apply_settings) == 1U);
}

TEST_CASE("A refused Apply carries the modem's reason and field errors, and nothing is sent twice", "[remote-serial][client][settings]")
{
    Rig rig;
    rig.modem.state.settings = st::SettingsRecord{2U, st::Settings{}};
    rig.connect();
    const auto sent = pc_settings();

    // Scanning: busy, with the modem's own words.
    rig.modem.state.apply_status = st::Status::busy;
    rig.modem.state.apply_diagnostic = "stop the scan before changing the channel plan";
    auto view = rig.request_for(st::Operation::apply_settings, 51U);
    view.apply_mode = st::ApplyMode::durable;
    view.candidate = &sent;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.run(300U);
    auto done = rig.results();
    REQUIRE(!done.empty());
    CHECK(done.back().outcome.phase == st::Phase::rejected);
    CHECK(done.back().outcome.status == st::Status::busy);
    CHECK(done.back().outcome.diagnostic.view() == "stop the scan before changing the channel plan");

    // A bad channel frequency: field 8, against the channel's id.
    rig.modem.state.apply_status = st::Status::invalid;
    rig.modem.state.apply_diagnostic.clear();
    st::FieldError error{8U, std::nullopt, std::nullopt, st::Status::invalid};
    st::Id id{};
    REQUIRE(id.assign("C0"));
    error.element = id;
    rig.modem.state.apply_errors = {error};
    view.correlation = 52U;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(!done.empty());
    REQUIRE(done.back().outcome.errors.size() == 1U);
    CHECK(done.back().outcome.errors.values()[0].field == 8U);
    CHECK(done.back().outcome.errors.values()[0].element->view() == "C0");
    CHECK(rig.modem.state.apply_count == 2U);                    // Each Apply was sent once, never resent.
    CHECK(rig.modem.state.settings->settings == st::Settings{}); // The modem kept its own.
}

TEST_CASE("A command the modem did not advertise is refused here and never sent", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    auto call = rig.request_for(st::Operation::call, 12U);
    call.peer = "W1AW";
    CHECK(rig.client.submit(call) == st::SubmitStatus::unsupported);
    auto sound = rig.request_for(st::Operation::sound, 13U);
    CHECK(rig.client.submit(sound) == st::SubmitStatus::unsupported);
    // A variant the modem did not list is refused too: Scan lists all four, SetReceive both.
    rig.run(100U);
    CHECK(rig.count(st::Operation::call) == 0U);
    CHECK(rig.count(st::Operation::sound) == 0U);
    CHECK(rig.results().empty());
}

TEST_CASE("A Call the modem offers on a stopped scan is sent once, and the PC sends no Scan command for it", "[remote-serial][client]")
{
    // The modem decides whether its channel can carry a call. With the scan stopped on a
    // confirmed, TX-permitted channel it offers Call; the PC must not ask for a held scan
    // of its own, and must not start or hold the scan to make the call.
    Rig rig;
    rig.modem.state.capabilities.push_back({st::Operation::call, 3U});
    rig.modem.state.receive = st::ReceivePhase::receiving;
    rig.modem.state.scan = st::ScanPhase::stopped;
    rig.modem.state.offer_call = true;
    rig.connect();

    st::Snapshot snapshot;
    REQUIRE(rig.client.copy_snapshot(0U, snapshot).status == st::SnapshotStatus::current);
    CHECK(snapshot.scan == st::ScanPhase::stopped);
    const auto offered = std::ranges::find_if(snapshot.actions.values(), [](const st::ActionState& action) { return action.operation == st::Operation::call && action.variant == 0U; });
    REQUIRE(offered != snapshot.actions.values().end());
    CHECK(offered->available);
    CHECK(offered->reason == st::Inhibit::none);

    auto call = rig.request_for(st::Operation::call, 61U);
    call.peer = "KG7HF";
    REQUIRE(rig.client.submit(call) == st::SubmitStatus::accepted);
    rig.run(300U);
    const auto done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[0].outcome.phase == st::Phase::accepted);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    CHECK(rig.modem.state.call_count == 1U);
    CHECK(rig.modem.state.last_call_peer == "KG7HF");
    CHECK(rig.count(st::Operation::call) == 1U);
    CHECK(rig.count(st::Operation::scan) == 0U);
    REQUIRE(rig.client.copy_snapshot(0U, snapshot).status == st::SnapshotStatus::current);
    CHECK(snapshot.scan == st::ScanPhase::stopped);
}

TEST_CASE("A Call the modem does not offer on a stopped scan stays unavailable in the snapshot", "[remote-serial][client]")
{
    // The same stopped scan with no confirmed channel: the modem lists no Call, so the
    // screen has none to enable.
    Rig rig;
    rig.modem.state.capabilities.push_back({st::Operation::call, 3U});
    rig.modem.state.receive = st::ReceivePhase::receiving;
    rig.modem.state.scan = st::ScanPhase::stopped;
    rig.connect();
    st::Snapshot snapshot;
    REQUIRE(rig.client.copy_snapshot(0U, snapshot).status == st::SnapshotStatus::current);
    CHECK(std::ranges::none_of(snapshot.actions.values(), [](const st::ActionState& action) { return action.operation == st::Operation::call && action.available; }));
}

TEST_CASE("A command built for another binding is stale and a duplicate correlation is invalid", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    auto view = rig.request_for(st::Operation::set_receive_enabled, 21U);
    view.enabled = true;
    auto stale = view;
    stale.binding += 1000U;
    CHECK(rig.client.submit(stale) == st::SubmitStatus::stale);
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    CHECK(rig.client.submit(view) == st::SubmitStatus::invalid);
    view.correlation = 0U;
    CHECK(rig.client.submit(view) == st::SubmitStatus::invalid);
}

TEST_CASE("A command cannot be submitted before the modem's state is known", "[remote-serial][client]")
{
    Rig rig;
    st::StationRequestView view{};
    view.correlation = 1U;
    view.binding = 1U;
    view.operation = st::Operation::stop_ale;
    CHECK(rig.client.submit(view) == st::SubmitStatus::unavailable);
    rig.client.connect("COM9");
    CHECK(rig.client.submit(view) == st::SubmitStatus::unavailable); // handshaking
}

TEST_CASE("When the modem stops answering, the connection fails and a sent command is an unknown outcome, never resent", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    rig.modem.answer_commands = false;
    auto view = rig.request_for(st::Operation::set_receive_enabled, 31U);
    view.enabled = true;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.run(200U);
    const auto sent = rig.count(st::Operation::set_receive_enabled);
    CHECK(sent == 1U);
    rig.modem.answer_heartbeats = false;
    rig.run(4000U);
    const auto connection = rig.client.connection();
    REQUIRE(connection.phase == remote::ConnectionPhase::failed);
    CHECK(connection.diagnostic == "The modem stopped answering.");
    CHECK(rig.modem.closed);
    const auto lost = rig.results();
    REQUIRE(lost.size() == 1U);
    CHECK(lost[0].correlation == 31U);
    CHECK(lost[0].outcome.phase == st::Phase::unknown);
    CHECK(lost[0].outcome.status == st::Status::unknown_outcome);
    CHECK(lost[0].origin == st::ResultOrigin::provider);
    CHECK(rig.count(st::Operation::set_receive_enabled) == sent); // not repeated

    // The last state is kept, marked as not the modem's present one.
    st::Snapshot snapshot;
    REQUIRE(rig.client.copy_snapshot(0U, snapshot).status == st::SnapshotStatus::current);
    CHECK(snapshot.rx_readiness == st::Readiness::unavailable);
    CHECK(rig.client.info().connection == st::Readiness::faulted);
    CHECK(rig.client.lifecycle().phase == st::LifecyclePhase::faulted);
    CHECK(rig.client.lifecycle().drained);
}

TEST_CASE("A command queued but not yet sent is refused as stale when the connection ends", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    auto view = rig.request_for(st::Operation::set_receive_enabled, 41U);
    view.enabled = true;
    REQUIRE(rig.client.submit(view) == st::SubmitStatus::accepted);
    rig.modem.fail_reads = true; // The port fails before the next turn sends it.
    rig.client.service();
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::failed);
    const auto done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].outcome.phase == st::Phase::rejected);
    CHECK(done[0].outcome.status == st::Status::stale);
    CHECK(rig.count(st::Operation::set_receive_enabled) == 0U);
}

TEST_CASE("Detach sends queued cleanup before Detach but rejects ordinary unsent commands", "[remote-serial][client]")
{
    Rig rig;
    rig.modem.state.policy = st::LossPolicy::continue_operation;
    rig.connect();
    auto ordinary = rig.request_for(st::Operation::set_receive_enabled, 401U);
    ordinary.enabled = true;
    auto cleanup = rig.request_for(st::Operation::stop_ale, 402U);
    auto disable = rig.request_for(st::Operation::set_transmit_enabled, 407U);
    disable.enabled = false;
    REQUIRE(rig.client.submit(ordinary) == st::SubmitStatus::accepted);
    REQUIRE(rig.client.submit(cleanup) == st::SubmitStatus::accepted);
    REQUIRE(rig.client.submit(disable) == st::SubmitStatus::accepted);
    REQUIRE(rig.client.request_detach() == st::DetachStatus::started);
    rig.run(500U);
    const auto results = rig.results();
    REQUIRE(results.size() == 5U);
    CHECK(results.front().correlation == 401U);
    CHECK(results.front().outcome.phase == st::Phase::rejected);
    for (const auto correlation : {402U, 407U})
    {
        CHECK(std::ranges::count_if(results, [correlation](const auto& result)
        { return result.correlation == correlation && result.outcome.phase == st::Phase::completed; }) == 1);
    }
    CHECK(rig.count(st::Operation::set_receive_enabled) == 0U);
    const auto stop = std::ranges::find(rig.modem.request_ops, std::to_underlying(st::Operation::stop_ale));
    const auto tx = std::ranges::find(rig.modem.request_ops, std::to_underlying(st::Operation::set_transmit_enabled));
    const auto detach = std::ranges::find(rig.modem.request_ops, std::to_underlying(st::Operation::detach));
    REQUIRE(detach != rig.modem.request_ops.end());
    CHECK(stop < detach);
    CHECK(tx < detach);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::detached);
    CHECK(rig.results().empty());
}

TEST_CASE("Unanswered cleanup waits within a bound then detaches without retrying", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    rig.modem.answer_commands = false;
    auto cleanup = rig.request_for(st::Operation::stop_ale, 408U);
    REQUIRE(rig.client.submit(cleanup) == st::SubmitStatus::accepted);
    REQUIRE(rig.client.request_detach() == st::DetachStatus::started);
    rig.run(990U);
    CHECK(rig.count(st::Operation::stop_ale) == 1U);
    CHECK(rig.count(st::Operation::detach) == 0U);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::detaching);
    rig.run(40U);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::detached);
    CHECK(rig.count(st::Operation::detach) == 1U);
    const auto done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK(done.front().correlation == 408U);
    CHECK(done.front().outcome.status == st::Status::unknown_outcome);
}

TEST_CASE("Healthy heartbeats do not hide a missing snapshot UTC or event response", "[remote-serial][client]")
{
    for (const auto operation : {st::Operation::get_snapshot, st::Operation::get_time, st::Operation::set_utc, st::Operation::read_events})
    {
        Rig rig;
        rig.modem.withhold_response = operation;
        rig.connect();
        rig.run(6000U);
        CHECK(rig.count(st::Operation::heartbeat) > 1U);
        CHECK((rig.client.connection().phase == remote::ConnectionPhase::connected || rig.client.connection().phase == remote::ConnectionPhase::reading));
        CHECK_FALSE(rig.modem.closed);
        CHECK(rig.count(operation) == 1U);
        CHECK(rig.client.connection().diagnostic == "Timed out sending a request or waiting for its response; the session remains connected.");
        rig.run(20000U);
        CHECK(rig.count(operation) == 1U);
        rig.modem.withhold_response.reset();
        rig.run(10000U);
        CHECK(rig.client.connection().phase == remote::ConnectionPhase::connected);
        CHECK_FALSE(rig.modem.closed);
    }
}

TEST_CASE("Missing command responses have distinct admission and completion budgets without retransmission", "[remote-serial][client]")
{
    for (const bool accepted : {false, true})
    {
        Rig rig;
        rig.connect();
        rig.modem.withhold_response = st::Operation::set_receive_enabled;
        rig.modem.accept_withheld_command = accepted;
        auto request = rig.request_for(st::Operation::set_receive_enabled, 403U);
        request.enabled = true;
        REQUIRE(rig.client.submit(request) == st::SubmitStatus::accepted);
        rig.run(6000U);
        if (accepted)
        {
            REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
            rig.run(175000U);
        }
        REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
        const auto results = rig.results();
        REQUIRE(results.size() == (accepted ? 2U : 1U));
        CHECK(results.back().correlation == 403U);
        CHECK(results.back().outcome.phase == st::Phase::unknown);
        CHECK(results.back().outcome.status == st::Status::unknown_outcome);
        CHECK(rig.count(st::Operation::set_receive_enabled) == 1U);
        REQUIRE(rig.modem.reply_to_last(st::Operation::set_receive_enabled, st::Phase::completed));
        rig.run(20U);
        CHECK(rig.results().empty());
        auto next = rig.request_for(st::Operation::stop_ale, 409U);
        REQUIRE(rig.client.submit(next) == st::SubmitStatus::accepted);
        rig.run(20U);
        const auto next_results = rig.results();
        REQUIRE(next_results.size() == 2U);
        CHECK(next_results.back().outcome.phase == st::Phase::completed);
        CHECK_FALSE(rig.modem.closed);
    }
}

TEST_CASE("Accepted completion expires at 180 seconds even after another accepted result", "[remote-serial][client]")
{
    for (const bool repeat_accepted : {false, true})
    {
        Rig rig;
        rig.connect();
        rig.modem.withhold_response = st::Operation::set_receive_enabled;
        rig.modem.accept_withheld_command = true;
        auto request = rig.request_for(st::Operation::set_receive_enabled, 404U);
        request.enabled = true;
        REQUIRE(rig.client.submit(request) == st::SubmitStatus::accepted);
        rig.run(20U); // Stage on the first turn, consume accepted on the second.
        const auto first = rig.results();
        REQUIRE(first.size() == 1U);
        REQUIRE(first.front().outcome.phase == st::Phase::accepted);
        rig.run(90000U);
        if (repeat_accepted)
        {
            REQUIRE(rig.modem.reply_to_last(st::Operation::set_receive_enabled, st::Phase::accepted));
            rig.client.service();
            static_cast<void>(rig.results());
        }
        rig.run(89990U);
        REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
        CHECK(rig.results().empty());
        rig.run(10U);
        REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
        const auto done = rig.results();
        REQUIRE(done.size() == 1U);
        CHECK(done.front().outcome.status == st::Status::unknown_outcome);
        CHECK(rig.count(st::Operation::set_receive_enabled) == 1U);
    }
}

TEST_CASE("A completed result read on the deadline turn wins over expiration", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    rig.modem.withhold_response = st::Operation::set_receive_enabled;
    rig.modem.accept_withheld_command = true;
    auto request = rig.request_for(st::Operation::set_receive_enabled, 405U);
    request.enabled = true;
    REQUIRE(rig.client.submit(request) == st::SubmitStatus::accepted);
    rig.run(20U);
    const auto first = rig.results();
    REQUIRE(first.size() == 1U);
    REQUIRE(first.front().outcome.phase == st::Phase::accepted);
    rig.run(179990U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    REQUIRE(rig.modem.reply_to_last(st::Operation::set_receive_enabled, st::Phase::completed));
    rig.run(10U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    const auto done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK(done.front().outcome.phase == st::Phase::completed);
    CHECK(done.front().outcome.status == st::Status::ok);
    rig.run(1000U);
    CHECK(rig.results().empty());
}

TEST_CASE("Detach settles a sent unanswered command as unknown before its timeout", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    rig.modem.answer_commands = false;
    auto request = rig.request_for(st::Operation::set_receive_enabled, 406U);
    request.enabled = true;
    REQUIRE(rig.client.submit(request) == st::SubmitStatus::accepted);
    rig.run(20U);
    REQUIRE(rig.count(st::Operation::set_receive_enabled) == 1U);
    REQUIRE(rig.results().empty());
    REQUIRE(rig.client.request_detach() == st::DetachStatus::started);
    rig.run(500U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::detached);
    const auto done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK(done.front().correlation == 406U);
    CHECK(done.front().outcome.phase == st::Phase::unknown);
    CHECK(done.front().outcome.status == st::Status::unknown_outcome);
    CHECK(rig.count(st::Operation::set_receive_enabled) == 1U);
    CHECK(rig.results().empty());
}

TEST_CASE("A modem that never says TransportReady gets three resets and then a clear failure", "[remote-serial][client]")
{
    Rig rig;
    rig.modem.answer_ready = false;
    rig.client.connect("COM9");
    rig.run(12'000U);
    CHECK(rig.modem.resets == 3U);
    const auto connection = rig.client.connection();
    CHECK(connection.phase == remote::ConnectionPhase::failed);
    CHECK(connection.diagnostic == "The modem did not say TransportReady.");
    CHECK(rig.count(st::Operation::hello) == 0U);
}

TEST_CASE("A Hello answer for another epoch is refused", "[remote-serial][client]")
{
    Rig rig;
    rig.modem.echo_wrong_epoch = true;
    rig.client.connect("COM9");
    rig.run(500U);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::failed);
    CHECK(rig.client.info().binding == 0U);
}

TEST_CASE("Events pushed live are live and events read back are recovered, each once", "[remote-serial][client]")
{
    Rig rig;
    // Two events were already retained on the modem before the connection.
    rig.modem.push_event(FakeModem::health_event(rig.modem.state.boot, 1U, "before one"), true, false);
    rig.modem.push_event(FakeModem::health_event(rig.modem.state.boot, 2U, "before two"), true, false);
    rig.connect();
    // One more arrives while connected, pushed and retained.
    rig.modem.push_event(FakeModem::health_event(rig.modem.state.boot, 3U, "live"), true, true);
    rig.run(1000U);

    std::array<st::StationEvent, 8> out;
    const auto batch = rig.client.read_events({}, out);
    REQUIRE(batch.status == st::EventBatchStatus::ok);
    REQUIRE(batch.written == 3U);
    CHECK(out[0].meta.sequence == 1U);
    CHECK(out[0].delivery == st::EventDelivery::recovered);
    CHECK(out[1].delivery == st::EventDelivery::recovered);
    CHECK(out[2].meta.sequence == 3U);
    CHECK(out[2].delivery == st::EventDelivery::live);
    CHECK(batch.next_cursor.next_sequence == 4U);
    CHECK(batch.next_cursor.boot == rig.modem.state.boot);
    // Reading again from the cursor returns nothing new; nothing was consumed.
    CHECK(rig.client.read_events(batch.next_cursor, out).written == 0U);
    CHECK(rig.client.read_events({}, out).written == 3U);
    // A cursor from another boot must reset.
    auto other = batch.next_cursor;
    other.boot += 1U;
    CHECK(rig.client.read_events(other, out).status == st::EventBatchStatus::reset_required);
}

// The modem firmware pushes no events: every reception is read back with
// ReadEvents. One that the session's own event numbering places after the
// session began is this session's new traffic, as a pushed one would be.
TEST_CASE("A reception the modem never pushes is live once read back, when its number places it in this session", "[remote-serial][client][receive]")
{
    Rig rig;
    const auto boot = rig.modem.state.boot;
    // Two receptions were in the ring before the connection.
    rig.modem.push_event(FakeModem::reception_event(boot, 1U), true, false);
    rig.modem.push_event(FakeModem::reception_event(boot, 2U), true, false);
    rig.connect();
    rig.run(500U);
    const auto reads_at_rest = rig.count(st::Operation::read_events);

    // Nothing new: no ReadEvents is sent while the modem has nothing to give.
    rig.run(2'000U);
    CHECK(rig.count(st::Operation::read_events) == reads_at_rest);

    // The station hears one more. It is retained, not pushed.
    rig.modem.retain_event(FakeModem::reception_event(boot, 3U));
    rig.run(1'000U);
    CHECK(rig.count(st::Operation::read_events) == reads_at_rest + 1U); // one read for one new event, as before this rule

    std::array<st::StationEvent, 8> out;
    const auto batch = rig.client.read_events({}, out);
    REQUIRE(batch.status == st::EventBatchStatus::ok);
    REQUIRE(batch.written == 3U);
    CHECK(out[0].delivery == st::EventDelivery::recovered); // the backlog of before the session
    CHECK(out[1].delivery == st::EventDelivery::recovered);
    CHECK(out[2].meta.sequence == 3U);
    CHECK(out[2].delivery == st::EventDelivery::live);

    // Every later read gives the same answer for the same event, and each event once.
    std::array<st::StationEvent, 8> again;
    REQUIRE(rig.client.read_events({}, again).written == 3U);
    CHECK(again[0].delivery == st::EventDelivery::recovered);
    CHECK(again[2].delivery == st::EventDelivery::live);
    CHECK(rig.client.read_events(batch.next_cursor, again).written == 0U);
}

TEST_CASE("What the station produced between Hello and the session's first Snapshot stays history", "[remote-serial][client][receive]")
{
    Rig rig;
    const auto boot = rig.modem.state.boot;
    rig.modem.push_event(FakeModem::reception_event(boot, 1U), true, false);
    // Produced in the session, but before the PC had the boundary it can prove:
    // the first Snapshot already counts it. It is not called new.
    rig.modem.events_after_hello.push_back(FakeModem::reception_event(boot, 2U));
    rig.connect();
    rig.run(500U);
    rig.modem.retain_event(FakeModem::reception_event(boot, 3U));
    rig.run(1'000U);

    std::array<st::StationEvent, 8> out;
    REQUIRE(rig.client.read_events({}, out).written == 3U);
    CHECK(out[0].delivery == st::EventDelivery::recovered);
    CHECK(out[1].delivery == st::EventDelivery::recovered);
    CHECK(out[2].delivery == st::EventDelivery::live);
}

TEST_CASE("After a reconnect the events of the absence are history, and no event changes its answer or appears twice", "[remote-serial][client][receive]")
{
    Rig rig;
    const auto boot = rig.modem.state.boot;
    rig.modem.push_event(FakeModem::reception_event(boot, 1U), true, false);
    rig.connect();
    rig.run(500U);
    rig.modem.retain_event(FakeModem::reception_event(boot, 2U)); // new in the first session
    rig.run(1'000U);

    // The connection is lost. The station goes on hearing.
    rig.modem.fail_reads = true;
    rig.client.service();
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::failed);
    rig.modem.fail_reads = false;
    rig.modem.retain_event(FakeModem::reception_event(boot, 3U));
    rig.modem.retain_event(FakeModem::reception_event(boot, 4U));

    // The host connects again: a new session on the same boot.
    rig.modem.state.session = 9U;
    rig.client.connect("COM9");
    rig.run(1'000U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    rig.modem.retain_event(FakeModem::reception_event(boot, 5U)); // new in the second session
    rig.run(1'000U);

    std::array<st::StationEvent, 8> out;
    const auto batch = rig.client.read_events({}, out);
    REQUIRE(batch.status == st::EventBatchStatus::ok);
    REQUIRE(batch.written == 5U); // each event once
    for (std::size_t index = 0U; index < 5U; ++index)
    {
        CHECK(out[index].meta.sequence == index + 1U);
    }
    CHECK(out[0].delivery == st::EventDelivery::recovered);
    CHECK(out[1].delivery == st::EventDelivery::live);      // it was new when it was taken, and keeps that answer
    CHECK(out[2].delivery == st::EventDelivery::recovered); // heard while nobody was attached
    CHECK(out[3].delivery == st::EventDelivery::recovered);
    CHECK(out[4].delivery == st::EventDelivery::live);
}

TEST_CASE("A new modem boot or device resets the event stream without replaying old live receptions", "[remote-serial][client][receive]")
{
    Rig rig;
    const bool replace_device = GENERATE(false, true);
    rig.connect();
    rig.run(500U);
    for (std::uint64_t sequence = 1U; sequence <= 20U; ++sequence)
    {
        rig.modem.retain_event(FakeModem::reception_event(rig.modem.state.boot, sequence));
    }
    rig.run(2'000U);
    std::array<st::StationEvent, 32> old_events;
    const auto old_batch = rig.client.read_events({}, old_events);
    REQUIRE(old_batch.written == 20U);

    // Either the board restarted or a different board took the same port. A
    // device identity must separate streams even if two boards use the same boot token.
    rig.modem.fail_reads = true;
    rig.client.service();
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::failed);
    rig.modem.fail_reads = false;
    if (replace_device)
    {
        rig.modem.state.device[0] = std::byte{0xAB};
    }
    else
    {
        rig.modem.state.boot += 1U;
    }
    rig.modem.state.session = 9U;
    rig.modem.state.event_records.clear();
    rig.modem.state.event_first = 1U;
    rig.modem.state.event_next = 1U;
    const auto boot = rig.modem.state.boot;
    rig.modem.retain_event(FakeModem::reception_event(boot, 1U));
    rig.modem.retain_event(FakeModem::reception_event(boot, 2U));
    rig.client.connect("COM9");
    rig.run(1'000U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    CHECK(rig.client.read_events(old_batch.next_cursor, old_events).status == st::EventBatchStatus::reset_required);

    for (std::uint64_t sequence = 3U; sequence <= 15U; ++sequence)
    {
        rig.modem.retain_event(FakeModem::reception_event(boot, sequence));
        rig.run(1'000U);
    }

    // Read in smaller batches as the UI does. Every new sequence arrives once;
    // no old reception may advance this boot's wire cursor or appear again as live.
    st::EventCursor cursor{};
    std::array<st::StationEvent, 4> out;
    std::uint64_t expected = 1U;
    for (unsigned read = 0U; read < 4U; ++read)
    {
        const auto batch = rig.client.read_events(cursor, out);
        REQUIRE(batch.status == st::EventBatchStatus::ok);
        CHECK(batch.lost_before_first == 0U);
        for (std::size_t index = 0U; index < batch.written; ++index)
        {
            CHECK(out[index].meta.boot == boot);
            CHECK(out[index].meta.sequence == expected);
            CHECK(out[index].delivery == (expected <= 2U ? st::EventDelivery::recovered : st::EventDelivery::live));
            ++expected;
        }
        cursor = batch.next_cursor;
    }
    CHECK(expected == 16U);
    CHECK(rig.client.read_events(cursor, out).written == 0U);
}

TEST_CASE("A reception pushed by the modem arrives whole, live and again as recovered, with who, where and how well", "[remote-serial][client][receive]")
{
    Rig rig;
    // One reception retained before the connection, and one pushed while connected.
    rig.modem.push_event(FakeModem::reception_event(rig.modem.state.boot, 1U), true, false);
    rig.connect();
    rig.modem.push_event(FakeModem::reception_event(rig.modem.state.boot, 2U), true, true);
    rig.run(1000U);

    std::array<st::StationEvent, 8> out;
    const auto batch = rig.client.read_events({}, out);
    REQUIRE(batch.status == st::EventBatchStatus::ok);
    REQUIRE(batch.written == 2U);
    CHECK(out[0].delivery == st::EventDelivery::recovered);
    CHECK(out[1].delivery == st::EventDelivery::live);
    for (std::size_t index = 0U; index < 2U; ++index)
    {
        REQUIRE(out[index].meta.kind == st::EventKind::reception);
        const auto* reception = std::get_if<st::Reception>(&out[index].body);
        REQUIRE(reception != nullptr);
        CHECK(reception->origin.view() == "KG7HF");
        CHECK(reception->destination.view() == "N0CALL");
        CHECK(reception->channel_id.view() == "C0");
        CHECK(reception->declared_hz == 14'109'000U);
        CHECK(reception->confirmed_hz == 14'109'000U);
        CHECK(reception->flags == 0x03U);
        REQUIRE(reception->raw_words.size() == 1U);
        CHECK(reception->raw_words.values()[0] == 0x00ABCDEFU);
        REQUIRE(reception->local_quality.has_value());
        CHECK(reception->local_quality->mean_vote_disagreements == 3U);
        REQUIRE(reception->estimated_snr.has_value());
        CHECK(reception->estimated_snr->db == 9.5);
    }
}

TEST_CASE("A detach says Detach, waits for its answer and closes the port; the disposition follows the loss policy", "[remote-serial][client]")
{
    Rig rig;
    rig.modem.state.policy = st::LossPolicy::continue_operation;
    rig.connect();
    CHECK(rig.client.request_detach() == st::DetachStatus::started);
    CHECK(rig.client.request_detach() == st::DetachStatus::already_detaching);
    rig.run(500U);
    CHECK(rig.count(st::Operation::detach) == 1U);
    CHECK(rig.client.request_detach() == st::DetachStatus::detached);
    const auto lifecycle = rig.client.lifecycle();
    CHECK(lifecycle.phase == st::LifecyclePhase::detached);
    CHECK(lifecycle.drained);
    CHECK(lifecycle.disposition == st::StationDisposition::continuing);
    CHECK(rig.modem.closed);
    // The policy that stops the station is not confirmed by a closed port.
    Rig stopping;
    stopping.modem.state.policy = st::LossPolicy::stop_ale;
    stopping.connect();
    CHECK(stopping.client.request_detach() == st::DetachStatus::started);
    stopping.run(500U);
    CHECK(stopping.client.lifecycle().disposition == st::StationDisposition::unknown);
}

TEST_CASE("A connection can be made again after one ended, as a new session with a new binding", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    rig.modem.state.session = 4U;
    const auto first = rig.client.info();
    REQUIRE(first.binding != 0U);
    st::Snapshot before;
    const auto before_copy = rig.client.copy_snapshot(0U, before);
    auto stale_view = rig.request_for(st::Operation::set_receive_enabled, 61U);
    stale_view.enabled = true;

    // The connection fails, then the host connects again.
    rig.modem.fail_reads = true;
    rig.client.service();
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::failed);
    rig.modem.fail_reads = false;
    rig.modem.state.session = 9U;
    rig.client.connect("COM9");
    rig.run(400U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    CHECK(rig.modem.resets == 2U); // The port was reset again for the new session.
    const auto second = rig.client.info();
    CHECK(second.binding != first.binding);
    CHECK(second.session_id == 9U);

    // A command built for the old binding is stale, and a snapshot held from before is
    // not "unchanged": its revision has been left behind.
    CHECK(rig.client.submit(stale_view) == st::SubmitStatus::stale);
    st::Snapshot after;
    const auto after_copy = rig.client.copy_snapshot(before_copy.revision, after);
    CHECK(after_copy.status == st::SnapshotStatus::current);
    CHECK(after_copy.revision > before_copy.revision);
    CHECK(after.binding == second.binding);
    // Connecting again sent no station command.
    CHECK(rig.count(st::Operation::set_receive_enabled) == 0U);
}

TEST_CASE("A disconnect while connected ends the session and the host can connect again", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    CHECK(rig.client.request_detach() == st::DetachStatus::started);
    rig.run(500U);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::detached);
    CHECK_FALSE(rig.client.live());
    rig.client.connect("COM9");
    rig.run(400U);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::connected);
}

TEST_CASE("A detach before the connection was made closes at once and claims nothing", "[remote-serial][client]")
{
    Rig rig;
    CHECK(rig.client.request_detach() == st::DetachStatus::detached);
    CHECK(rig.client.lifecycle().drained);
    CHECK(rig.client.lifecycle().disposition == st::StationDisposition::stopped);
}

TEST_CASE("Cleanup commands go ahead of ordinary ones at the next frame boundary", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    auto first = rig.request_for(st::Operation::set_receive_enabled, 51U);
    first.enabled = true;
    auto stop = rig.request_for(st::Operation::stop_ale, 52U);
    REQUIRE(rig.client.submit(first) == st::SubmitStatus::accepted);
    REQUIRE(rig.client.submit(stop) == st::SubmitStatus::accepted);
    rig.run(300U);
    const auto size = rig.modem.request_ops.size();
    REQUIRE(size >= 2U);
    const auto find = [&rig](st::Operation operation) { return std::ranges::find(rig.modem.request_ops, static_cast<std::uint16_t>(operation)) - rig.modem.request_ops.begin(); };
    CHECK(find(st::Operation::stop_ale) < find(st::Operation::set_receive_enabled));
}

TEST_CASE("Partial serial writes yield after one call and retain the frame suffix", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    auto request = rig.request_for(st::Operation::set_receive_enabled, 120U);
    request.enabled = true;
    REQUIRE(rig.client.submit(request) == st::SubmitStatus::accepted);
    rig.modem.write_chunk = 0U;
    const auto before = rig.modem.write_calls;
    rig.client.service();
    CHECK(rig.modem.write_calls == before + 1U);
    CHECK(rig.count(st::Operation::set_receive_enabled) == 0U);
    rig.modem.write_chunk = 3U;
    for (unsigned turn = 0U; turn < 100U; ++turn)
    {
        const auto calls = rig.modem.write_calls;
        rig.run(10U);
        REQUIRE(rig.modem.write_calls <= calls + 1U);
    }
    CHECK(rig.count(st::Operation::set_receive_enabled) == 1U);
    CHECK(rig.modem.state.receive == st::ReceivePhase::receiving);
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::connected);
}

TEST_CASE("A blocked serial frame cannot prevent heartbeat failure", "[remote-serial][client]")
{
    Rig rig;
    rig.connect();
    auto request = rig.request_for(st::Operation::set_receive_enabled, 121U);
    request.enabled = true;
    REQUIRE(rig.client.submit(request) == st::SubmitStatus::accepted);
    SECTION("No bytes are accepted")
    {
        rig.modem.write_chunk = 0U;
        rig.client.service();
    }
    SECTION("A frame prefix is accepted before the port stalls")
    {
        rig.modem.write_chunk = 3U;
        rig.client.service();
        rig.modem.write_chunk = 0U;
    }
    rig.run(2700U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    rig.run(400U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::failed);
    CHECK(rig.modem.closed);
    CHECK(rig.count(st::Operation::set_receive_enabled) == 0U);
    const auto results = rig.results();
    REQUIRE(results.size() == 1U);
    CHECK(results[0].correlation == 121U);
    CHECK(results[0].outcome.phase == st::Phase::unknown);
}

// --- The radio an embedded modem drives (ALE1 1.1) -------------------------

namespace
{

// The FT-817 as its catalog entry allows it: 4800 baud, two stop bits, CAT
// PTT, no bus address, no tuner, audio on the data jack.
st::RadioSetup ft817_setup()
{
    st::RadioSetup setup{};
    setup.model = 2U;
    setup.baud = 4800U;
    setup.stop_bits = 2U;
    setup.ptt = st::radio_ptt_cat;
    setup.audio_path = st::radio_audio_data_jack;
    return setup;
}

// The payload of the last request of one operation, as the modem received it.
std::vector<std::byte> last_payload(const FakeModem& modem, st::Operation operation)
{
    for (std::size_t index = modem.request_ops.size(); index > 0U; --index)
    {
        if (modem.request_ops[index - 1U] == std::to_underlying(operation))
        {
            return modem.request_payloads[index - 1U];
        }
    }
    FAIL("no such request reached the modem");
    return {};
}

bool lists(const st::ProviderInfo& info, st::Operation operation)
{
    return std::ranges::any_of(info.capabilities.values(), [operation](const st::Capability& capability) { return capability.operation == operation; });
}

} // namespace

TEST_CASE("The radio operations are kept by their own numbers, in a session that carries them, and nothing near them is", "[remote-serial][client][radio]")
{
    Rig rig;
    SECTION("a 1.1 modem with no radio service lists neither, and neither is sent")
    {
        rig.modem.state.highest_minor = 1U;
        rig.modem.state.offer_radio = false;
        rig.connect();
        CHECK_FALSE(lists(rig.client.info(), st::Operation::read_radio));
        CHECK_FALSE(lists(rig.client.info(), st::Operation::apply_radio));
    }
    SECTION("a 1.0 modem that lists them all the same does not make them available")
    {
        rig.modem.state.highest_minor = 0U;
        rig.modem.state.capabilities.push_back({st::Operation::read_radio, 1U});
        rig.modem.state.capabilities.push_back({st::Operation::apply_radio, 1U});
        rig.connect();
        CHECK_FALSE(lists(rig.client.info(), st::Operation::read_radio));
        CHECK_FALSE(lists(rig.client.info(), st::Operation::apply_radio));
    }
    SECTION("a later modem's operations beside them are not taken for them")
    {
        rig.modem.state.highest_minor = 2U;
        rig.modem.state.capabilities.push_back({static_cast<st::Operation>(0x003FU), 1U});
        rig.modem.state.capabilities.push_back({static_cast<st::Operation>(0x0042U), 1U});
        rig.connect();
        CHECK(lists(rig.client.info(), st::Operation::read_radio));
        CHECK(lists(rig.client.info(), st::Operation::apply_radio));
        CHECK_FALSE(lists(rig.client.info(), static_cast<st::Operation>(0x003FU)));
        CHECK_FALSE(lists(rig.client.info(), static_cast<st::Operation>(0x0042U)));
        return;
    }
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    const auto setup = ft817_setup();
    auto apply = rig.request_for(st::Operation::apply_radio, 702U);
    apply.radio = &setup;
    CHECK(rig.client.submit(rig.request_for(st::Operation::read_radio, 701U)) == st::SubmitStatus::unsupported);
    CHECK(rig.client.submit(apply) == st::SubmitStatus::unsupported);
    rig.run(300U);
    CHECK(rig.count(st::Operation::read_radio) == 0U);
    CHECK(rig.count(st::Operation::apply_radio) == 0U);
    CHECK(rig.results().empty());
}

TEST_CASE("A connection at rest sends no radio request: the radio is read only when asked", "[remote-serial][client][radio]")
{
    Rig rig;
    rig.modem.state.highest_minor = 2U;
    rig.connect();
    rig.run(60'000U);
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    CHECK(rig.count(st::Operation::read_radio) == 0U);
    CHECK(rig.count(st::Operation::apply_radio) == 0U);
}

TEST_CASE("ReadRadio goes out once with no payload and brings the catalog, the saved setup and the binding", "[remote-serial][client][radio]")
{
    Rig rig;
    rig.modem.state.highest_minor = static_cast<std::uint8_t>(GENERATE(1, 2));
    rig.modem.state.radio.saved = st::RadioRecord{4U, ft817_setup()};
    rig.connect();
    const auto frames_before = rig.modem.request_ops.size();
    REQUIRE(rig.client.submit(rig.request_for(st::Operation::read_radio, 711U)) == st::SubmitStatus::accepted);
    rig.run(1'000U);
    const auto done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].correlation == 711U);
    CHECK(done[0].operation == st::Operation::read_radio);
    CHECK(done[0].origin == st::ResultOrigin::station);
    REQUIRE(done[0].outcome.phase == st::Phase::completed);
    REQUIRE(done[0].radio.has_value());
    CHECK(*done[0].radio == rig.modem.state.radio);
    CHECK(done[0].radio->catalog.size() == 3U);
    CHECK(done[0].radio->saved->revision == 4U);
    CHECK(done[0].radio->binding.state == st::RadioBindingState::bound);
    CHECK_FALSE(done[0].settings.has_value());
    CHECK(rig.count(st::Operation::read_radio) == 1U);
    CHECK(last_payload(rig.modem, st::Operation::read_radio).empty());
    // A read changes nothing on the modem, so the state is not read again in
    // full for it: every GetSnapshot after it still asks from the revision held.
    for (std::size_t index = frames_before; index < rig.modem.request_ops.size(); ++index)
    {
        if (rig.modem.request_ops[index] == std::to_underlying(st::Operation::get_snapshot))
        {
            remote::Reader reader{rig.modem.request_payloads[index]};
            CHECK(reader.u64() == rig.modem.state.wire_revision);
        }
    }
}

TEST_CASE("ApplyRadio goes out once with the station epoch and the setup, is accepted then completed, and reads back saved", "[remote-serial][client][radio]")
{
    Rig rig;
    rig.modem.state.highest_minor = 1U;
    rig.connect();
    const auto setup = ft817_setup();
    auto apply = rig.request_for(st::Operation::apply_radio, 721U);
    apply.radio = &setup;
    REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
    rig.run(300U);
    auto done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[0].outcome.phase == st::Phase::accepted);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    CHECK(done[1].origin == st::ResultOrigin::station);
    CHECK_FALSE(done[1].radio.has_value()); // Completed says saved; what the radio did is a ReadRadio away.
    CHECK(rig.modem.state.radio_apply_count == 1U);
    CHECK(rig.count(st::Operation::apply_radio) == 1U);
    REQUIRE(rig.modem.state.last_radio_setup.has_value());
    CHECK(*rig.modem.state.last_radio_setup == setup);

    // The payload, byte for byte: the station epoch, four unused scope fields at
    // zero, then the setup as the firmware reads it.
    std::array<std::byte, 64> buffer{};
    remote::Writer expected{buffer};
    expected.u64(rig.modem.state.scope.station_epoch);
    for (int unused = 0; unused < 4; ++unused)
    {
        expected.u64(0U);
    }
    write_radio_setup_bytes(expected, setup);
    const auto payload = last_payload(rig.modem, st::Operation::apply_radio);
    CHECK(std::ranges::equal(payload, expected.written()));

    // The modem published a config_change, and a read shows the setup saved and
    // the radio service waiting for the device: not bound.
    std::array<st::StationEvent, 8> events;
    const auto batch = rig.client.read_events({}, events);
    REQUIRE(batch.written >= 1U);
    CHECK(events[batch.written - 1U].meta.kind == st::EventKind::config_change);
    REQUIRE(rig.client.submit(rig.request_for(st::Operation::read_radio, 722U)) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(done.size() == 1U);
    REQUIRE(done[0].radio.has_value());
    REQUIRE(done[0].radio->saved.has_value());
    CHECK(done[0].radio->saved->revision == 1U);
    CHECK(done[0].radio->saved->setup == setup);
    CHECK(done[0].radio->binding.state == st::RadioBindingState::waiting);
}

TEST_CASE("An ApplyRadio the modem refuses carries its reason and its field errors, and nothing is saved or sent twice", "[remote-serial][client][radio]")
{
    Rig rig;
    rig.modem.state.highest_minor = 1U;
    rig.connect();
    auto setup = ft817_setup();
    auto apply = rig.request_for(st::Operation::apply_radio, 731U);
    apply.radio = &setup;

    SECTION("a busy station, in the modem's own words")
    {
        rig.modem.state.radio.apply_available = false;
        rig.modem.state.radio.apply_inhibit = st::Inhibit::busy;
        REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
        rig.run(300U);
        const auto done = rig.results();
        REQUIRE(done.size() == 1U);
        CHECK(done[0].outcome.phase == st::Phase::rejected);
        CHECK(done[0].outcome.status == st::Status::busy);
        CHECK(done[0].outcome.diagnostic.view() == "stop receive, the scan and any transmission before changing the radio");
    }
    SECTION("a board with nowhere to save the setup")
    {
        rig.modem.state.radio.apply_available = false;
        rig.modem.state.radio.apply_inhibit = st::Inhibit::runtime_fault;
        REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
        rig.run(300U);
        const auto done = rig.results();
        REQUIRE(done.size() == 1U);
        CHECK(done[0].outcome.phase == st::Phase::rejected);
        CHECK(done[0].outcome.status == st::Status::unavailable);
    }
    SECTION("a setup the catalog does not allow, field by field")
    {
        setup.baud = 19200U; // Not an FT-817 rate.
        setup.use_tuner = true;
        REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
        rig.run(300U);
        const auto done = rig.results();
        REQUIRE(done.size() == 1U);
        CHECK(done[0].outcome.phase == st::Phase::rejected);
        CHECK(done[0].outcome.status == st::Status::invalid);
        REQUIRE(done[0].outcome.errors.size() == 2U);
        CHECK(done[0].outcome.errors.values()[0].field == st::field_radio_baud);
        CHECK(done[0].outcome.errors.values()[0].status == st::Status::invalid);
        CHECK(done[0].outcome.errors.values()[1].field == st::field_radio_tuner);
        CHECK(done[0].outcome.errors.values()[1].status == st::Status::unsupported);
    }
    SECTION("a setup built for an earlier station epoch")
    {
        apply.scope.station_epoch += 1U;
        REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
        rig.run(300U);
        const auto done = rig.results();
        REQUIRE(done.size() == 1U);
        CHECK(done[0].outcome.phase == st::Phase::rejected);
        CHECK(done[0].outcome.status == st::Status::stale);
    }
    CHECK(rig.count(st::Operation::apply_radio) == 1U);
    CHECK_FALSE(rig.modem.state.radio.saved.has_value());
    CHECK(rig.modem.state.radio.binding.state == st::RadioBindingState::bound); // The radio in use was left alone.
    CHECK(rig.client.connection().phase == remote::ConnectionPhase::connected);
}

TEST_CASE("A radio setup the modem accepted and could not save is failed, never completed", "[remote-serial][client][radio]")
{
    Rig rig;
    rig.modem.state.highest_minor = 1U;
    rig.modem.state.radio_save_fails = true;
    rig.connect();
    const auto setup = ft817_setup();
    auto apply = rig.request_for(st::Operation::apply_radio, 741U);
    apply.radio = &setup;
    REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
    rig.run(300U);
    const auto done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[0].outcome.phase == st::Phase::accepted);
    CHECK(done[1].outcome.phase == st::Phase::failed);
    CHECK(done[1].outcome.status == st::Status::persistence_failure);
    CHECK(done[1].outcome.diagnostic.view() == "the card write failed; the saved radio setup is unchanged");
    CHECK_FALSE(rig.modem.state.radio.saved.has_value());
}

TEST_CASE("An ApplyRadio the modem never answers is an unknown outcome, never resent and never called saved", "[remote-serial][client][radio]")
{
    for (const bool accepted : {false, true})
    {
        Rig rig;
        rig.modem.state.highest_minor = 1U;
        rig.connect();
        rig.modem.withhold_response = st::Operation::apply_radio;
        rig.modem.accept_withheld_command = accepted;
        const auto setup = ft817_setup();
        auto apply = rig.request_for(st::Operation::apply_radio, 751U);
        apply.radio = &setup;
        REQUIRE(rig.client.submit(apply) == st::SubmitStatus::accepted);
        rig.run(accepted ? 181'000U : 6'000U);
        REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
        const auto done = rig.results();
        REQUIRE(done.size() == (accepted ? 2U : 1U));
        CHECK(done.back().outcome.phase == st::Phase::unknown);
        CHECK(done.back().outcome.status == st::Status::unknown_outcome);
        CHECK(rig.count(st::Operation::apply_radio) == 1U);
    }
}

TEST_CASE("An ApplyRadio without a setup is invalid here and never sent", "[remote-serial][client][radio]")
{
    Rig rig;
    rig.modem.state.highest_minor = 1U;
    rig.connect();
    CHECK(rig.client.submit(rig.request_for(st::Operation::apply_radio, 761U)) == st::SubmitStatus::invalid);
    // A setup on any other operation is a caller's mistake too.
    const auto setup = ft817_setup();
    auto read = rig.request_for(st::Operation::read_radio, 762U);
    read.radio = &setup;
    CHECK(rig.client.submit(read) == st::SubmitStatus::invalid);
    rig.run(300U);
    CHECK(rig.count(st::Operation::apply_radio) == 0U);
    CHECK(rig.count(st::Operation::read_radio) == 0U);
}

TEST_CASE("Radio information this version cannot read fails that read by name and the session goes on", "[remote-serial][client][radio]")
{
    Rig rig;
    rig.modem.state.highest_minor = 1U;
    rig.connect();
    std::array<std::byte, 700> buffer{};
    remote::Writer body{buffer};
    SECTION("a byte more than a RadioInfo")
    {
        write_radio_info_bytes(body, rig.modem.state.radio);
        body.u8(0U);
    }
    SECTION("a binding state this version has no meaning for")
    {
        auto later = rig.modem.state.radio;
        later.binding.state = static_cast<st::RadioBindingState>(4U);
        write_radio_info_bytes(body, later);
    }
    SECTION("an empty body") {}
    rig.modem.state.radio_read_body = std::vector<std::byte>{body.written().begin(), body.written().end()};
    REQUIRE(rig.client.submit(rig.request_for(st::Operation::read_radio, 771U)) == st::SubmitStatus::accepted);
    rig.run(300U);
    auto done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].correlation == 771U);
    CHECK(done[0].origin == st::ResultOrigin::provider);
    CHECK(done[0].outcome.phase == st::Phase::failed);
    CHECK(done[0].outcome.status == st::Status::incompatible);
    CHECK(done[0].outcome.diagnostic.view() == "The modem's radio information is not valid for this version of modem-terminal.");
    CHECK_FALSE(done[0].radio.has_value());

    // Receive, scan and links do not depend on the radio page: the session is
    // still up, a station command still works, and a good read is taken.
    REQUIRE(rig.client.connection().phase == remote::ConnectionPhase::connected);
    CHECK_FALSE(rig.modem.closed);
    auto receive = rig.request_for(st::Operation::set_receive_enabled, 772U);
    receive.enabled = true;
    REQUIRE(rig.client.submit(receive) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[1].outcome.phase == st::Phase::completed);
    rig.modem.state.radio_read_body.reset();
    REQUIRE(rig.client.submit(rig.request_for(st::Operation::read_radio, 773U)) == st::SubmitStatus::accepted);
    rig.run(300U);
    done = rig.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].radio.has_value());
}

} // namespace modem_test
