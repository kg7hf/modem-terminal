/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio an embedded modem drives, as modem-terminal follows it: when its
// records are read, when a setup may be sent, and what is said of a setup that
// was sent. The machine has no I/O; every case here is values in and values out,
// with the clock given by hand.
#include "modem_radio_session.hpp"
#include "tests/shared/station/radio_records_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <string>
#include <vector>

namespace modem_app::terminal
{
namespace
{

using Kind = ModemRadioStep::Kind;

// A modem session that lists both radio operations.
ModemRadioLink session_link(station::Binding binding = 41U, station::Token epoch = 1U)
{
    ModemRadioLink link{};
    link.connected = true;
    link.binding = binding;
    link.station_epoch = epoch;
    link.can_read = true;
    link.can_apply = true;
    return link;
}

station::RadioSetup ft817_setup()
{
    station::RadioSetup setup{};
    setup.model = 2U;
    setup.baud = 4800U;
    setup.stop_bits = 2U;
    setup.ptt = station::radio_ptt_cat;
    setup.audio_path = station::radio_audio_data_jack;
    return setup;
}

station::StationCommandResult answer(std::uint64_t correlation, station::Operation operation, station::Phase phase, station::Status status = station::Status::ok, station::Binding binding = 41U)
{
    station::StationCommandResult result{};
    result.correlation = correlation;
    result.operation = operation;
    result.binding = binding;
    result.outcome.phase = phase;
    result.outcome.status = status;
    return result;
}

station::StationCommandResult read_answer(std::uint64_t correlation, const station::RadioInfo& info, station::Binding binding = 41U)
{
    auto result = answer(correlation, station::Operation::read_radio, station::Phase::completed, station::Status::ok, binding);
    result.radio = info;
    return result;
}

// The session with the provider played by hand: every request it asks for is
// counted and given the next correlation.
struct Bench
{
    ModemRadioSession session{};
    ModemRadioLink link{session_link()};
    std::uint64_t now{10'000U};
    std::uint64_t correlation{100U};
    unsigned reads{};
    unsigned applies{};
    station::RadioSetup last_setup{};
    std::uint64_t last_read{};
    std::uint64_t last_apply{};

    // One turn of the owner: the request asked for, sent.
    Kind turn(std::uint64_t advance_ms = 20U)
    {
        now += advance_ms;
        const auto step = session.observe(link, now);
        if (step.kind == Kind::read)
        {
            ++reads;
            last_read = ++correlation;
            session.sent(Kind::read, last_read);
        }
        else if (step.kind == Kind::apply)
        {
            ++applies;
            last_setup = step.setup;
            last_apply = ++correlation;
            session.sent(Kind::apply, last_apply);
        }
        return step.kind;
    }

    void run(std::uint64_t milliseconds)
    {
        for (std::uint64_t elapsed = 0U; elapsed < milliseconds; elapsed += 20U)
        {
            static_cast<void>(turn());
        }
    }

    // The modem answers the outstanding read with these records.
    void answer_read(const station::RadioInfo& info) { session.result(read_answer(last_read, info, link.binding), now); }

    // Connected, with the first read answered.
    void settle(const station::RadioInfo& info = modem_test::board_radio_info())
    {
        REQUIRE(turn() == Kind::read);
        answer_read(info);
        REQUIRE(session.view().availability == ModemRadioAvailability::known);
    }
};

} // namespace

TEST_CASE("Without a modem session nothing is asked and a setup is refused", "[modem-radio][session]")
{
    // Before the first turn the view already says why nothing can be applied.
    CHECK_FALSE(ModemRadioSession{}.view().can_apply);
    CHECK(ModemRadioSession{}.view().apply_blocked == "Connect to the modem to set up its radio.");
    Bench bench;
    bench.link = {};
    bench.run(5'000U);
    CHECK(bench.reads == 0U);
    CHECK(bench.session.view().availability == ModemRadioAvailability::not_connected);
    CHECK_FALSE(bench.session.view().can_apply);
    CHECK(bench.session.view().apply_blocked == "Connect to the modem to set up its radio.");
    bench.session.refresh();
    bench.session.config_changed();
    bench.run(5'000U);
    CHECK(bench.reads == 0U);
    CHECK(bench.session.apply(ft817_setup(), bench.session.view().edit_scope) == "Connect to the modem to set up its radio.");
    bench.run(1'000U);
    CHECK(bench.applies == 0U);
}

TEST_CASE("A session that lists the radio operations is read once, and never again by itself", "[modem-radio][session]")
{
    Bench bench;
    CHECK(bench.turn() == Kind::read);
    CHECK(bench.session.view().availability == ModemRadioAvailability::reading);
    CHECK(bench.session.view().reading);
    // No second read while the first is out.
    bench.run(2'000U);
    CHECK(bench.reads == 1U);
    bench.answer_read(modem_test::board_radio_info());
    const auto& view = bench.session.view();
    CHECK(view.availability == ModemRadioAvailability::known);
    REQUIRE(view.have_info);
    CHECK(view.info == modem_test::board_radio_info());
    CHECK(view.info_serial == 1U);
    CHECK_FALSE(view.reading);
    CHECK(view.can_apply);
    CHECK(view.apply_blocked.empty());
    // An hour at rest: no timer reads the radio.
    bench.run(3'600'000U);
    CHECK(bench.reads == 1U);
    CHECK(bench.applies == 0U);
}

TEST_CASE("A modem that lists no radio operations is never asked, and says why nothing can be changed", "[modem-radio][session]")
{
    Bench bench;
    bench.link.can_read = false;
    bench.link.can_apply = false;
    bench.run(2'000U);
    bench.session.refresh();
    bench.session.config_changed();
    bench.run(60'000U);
    CHECK(bench.reads == 0U);
    const auto& view = bench.session.view();
    CHECK(view.availability == ModemRadioAvailability::not_offered);
    CHECK_FALSE(view.have_info);
    CHECK_FALSE(view.can_apply);
    CHECK(view.apply_blocked == modem_radio_not_offered_text());
    CHECK(bench.session.apply(ft817_setup(), view.edit_scope) == modem_radio_not_offered_text());
    bench.run(1'000U);
    CHECK(bench.applies == 0U);
}

TEST_CASE("Any number of reasons to read while a read is out make one more read", "[modem-radio][session]")
{
    Bench bench;
    REQUIRE(bench.turn() == Kind::read);
    bench.session.refresh();
    bench.session.config_changed();
    bench.session.refresh();
    bench.run(500U);
    CHECK(bench.reads == 1U); // Still the one that is out.
    bench.answer_read(modem_test::board_radio_info());
    bench.run(500U);
    CHECK(bench.reads == 2U); // One more for all of them.
    bench.answer_read(modem_test::board_radio_info());
    bench.run(10'000U);
    CHECK(bench.reads == 2U);
    CHECK(bench.session.view().info_serial == 2U);

    // At rest each ask is one read.
    bench.session.refresh();
    bench.run(100U);
    CHECK(bench.reads == 3U);
    bench.answer_read(modem_test::board_radio_info());
    bench.session.config_changed();
    bench.run(100U);
    CHECK(bench.reads == 4U);
}

TEST_CASE("A read that brings nothing says so, keeps what was read before, and is not repeated by itself", "[modem-radio][session]")
{
    Bench bench;
    REQUIRE(bench.turn() == Kind::read);
    SECTION("the first read of the session")
    {
        auto refused = answer(bench.last_read, station::Operation::read_radio, station::Phase::failed, station::Status::incompatible);
        REQUIRE(refused.outcome.diagnostic.assign("The modem's radio information is not valid for this version of modem-terminal"));
        bench.session.result(refused, bench.now);
        const auto& view = bench.session.view();
        CHECK(view.availability == ModemRadioAvailability::unreadable);
        CHECK_FALSE(view.have_info);
        CHECK(view.read_fault == "The modem's radio information could not be read: The modem's radio information is not valid for this version of modem-terminal.");
        CHECK_FALSE(view.can_apply);
        CHECK(view.apply_blocked == view.read_fault);
        bench.run(60'000U);
        CHECK(bench.reads == 1U);
        // The operator's Refresh reads again, and a good answer is taken.
        bench.session.refresh();
        bench.run(100U);
        CHECK(bench.reads == 2U);
        bench.answer_read(modem_test::board_radio_info());
        CHECK(bench.session.view().availability == ModemRadioAvailability::known);
        CHECK(bench.session.view().read_fault.empty());
    }
    SECTION("a later read with no answer")
    {
        bench.answer_read(modem_test::board_radio_info());
        bench.session.refresh();
        bench.run(100U);
        REQUIRE(bench.reads == 2U);
        bench.session.result(answer(bench.last_read, station::Operation::read_radio, station::Phase::unknown, station::Status::unknown_outcome), bench.now);
        const auto& view = bench.session.view();
        CHECK(view.availability == ModemRadioAvailability::known);
        CHECK(view.have_info);
        CHECK(view.info_serial == 1U);
        CHECK(view.read_fault == "The modem did not answer the request for its radio information.");
    }
}

TEST_CASE("A setup is sent only when the modem's records are held, it admits a change, and the setup fits its catalog", "[modem-radio][session]")
{
    Bench bench;
    const auto scope = [&bench] { return bench.session.view().edit_scope; };

    SECTION("before the records are read")
    {
        REQUIRE(bench.turn() == Kind::read);
        CHECK(bench.session.apply(ft817_setup(), scope()) == "The modem's radio information has not been read yet.");
    }
    SECTION("a busy station: refused here, read again, never sent")
    {
        auto busy = modem_test::board_radio_info();
        busy.apply_available = false;
        busy.apply_inhibit = station::Inhibit::busy;
        bench.settle(busy);
        CHECK_FALSE(bench.session.view().can_apply);
        CHECK(bench.session.view().apply_blocked == "The modem is receiving, scanning or transmitting. Stop ALE receive, the scan and any transmission, then apply the radio setup.");
        const auto refusal = bench.session.apply(ft817_setup(), scope());
        CHECK(refusal == "The modem is receiving, scanning or transmitting. Stop ALE receive, the scan and any transmission, then apply the radio setup. The modem's state is being read again.");
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::refused);
        bench.run(200U);
        CHECK(bench.reads == 2U); // The reason was as old as the last read.
        // The station has stopped since: the fresh records admit the setup.
        bench.answer_read(modem_test::board_radio_info());
        CHECK(bench.session.view().can_apply);
        CHECK(bench.session.view().apply_blocked.empty());
    }
    SECTION("a board with nowhere to save a setup")
    {
        auto none = modem_test::board_radio_info();
        none.apply_available = false;
        none.apply_inhibit = station::Inhibit::runtime_fault;
        bench.settle(none);
        CHECK(bench.session.view().apply_blocked == "This board has nowhere to save a radio setup.");
        CHECK_FALSE(bench.session.apply(ft817_setup(), scope()).empty());
    }
    SECTION("a setup the catalog does not allow, with the fields named")
    {
        bench.settle();
        auto setup = ft817_setup();
        setup.baud = 19200U;                    // Not an FT-817 rate.
        setup.civ_address = std::uint8_t{0x7C}; // The FT-817 has no bus address.
        CHECK(bench.session.apply(setup, scope()) == "The setup does not fit the modem's catalog. Nothing was sent.");
        const auto& view = bench.session.view();
        CHECK(view.apply_phase == ModemRadioApplyPhase::refused);
        REQUIRE(view.apply_errors.size() == 2U);
        CHECK(view.apply_errors.values()[0].field == station::field_radio_baud);
        CHECK(view.apply_errors.values()[1].field == station::field_radio_civ_address);
    }
    SECTION("a radio the catalog does not list")
    {
        bench.settle();
        auto setup = ft817_setup();
        setup.model = 9U;
        CHECK_FALSE(bench.session.apply(setup, scope()).empty());
        REQUIRE(bench.session.view().apply_errors.size() == 1U);
        CHECK(bench.session.view().apply_errors.values()[0].field == station::field_radio_model);
        CHECK(bench.session.view().apply_errors.values()[0].status == station::Status::unsupported);
    }
    SECTION("a setup drawn up on an earlier session's records")
    {
        bench.settle();
        CHECK(bench.session.apply(ft817_setup(), scope() - 1U) == "The modem's session has changed since this setup was drawn up. Look at what the modem offers now and apply again.");
    }
    SECTION("a modem that lists the read and not the apply")
    {
        bench.link.can_apply = false;
        bench.settle();
        CHECK_FALSE(bench.session.view().can_apply);
        CHECK(bench.session.apply(ft817_setup(), scope()) == modem_radio_not_offered_text());
    }
    bench.run(2'000U);
    CHECK(bench.applies == 0U); // Nothing above reached the modem.
}

TEST_CASE("A setup is accepted, then saved, and saved is not said to be a radio connected", "[modem-radio][session]")
{
    Bench bench;
    bench.settle();
    const auto setup = ft817_setup();
    REQUIRE(bench.session.apply(setup, bench.session.view().edit_scope).empty());
    CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::sending);
    CHECK_FALSE(bench.session.view().can_apply);
    // A second setup while one is on its way is turned away, and the first keeps its account.
    CHECK(bench.session.apply(setup, bench.session.view().edit_scope) == "A radio setup is already on its way to the modem.");
    CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::sending);

    REQUIRE(bench.turn() == Kind::apply);
    CHECK(bench.last_setup == setup);
    bench.run(1'000U);
    CHECK(bench.applies == 1U); // Sent once.
    CHECK(bench.reads == 1U);   // Nothing else goes out while it is unanswered.

    bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::accepted), bench.now);
    CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::accepted);
    CHECK(bench.session.view().apply_message == "The modem accepted the setup and is saving it.");
    bench.run(1'000U);
    CHECK(bench.reads == 1U);

    bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::completed), bench.now);
    CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::completed);
    CHECK(bench.session.view().apply_message == "The modem saved the setup and gave it to its radio service. Whether a radio answered is shown under the radio in use: it is read again over the next "
                                                "15 seconds, and after that with Read from the modem.");
    // The records are read at once: the page shows what the modem holds.
    REQUIRE(bench.turn() == Kind::read);
    auto waiting = modem_test::board_radio_info();
    waiting.saved = station::RadioRecord{1U, setup};
    waiting.binding = {};
    waiting.binding.state = station::RadioBindingState::waiting;
    waiting.binding.model = 2U;
    bench.answer_read(waiting);
    CHECK(bench.session.view().info.saved->setup == setup);
    CHECK(bench.session.view().info.binding.state == station::RadioBindingState::waiting);
    CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::completed); // Still only saved.
    CHECK(bench.session.view().can_apply);
}

// The modem publishes nothing when its radio task has acted on a saved setup,
// and the binding names no setup revision. So no read can show that the modem
// has finished: the follow-up reads are made whatever the earlier ones showed.
TEST_CASE("After a saved setup the binding is read again 1, 2, 4 and 8 seconds apart whatever it shows, and then no more", "[modem-radio][session]")
{
    Bench bench;
    bench.settle();

    // Every read after the save, with the time since the save, answered by the modem's records at that time.
    const auto reads_after_save = [&bench](const station::RadioSetup& setup, const std::function<station::RadioInfo(std::uint64_t)>& records)
    {
        REQUIRE(bench.session.apply(setup, bench.session.view().edit_scope).empty());
        REQUIRE(bench.turn() == Kind::apply);
        bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::completed), bench.now);
        const auto saved_at = bench.now;
        std::vector<std::uint64_t> read_at;
        for (std::uint64_t elapsed = 0U; elapsed < 120'000U; elapsed += 20U)
        {
            if (bench.turn() == Kind::read)
            {
                read_at.push_back(bench.now - saved_at);
                bench.answer_read(records(read_at.back()));
            }
        }
        return read_at;
    };
    const auto check_schedule = [](const std::vector<std::uint64_t>& read_at)
    {
        REQUIRE(read_at.size() == 5U); // The one after the answer, and four follow-ups.
        CHECK(read_at[0] <= 40U);
        CHECK((read_at[1] >= 1'000U && read_at[1] < 1'100U));
        CHECK((read_at[2] >= 3'000U && read_at[2] < 3'100U));
        CHECK((read_at[3] >= 7'000U && read_at[3] < 7'100U));
        CHECK((read_at[4] >= 15'000U && read_at[4] < 15'100U));
    };

    SECTION("the radio never appears: four more reads, then quiet")
    {
        const auto setup = ft817_setup();
        auto waiting = modem_test::board_radio_info();
        waiting.saved = station::RadioRecord{1U, setup};
        waiting.binding = {};
        waiting.binding.state = station::RadioBindingState::waiting;
        check_schedule(reads_after_save(setup, [&](std::uint64_t) { return waiting; }));
        CHECK(bench.session.view().info.binding.state == station::RadioBindingState::waiting);
        const auto reads = bench.reads;
        bench.run(600'000U);
        CHECK(bench.reads == reads);
    }
    SECTION("the same radio at another speed: the binding from before is not the answer, and the later refusal is shown")
    {
        // The IC-9100 is in use. The same model is saved at 9600 baud. The modem's
        // radio task has not acted yet at the first reads: they show the binding from
        // before, the same model, bound. Then the device is refused.
        station::RadioSetup setup{};
        setup.model = 1U;
        setup.baud = 9600U;
        setup.stop_bits = 1U;
        setup.ptt = station::radio_ptt_cat;
        setup.civ_address = std::uint8_t{0x7CU};
        setup.audio_path = station::radio_audio_own_usb;
        auto before = modem_test::board_radio_info();
        before.saved = station::RadioRecord{1U, setup};
        REQUIRE(before.binding.state == station::RadioBindingState::bound);
        REQUIRE(before.binding.model == setup.model);
        auto refused = before;
        refused.binding.state = station::RadioBindingState::refused;
        REQUIRE(refused.binding.reason.assign("the radio driver refused the setup"));
        check_schedule(reads_after_save(setup, [&](std::uint64_t since) { return since < 2'000U ? before : refused; }));
        CHECK(bench.session.view().info.binding.state == station::RadioBindingState::refused);
        CHECK(bench.session.view().info.binding.reason.view() == "the radio driver refused the setup");
    }
    SECTION("the radio is bound at once: its control state is still followed")
    {
        const auto setup = ft817_setup();
        auto bound = modem_test::board_radio_info();
        bound.saved = station::RadioRecord{1U, setup};
        bound.binding.model = 2U;
        bound.binding.radio_state = station::RadioControlState::disconnected;
        auto answering = bound;
        answering.binding.radio_state = station::RadioControlState::receive;
        check_schedule(reads_after_save(setup, [&](std::uint64_t since) { return since < 5'000U ? bound : answering; }));
        CHECK(bench.session.view().info.binding.state == station::RadioBindingState::bound);
        CHECK(bench.session.view().info.binding.radio_state == station::RadioControlState::receive);
    }
    SECTION("a session that ends takes the follow-ups with it")
    {
        const auto setup = ft817_setup();
        REQUIRE(bench.session.apply(setup, bench.session.view().edit_scope).empty());
        REQUIRE(bench.turn() == Kind::apply);
        bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::completed), bench.now);
        REQUIRE(bench.turn() == Kind::read);
        bench.answer_read(modem_test::board_radio_info());
        bench.link = {};
        bench.run(1'000U);
        bench.link = session_link(42U);
        bench.settle();
        const auto reads = bench.reads;
        bench.run(120'000U);
        CHECK(bench.reads == reads); // The new session reads once and owes nothing from the one before.
    }
}

TEST_CASE("A setup the modem refuses, could not save or never answered is told apart, and each is followed by one read", "[modem-radio][session]")
{
    Bench bench;
    bench.settle();
    REQUIRE(bench.session.apply(ft817_setup(), bench.session.view().edit_scope).empty());
    REQUIRE(bench.turn() == Kind::apply);

    SECTION("rejected as busy, in the modem's words")
    {
        auto rejected = answer(bench.last_apply, station::Operation::apply_radio, station::Phase::rejected, station::Status::busy);
        REQUIRE(rejected.outcome.diagnostic.assign("stop receive, the scan and any transmission before changing the radio"));
        bench.session.result(rejected, bench.now);
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::refused);
        CHECK(bench.session.view().apply_message == "The modem refused the setup: stop receive, the scan and any transmission before changing the radio.");
    }
    SECTION("rejected with field errors")
    {
        auto rejected = answer(bench.last_apply, station::Operation::apply_radio, station::Phase::rejected, station::Status::invalid);
        REQUIRE(rejected.outcome.errors.push_back(station::FieldError{station::field_radio_audio_path, std::nullopt, std::nullopt, station::Status::unsupported}));
        bench.session.result(rejected, bench.now);
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::refused);
        CHECK(bench.session.view().apply_message == "The modem refused the setup. Nothing was changed.");
        REQUIRE(bench.session.view().apply_errors.size() == 1U);
        CHECK(bench.session.view().apply_errors.values()[0].field == station::field_radio_audio_path);
    }
    SECTION("rejected as stale")
    {
        bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::rejected, station::Status::stale), bench.now);
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::refused);
        CHECK(bench.session.view().apply_message.starts_with("The modem's station changed since the setup was drawn up."));
    }
    SECTION("accepted, then not saved")
    {
        bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::accepted), bench.now);
        auto failed = answer(bench.last_apply, station::Operation::apply_radio, station::Phase::failed, station::Status::persistence_failure);
        REQUIRE(failed.outcome.diagnostic.assign("the card write failed; the saved radio setup is unchanged"));
        bench.session.result(failed, bench.now);
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::failed);
        CHECK(bench.session.view().apply_message == "The modem accepted the setup and could not save it: the card write failed; the saved radio setup is unchanged.");
    }
    SECTION("never answered")
    {
        bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::unknown, station::Status::unknown_outcome), bench.now);
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::unknown);
        CHECK(bench.session.view().apply_message == "The modem did not answer. The setup may or may not be saved: what the modem holds is being read again.");
    }
    // One read shows what the modem holds; with nothing saved there is nothing to wait for.
    CHECK(bench.turn() == Kind::read);
    bench.answer_read(modem_test::board_radio_info());
    bench.run(60'000U);
    CHECK(bench.reads == 2U);
    CHECK(bench.applies == 1U); // Never sent again by itself.
    CHECK(bench.session.view().can_apply);
}

