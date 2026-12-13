/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The embedded radio path below the screen: the radio session, the PC's remote
// provider and a stand-in modem that answers the two radio operations as the
// firmware does. Nothing here opens a serial port, a radio or an audio device.
//
// The session, the editor and the provider are the shipped code. The step
// between them is StationRuntime's own (serve_radio: tell the session how the
// modem's session stands, send the one request it asks for, hand it the results
// and the live config_change events), repeated here in Path::turn() because the
// runtime reaches its station only through a loaded module and a real COM port.
#include "fake_modem.hpp"
#include "modem_radio_panel.hpp"
#include "modem_radio_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstdint>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

struct Path
{
    FakeModem modem{};
    ManualClock clock{};
    remote::RemoteClient client{modem, clock, remote::ClientIdentity{}};
    ModemRadioSession session{};
    st::EventCursor cursor{};
    std::uint64_t correlation{};

    [[nodiscard]] std::uint64_t now() const noexcept { return clock.monotonic_us() / 1000U; }

    void turn()
    {
        clock.advance_ms(10U);
        client.service();
        std::array<st::StationCommandResult, 4> results;
        for (;;)
        {
            const auto taken = client.poll_results(results);
            for (std::size_t index = 0U; index < taken.written; ++index)
            {
                session.result(results[index], now());
            }
            if (!taken.more_pending)
            {
                break;
            }
        }
        std::array<st::StationEvent, 8> events;
        const auto batch = client.read_events(cursor, events);
        if (batch.status == st::EventBatchStatus::reset_required)
        {
            cursor = {};
        }
        else if (batch.status == st::EventBatchStatus::ok)
        {
            for (std::size_t index = 0U; index < batch.written; ++index)
            {
                if (events[index].meta.kind == st::EventKind::config_change && events[index].delivery == st::EventDelivery::live)
                {
                    session.config_changed();
                }
            }
            cursor = batch.next_cursor;
        }
        ModemRadioLink link{};
        st::Snapshot snapshot;
        const auto info = client.info();
        const bool connected = client.connection().phase == remote::ConnectionPhase::connected;
        if (connected && client.copy_snapshot(0U, snapshot).status == st::SnapshotStatus::current && info.binding != 0U && info.binding == snapshot.binding)
        {
            link.connected = true;
            link.binding = snapshot.binding;
            link.station_epoch = snapshot.scope.station_epoch;
            for (const auto& capability : info.capabilities.values())
            {
                link.can_read = link.can_read || capability.operation == st::Operation::read_radio;
                link.can_apply = link.can_apply || capability.operation == st::Operation::apply_radio;
            }
        }
        const auto step = session.observe(link, now());
        if (step.kind == ModemRadioStep::Kind::none)
        {
            return;
        }
        st::StationRequestView request{};
        request.correlation = ++correlation;
        request.operation = step.kind == ModemRadioStep::Kind::read ? st::Operation::read_radio : st::Operation::apply_radio;
        request.binding = snapshot.binding;
        request.scope = snapshot.scope;
        request.radio = step.kind == ModemRadioStep::Kind::apply ? &step.setup : nullptr;
        if (client.submit(request) == st::SubmitStatus::accepted)
        {
            session.sent(step.kind, request.correlation);
        }
        else
        {
            session.not_sent(step.kind, "The setup could not be sent to the modem. Nothing was changed.", now());
        }
    }

    void run(std::uint64_t milliseconds)
    {
        for (std::uint64_t elapsed = 0U; elapsed < milliseconds; elapsed += 10U)
        {
            turn();
        }
    }

    void connect(std::uint8_t minor = 1U)
    {
        modem.state.highest_minor = minor;
        client.connect("COM9");
        run(1'000U);
        REQUIRE(client.connection().phase == remote::ConnectionPhase::connected);
    }

    [[nodiscard]] unsigned count(st::Operation operation) const { return static_cast<unsigned>(std::ranges::count(modem.request_ops, static_cast<std::uint16_t>(operation))); }
    [[nodiscard]] const ModemRadioView& view() const noexcept { return session.view(); }
};

} // namespace