TEST_CASE("A new session is a new edit scope: the old records, results and drafts do not carry over", "[modem-radio][session]")
{
    Bench bench;
    bench.settle();
    const auto first_scope = bench.session.view().edit_scope;
    const auto first_read = bench.last_read;

    SECTION("a reconnect brings a new binding")
    {
        bench.link.binding = 42U;
    }
    SECTION("the modem's station restarted under the same connection")
    {
        bench.link.station_epoch = 2U;
    }
    REQUIRE(bench.turn() == Kind::read); // The new session's own first read.
    const auto& view = bench.session.view();
    CHECK(view.edit_scope != first_scope);
    CHECK_FALSE(view.have_info);
    CHECK(view.availability == ModemRadioAvailability::reading);
    // A setup drawn up on the earlier records is refused and never sent.
    CHECK_FALSE(bench.session.apply(ft817_setup(), first_scope).empty());
    // An answer of the earlier session, arriving late, says nothing of this one.
    bench.session.result(read_answer(first_read, modem_test::board_radio_info(), 41U), bench.now);
    CHECK_FALSE(bench.session.view().have_info);
    bench.session.result(read_answer(first_read, modem_test::board_radio_info(), bench.link.binding), bench.now);
    CHECK_FALSE(bench.session.view().have_info);
    bench.answer_read(modem_test::board_radio_info());
    CHECK(bench.session.view().have_info);
    bench.run(1'000U);
    CHECK(bench.applies == 0U);
}

TEST_CASE("When the session ends, a setup on its way is an unknown outcome and one not yet sent was not sent", "[modem-radio][session]")
{
    Bench bench;
    bench.settle();
    const auto scope = bench.session.view().edit_scope;
    REQUIRE(bench.session.apply(ft817_setup(), scope).empty());

    SECTION("sent and unanswered")
    {
        REQUIRE(bench.turn() == Kind::apply);
        bench.link = {};
        static_cast<void>(bench.turn());
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::unknown);
        CHECK(bench.session.view().apply_message.starts_with("The modem's session ended before it answered."));
        // The late answer of the ended session changes nothing.
        bench.session.result(answer(bench.last_apply, station::Operation::apply_radio, station::Phase::completed), bench.now);
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::unknown);
        // The unknown outcome stays on the page into the next session, whose first read settles it.
        bench.link = session_link(43U);
        REQUIRE(bench.turn() == Kind::read);
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::unknown);
    }
    SECTION("admitted here and not yet sent")
    {
        bench.link = {};
        static_cast<void>(bench.turn());
        CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::refused);
        CHECK(bench.session.view().apply_message == "The modem's session ended before the setup was sent. Nothing was changed.");
        bench.link = session_link(43U);
        bench.run(1'000U);
        CHECK(bench.applies == 0U); // It is not sent to the session after.
    }
    CHECK(bench.session.view().edit_scope != scope);
    const auto& view = bench.session.view();
    CHECK((view.availability == ModemRadioAvailability::not_connected || view.availability == ModemRadioAvailability::reading));
}