TEST_CASE("A connected modem's radio is read once, and a connection at rest carries no radio traffic", "[embedded-radio][path]")
{
    Path path;
    path.connect(static_cast<std::uint8_t>(GENERATE(1, 2)));
    CHECK(path.count(st::Operation::read_radio) == 1U);
    REQUIRE(path.view().availability == ModemRadioAvailability::known);
    CHECK(path.view().info == path.modem.state.radio);
    CHECK(path.view().can_apply);

    // The firmware's catalog reaches the editor as it is: the IC-9100, the FT-817 and the simulator.
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    CHECK(editor.models().size() == 4U);
    CHECK(editor.draft().model == st::radio_model_automatic); // Nothing saved; the bound IC-9100 is not made the draft.

    // Ten minutes connected and untouched: the heartbeat and the state reads go on, the radio is left alone.
    const auto frames = path.modem.request_ops.size();
    path.run(600'000U);
    CHECK(path.modem.request_ops.size() > frames);
    CHECK(path.count(st::Operation::read_radio) == 1U);
    CHECK(path.count(st::Operation::apply_radio) == 0U);
}

TEST_CASE("A modem that does not list the radio operations is never asked for them", "[embedded-radio][path]")
{
    Path path;
    SECTION("firmware from before the radio setup")
    {
        path.connect(0U);
    }
    SECTION("a board with no radio service")
    {
        path.modem.state.offer_radio = false;
        path.connect(2U);
    }
    path.session.refresh();
    path.run(60'000U);
    CHECK(path.view().availability == ModemRadioAvailability::not_offered);
    CHECK_FALSE(path.view().can_apply);
    st::RadioSetup setup{};
    CHECK(path.session.apply(setup, path.view().edit_scope) == modem_radio_not_offered_text());
    path.run(1'000U);
    CHECK(path.count(st::Operation::read_radio) == 0U);
    CHECK(path.count(st::Operation::apply_radio) == 0U);
    CHECK(path.client.connection().phase == remote::ConnectionPhase::connected); // The station itself is unaffected.
}

TEST_CASE("A radio chosen from the modem's catalog is saved on the modem, read back, and shown waiting until the modem binds it", "[embedded-radio][path]")
{
    Path path;
    path.connect();
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    const auto model = static_cast<std::uint16_t>(GENERATE(1, 2, 3));
    editor.choose_model(model);
    REQUIRE(editor.errors().empty());
    const auto setup = editor.draft();
    const auto reads_before = path.count(st::Operation::read_radio);

    REQUIRE(path.session.apply(setup, editor.edit_scope()).empty());
    path.run(500U);
    CHECK(path.count(st::Operation::apply_radio) == 1U);
    REQUIRE(path.modem.state.last_radio_setup.has_value());
    CHECK(*path.modem.state.last_radio_setup == setup);
    CHECK(path.modem.state.last_radio_epoch == path.modem.state.scope.station_epoch);
    CHECK(path.view().apply_phase == ModemRadioApplyPhase::completed);

    // The reread shows the setup saved and the modem looking for the radio: saved is not bound.
    REQUIRE(path.view().info.saved.has_value());
    CHECK(path.view().info.saved->revision == 1U);
    CHECK(path.view().info.saved->setup == setup);
    CHECK(path.view().info.binding.state == st::RadioBindingState::waiting);
    CHECK(editor.take(path.view()) == false); // The draft is what the modem now holds.
    CHECK_FALSE(editor.edited());
    CHECK(radio_binding_text(path.view().info).starts_with("Waiting for "));

    // While the modem waits, the binding is read a few more times and then left alone:
    // the read after the answer, the one the config_change asked for, and four follow-ups.
    path.run(120'000U);
    const auto reads_waiting = path.count(st::Operation::read_radio) - reads_before;
    CHECK(reads_waiting >= 5U);
    CHECK(reads_waiting <= 6U);
    path.run(600'000U);
    CHECK(path.count(st::Operation::read_radio) - reads_before == reads_waiting);
    CHECK(path.count(st::Operation::apply_radio) == 1U); // Never sent again.

    // The radio is plugged in and the modem binds it; the operator's Refresh shows it.
    path.modem.state.radio.binding.state = st::RadioBindingState::bound;
    path.modem.state.radio.binding.radio_state = st::RadioControlState::receive;
    path.session.refresh();
    path.run(500U);
    CHECK(path.view().info.binding.state == st::RadioBindingState::bound);
    CHECK(path.view().info.binding.model == model);
    CHECK(path.count(st::Operation::read_radio) - reads_before == reads_waiting + 1U);
}

// The firmware's radio service acts on a saved setup after the answer and publishes
// nothing when it has. The read right after the save can show the binding from before.
TEST_CASE("The same radio saved at another speed: the modem's later refusal is shown without the operator asking", "[embedded-radio][path]")
{
    Path path;
    path.modem.state.radio_keeps_binding_on_save = true;
    path.connect();
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    editor.choose_model(1U); // The IC-9100 that is in use.
    editor.set_baud(9600U);
    REQUIRE(editor.errors().empty());
    const auto setup = editor.draft();
    const auto reads_before = path.count(st::Operation::read_radio);

    REQUIRE(path.session.apply(setup, editor.edit_scope()).empty());
    path.run(500U);
    CHECK(path.view().apply_phase == ModemRadioApplyPhase::completed);
    REQUIRE(path.view().info.saved.has_value());
    CHECK(path.view().info.saved->setup == setup);
    // Saved, and the binding is still the one from before: the same model, bound.
    CHECK(path.view().info.binding.state == st::RadioBindingState::bound);
    CHECK(path.view().info.binding.model == setup.model);

    // Two seconds after the save the device is refused at the new speed.
    path.run(1'500U);
    path.modem.state.radio.binding.state = st::RadioBindingState::refused;
    REQUIRE(path.modem.state.radio.binding.reason.assign("the radio driver refused the setup"));
    path.run(2'000U);
    CHECK(path.view().info.binding.state == st::RadioBindingState::refused);
    CHECK(radio_binding_text(path.view().info).starts_with("Refused: Icom IC-9100"));
    CHECK(path.count(st::Operation::apply_radio) == 1U);

    // The reads are the one after the answer, the one the config_change asked for and
    // four follow-ups. After them the connection carries no radio traffic.
    path.run(120'000U);
    const auto reads = path.count(st::Operation::read_radio) - reads_before;
    CHECK(reads >= 5U);
    CHECK(reads <= 6U);
    path.run(600'000U);
    CHECK(path.count(st::Operation::read_radio) - reads_before == reads);
}

TEST_CASE("A station the modem last reported busy is refused here: no setup reaches the modem", "[embedded-radio][path]")
{
    Path path;
    path.modem.state.radio.apply_available = false;
    path.modem.state.radio.apply_inhibit = st::Inhibit::busy;
    path.connect();
    REQUIRE(path.view().have_info);
    CHECK_FALSE(path.view().can_apply);
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    editor.choose_model(2U);
    CHECK_FALSE(path.session.apply(editor.draft(), editor.edit_scope()).empty());
    path.run(2'000U);
    CHECK(path.count(st::Operation::apply_radio) == 0U);
    CHECK(path.count(st::Operation::read_radio) == 2U); // The reason was read afresh, once.
    CHECK(path.view().apply_phase == ModemRadioApplyPhase::refused);
    CHECK_FALSE(path.modem.state.radio.saved.has_value());
    CHECK(path.modem.state.radio.binding.state == st::RadioBindingState::bound); // The radio in use was not disturbed.
}

TEST_CASE("A station that became busy after the last read: the modem refuses in its own words and nothing changes", "[embedded-radio][path]")
{
    Path path;
    path.connect();
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    editor.choose_model(2U);
    // Receive was started on the modem after the records were read.
    path.modem.state.radio.apply_available = false;
    path.modem.state.radio.apply_inhibit = st::Inhibit::busy;
    REQUIRE(path.session.apply(editor.draft(), editor.edit_scope()).empty());
    path.run(1'000U);
    CHECK(path.count(st::Operation::apply_radio) == 1U);
    CHECK(path.view().apply_phase == ModemRadioApplyPhase::refused);
    CHECK(path.view().apply_message == "The modem refused the setup: stop receive, the scan and any transmission before changing the radio.");
    CHECK_FALSE(path.modem.state.radio.saved.has_value());
    // The read that follows shows why, and the page no longer offers Apply.
    CHECK_FALSE(path.view().info.apply_available);
    CHECK_FALSE(path.view().can_apply);
    // The operator's draft is still theirs to send once the station is stopped.
    CHECK_FALSE(editor.take(path.view()));
    CHECK(editor.draft().model == 2U);
    path.run(60'000U);
    CHECK(path.count(st::Operation::apply_radio) == 1U);
}

TEST_CASE("A setup the modem accepted and could not save is failed, and the saved setup is shown unchanged", "[embedded-radio][path]")
{
    Path path;
    path.modem.state.radio_save_fails = true;
    path.connect();
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    editor.choose_model(2U);
    REQUIRE(path.session.apply(editor.draft(), editor.edit_scope()).empty());
    path.run(1'000U);
    CHECK(path.view().apply_phase == ModemRadioApplyPhase::failed);
    CHECK(path.view().apply_message == "The modem accepted the setup and could not save it: the card write failed; the saved radio setup is unchanged.");
    CHECK_FALSE(path.view().info.saved.has_value());
    CHECK(path.view().info.binding.state == st::RadioBindingState::bound);
}

TEST_CASE("A reconnect is a new session: its radio is read once more, and a setup drawn up before it is not sent", "[embedded-radio][path]")
{
    Path path;
    path.connect();
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    editor.choose_model(2U);
    const auto drawn_up_on = editor.edit_scope();

    // The connection fails and the host connects again.
    path.modem.fail_reads = true;
    path.run(100U);
    REQUIRE(path.client.connection().phase == remote::ConnectionPhase::failed);
    CHECK(path.view().availability == ModemRadioAvailability::not_connected);
    CHECK_FALSE(path.view().have_info);
    path.modem.fail_reads = false;
    path.modem.state.session = 9U;
    path.client.connect("COM9");
    path.run(1'000U);
    REQUIRE(path.client.connection().phase == remote::ConnectionPhase::connected);
    CHECK(path.count(st::Operation::read_radio) == 2U); // One for each session.
    REQUIRE(path.view().have_info);
    CHECK(path.view().edit_scope != drawn_up_on);

    CHECK_FALSE(path.session.apply(editor.draft(), drawn_up_on).empty());
    path.run(1'000U);
    CHECK(path.count(st::Operation::apply_radio) == 0U);
    // The editor takes the new session's records in place of the old draft.
    CHECK(editor.take(path.view()));
    CHECK(editor.draft().model == st::radio_model_automatic);
}

TEST_CASE("A connection that ends with a setup unanswered leaves an unknown outcome, never a saved one", "[embedded-radio][path]")
{
    Path path;
    path.connect();
    ModemRadioEditor editor;
    REQUIRE(editor.take(path.view()));
    editor.choose_model(2U);
    path.modem.withhold_response = st::Operation::apply_radio;
    REQUIRE(path.session.apply(editor.draft(), editor.edit_scope()).empty());
    path.run(200U);
    REQUIRE(path.count(st::Operation::apply_radio) == 1U);
    CHECK(path.view().apply_phase == ModemRadioApplyPhase::sending);
    path.modem.fail_reads = true;
    path.run(200U);
    REQUIRE(path.client.connection().phase == remote::ConnectionPhase::failed);
    CHECK(path.view().apply_phase == ModemRadioApplyPhase::unknown);
    CHECK(path.count(st::Operation::apply_radio) == 1U);
}

TEST_CASE("Radio information this version cannot read is said once, with the station still up and no reads repeated", "[embedded-radio][path]")
{
    Path path;
    path.modem.state.radio_read_body = std::vector<std::byte>{std::byte{0xFF}, std::byte{0x00}};
    path.connect();
    path.run(60'000U);
    CHECK(path.count(st::Operation::read_radio) == 1U);
    CHECK(path.view().availability == ModemRadioAvailability::unreadable);
    CHECK(path.view().read_fault == "The modem's radio information could not be read: The modem's radio information is not valid for this version of modem-terminal.");
    CHECK_FALSE(path.view().can_apply);
    CHECK(path.client.connection().phase == remote::ConnectionPhase::connected);
}

} // namespace modem_test