TEST_CASE("A request the provider would not take is not hammered: a read waits a second, a setup goes back to the operator", "[modem-radio][session]")
{
    ModemRadioSession session;
    const auto link = session_link();
    std::uint64_t now = 1'000U;
    REQUIRE(session.observe(link, now).kind == Kind::read);
    session.not_sent(Kind::read, "busy", now);
    unsigned asked = 0U;
    for (; now < 1'980U; now += 20U)
    {
        asked += session.observe(link, now).kind == Kind::read ? 1U : 0U;
    }
    CHECK(asked == 0U);
    REQUIRE(session.observe(link, 2'000U).kind == Kind::read);
    session.sent(Kind::read, 7U);
    session.result(read_answer(7U, modem_test::board_radio_info()), 2'000U);
    REQUIRE(session.view().have_info);

    REQUIRE(session.apply(ft817_setup(), session.view().edit_scope).empty());
    REQUIRE(session.observe(link, 2'020U).kind == Kind::apply);
    session.not_sent(Kind::apply, "The modem connection is busy. Nothing was changed: apply again in a moment.", 2'020U);
    CHECK(session.view().apply_phase == ModemRadioApplyPhase::refused);
    CHECK(session.view().apply_message == "The modem connection is busy. Nothing was changed: apply again in a moment.");
    for (now = 2'040U; now < 20'000U; now += 20U)
    {
        CHECK(session.observe(link, now).kind == Kind::none);
    }
}

TEST_CASE("Results of other commands, and of other operations with the same number, change nothing", "[modem-radio][session]")
{
    Bench bench;
    bench.settle();
    const auto before = bench.session.view().revision;
    bench.session.result(answer(5U, station::Operation::set_receive_enabled, station::Phase::completed), bench.now);
    bench.session.result(answer(bench.last_read, station::Operation::read_radio, station::Phase::completed), bench.now); // Already answered.
    bench.session.result(answer(bench.last_read + 50U, station::Operation::apply_radio, station::Phase::completed), bench.now);
    CHECK(bench.session.view().revision == before);
    CHECK(bench.session.view().apply_phase == ModemRadioApplyPhase::none);
}

} // namespace modem_app::terminal
