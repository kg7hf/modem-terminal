/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Radio tab's words and draft when the station runs on an embedded modem:
// what the modem's records read as, what the operator may choose for each radio
// the modem lists, and when the draft follows the modem or keeps the operator's
// changes. Plain values in, plain values out.
#include "modem_radio_panel.hpp"
#include "tests/shared/station/radio_records_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace modem_app::terminal
{
namespace
{

// The session's view with records held, as a read leaves it.
ModemRadioView view_of(const station::RadioInfo& info, std::uint64_t scope = 7U, std::uint64_t serial = 1U)
{
    ModemRadioView view{};
    view.availability = ModemRadioAvailability::known;
    view.have_info = true;
    view.info = info;
    view.info_serial = serial;
    view.edit_scope = scope;
    view.can_apply = true;
    return view;
}

std::vector<std::uint32_t> values(const std::vector<RadioChoice>& choices)
{
    std::vector<std::uint32_t> out;
    std::ranges::transform(choices, std::back_inserter(out), [](const RadioChoice& choice) { return choice.value; });
    return out;
}

std::vector<std::string> texts(const std::vector<RadioChoice>& choices)
{
    std::vector<std::string> out;
    std::ranges::transform(choices, std::back_inserter(out), [](const RadioChoice& choice) { return choice.text; });
    return out;
}

// A radio of a later firmware: a protocol, a PTT method and an audio path this
// version has no names for.
station::RadioModel later_radio()
{
    return modem_test::radio_model(9U, "Later HF-1", 7U, {57600U, 115200U}, 115200U, 0x02U, 2U, 0x08U, std::nullopt, false, 0x20U, false);
}

} // namespace

TEST_CASE("With nothing saved the draft is automatic, never a radio guessed for the operator", "[modem-radio][editor]")
{
    ModemRadioEditor editor;
    CHECK_FALSE(editor.loaded());
    CHECK(editor.take(view_of(modem_test::board_radio_info())));
    REQUIRE(editor.loaded());
    // An IC-9100 is bound, and the draft still is what the modem holds: automatic.
    CHECK(editor.draft() == station::RadioSetup{});
    CHECK(editor.draft().model == station::radio_model_automatic);
    CHECK(editor.model() == nullptr);
    CHECK_FALSE(editor.edited());
    CHECK(editor.errors().empty());
    CHECK(editor.edit_scope() == 7U);

    // The models are the modem's own list, and automatic says what it can find.
    CHECK(values(editor.models()) == std::vector<std::uint32_t>{0U, 1U, 2U, 3U});
    CHECK(texts(editor.models()) == std::vector<std::string>{"Automatic: the modem picks by USB identity (Icom IC-9100, RT1170 radio simulator)", "Icom IC-9100 (Icom CI-V)",
                                                             "Yaesu FT-817 (Yaesu CAT)", "RT1170 radio simulator (Icom CI-V)"});
    // Automatic carries no other choice.
    CHECK(editor.bauds().empty());
    CHECK(editor.stop_bits().empty());
    CHECK(editor.ptt_methods().empty());
    CHECK(editor.audio_paths().empty());
    CHECK_FALSE(editor.takes_address());
    CHECK_FALSE(editor.offers_tuner());
}

TEST_CASE("Choosing the FT-817 loads its defaults and offers only what its catalog entry allows", "[modem-radio][editor]")
{
    ModemRadioEditor editor;
    REQUIRE(editor.take(view_of(modem_test::board_radio_info())));
    editor.choose_model(2U);
    CHECK(editor.edited());
    const auto& draft = editor.draft();
    CHECK(draft.model == 2U);
    CHECK(draft.baud == 4800U);
    CHECK(draft.stop_bits == 2U);
    CHECK(draft.ptt == station::radio_ptt_cat);
    CHECK_FALSE(draft.civ_address.has_value());
    CHECK_FALSE(draft.use_tuner);
    CHECK(draft.audio_path == station::radio_audio_data_jack);
    CHECK(editor.errors().empty());

    CHECK(values(editor.bauds()) == std::vector<std::uint32_t>{4800U, 9600U, 38400U});
    CHECK(texts(editor.stop_bits()) == std::vector<std::string>{"1 stop bit", "2 stop bits"});
    CHECK(texts(editor.ptt_methods()) == std::vector<std::string>{"CAT command"});
    CHECK(texts(editor.audio_paths()) == std::vector<std::string>{"DATA jack", "Microphone jack"});
    CHECK_FALSE(editor.takes_address());
    CHECK_FALSE(editor.offers_tuner());

    // Every offered value fits; a value the entry does not offer is named by its field.
    editor.set_baud(38400U);
    editor.set_stop_bits(1U);
    editor.set_audio_path(station::radio_audio_mic_jack);
    CHECK(editor.errors().empty());
    editor.set_use_tuner(true);
    editor.set_civ_address(0x7CU);
    const auto errors = editor.errors();
    REQUIRE(errors.size() == 2U);
    CHECK(errors.values()[0].field == station::field_radio_civ_address);
    CHECK(errors.values()[1].field == station::field_radio_tuner);
}

TEST_CASE("Choosing the IC-9100 loads its defaults: 19200 baud, one stop bit, address 7Ch, its own USB audio", "[modem-radio][editor]")
{
    ModemRadioEditor editor;
    REQUIRE(editor.take(view_of(modem_test::board_radio_info())));
    editor.choose_model(1U);
    const auto& draft = editor.draft();
    CHECK(draft.baud == 19200U);
    CHECK(draft.stop_bits == 1U);
    CHECK(draft.civ_address == std::uint8_t{0x7CU});
    CHECK_FALSE(draft.use_tuner);
    CHECK(draft.audio_path == station::radio_audio_own_usb);
    CHECK(editor.errors().empty());

    CHECK(values(editor.bauds()) == std::vector<std::uint32_t>{4800U, 9600U, 19200U});
    CHECK(texts(editor.stop_bits()) == std::vector<std::string>{"1 stop bit"});
    CHECK(texts(editor.audio_paths()) == std::vector<std::string>{"USB audio of the radio"});
    CHECK(editor.takes_address());
    CHECK(editor.offers_tuner());

    editor.set_use_tuner(true);
    editor.set_civ_address(0x70U);
    CHECK(editor.errors().empty());
    // No address at all is not a CI-V setup; neither is one above DFh.
    editor.set_civ_address(0U);
    REQUIRE(editor.errors().size() == 1U);
    CHECK(editor.errors().values()[0].field == station::field_radio_civ_address);
    editor.set_civ_address(0xE0U);
    CHECK(editor.errors().size() == 1U);

    // Back to automatic: every other value goes with the model.
    editor.choose_model(station::radio_model_automatic);
    CHECK(editor.draft() == station::RadioSetup{});
    CHECK_FALSE(editor.edited());
}

TEST_CASE("A radio of a later firmware is offered from its catalog entry, by number where this version has no name", "[modem-radio][editor]")
{
    auto info = modem_test::board_radio_info();
    REQUIRE(info.catalog.push_back(later_radio()));
    ModemRadioEditor editor;
    REQUIRE(editor.take(view_of(info)));
    CHECK(texts(editor.models()).back() == "Later HF-1 (protocol 7)");
    editor.choose_model(9U);
    const auto& draft = editor.draft();
    CHECK(draft.baud == 115200U);
    CHECK(draft.stop_bits == 2U);
    CHECK(draft.ptt == 3U);
    CHECK(draft.audio_path == 5U);
    CHECK_FALSE(draft.civ_address.has_value());
    CHECK(texts(editor.stop_bits()) == std::vector<std::string>{"2 stop bits"});
    CHECK(texts(editor.ptt_methods()) == std::vector<std::string>{"PTT method 3"});
    CHECK(texts(editor.audio_paths()) == std::vector<std::string>{"audio path 5"});
    // It can be applied as it is: the modem's own rules pass it.
    CHECK(editor.errors().empty());
    CHECK(radio_setup_text(info.catalog.values(), draft) == "Later HF-1: 115200 baud, 2 stop bits, PTT: PTT method 3, audio: audio path 5");
}

TEST_CASE("A saved setup the catalog no longer covers is shown as it is and named as not fitting", "[modem-radio][editor]")
{
    auto info = modem_test::board_radio_info();
    station::RadioSetup held{};
    SECTION("a model the catalog does not list")
    {
        held.model = 9U;
        held.baud = 9600U;
        held.stop_bits = 1U;
        info.saved = station::RadioRecord{3U, held};
        ModemRadioEditor editor;
        REQUIRE(editor.take(view_of(info)));
        CHECK(editor.draft() == held);
        CHECK_FALSE(editor.edited());
        CHECK(texts(editor.models()).back() == "Model 9 (not in this modem's catalog)");
        CHECK(editor.model() == nullptr);
        REQUIRE(editor.errors().size() == 1U);
        CHECK(editor.errors().values()[0].field == station::field_radio_model);
        CHECK(editor.errors().values()[0].status == station::Status::unsupported);
        CHECK(radio_saved_text(info) == "Saved on the modem (revision 3): Model 9 (not in this modem's catalog): 9600 baud, 1 stop bit, PTT: CAT command, audio: USB audio of the radio.");
    }
    SECTION("a baud rate the entry does not offer")
    {
        held.model = 2U;
        held.baud = 19200U;
        held.stop_bits = 2U;
        held.audio_path = station::radio_audio_data_jack;
        info.saved = station::RadioRecord{3U, held};
        ModemRadioEditor editor;
        REQUIRE(editor.take(view_of(info)));
        CHECK(texts(editor.bauds()) == std::vector<std::string>{"4800 baud", "9600 baud", "38400 baud", "19200 baud (not offered for this radio)"});
        REQUIRE(editor.errors().size() == 1U);
        CHECK(editor.errors().values()[0].field == station::field_radio_baud);
    }
}

TEST_CASE("The draft follows the modem until the operator changes it, keeps the change across reads, and goes with the session", "[modem-radio][editor]")
{
    auto info = modem_test::board_radio_info();
    ModemRadioEditor editor;
    REQUIRE(editor.take(view_of(info, 7U, 1U)));

    // Untouched: a fresh read that brings a saved setup replaces the draft.
    station::RadioSetup saved{};
    saved.model = 1U;
    saved.baud = 9600U;
    saved.stop_bits = 1U;
    saved.civ_address = std::uint8_t{0x7CU};
    info.saved = station::RadioRecord{1U, saved};
    CHECK(editor.take(view_of(info, 7U, 2U)));
    CHECK(editor.draft() == saved);
    CHECK_FALSE(editor.take(view_of(info, 7U, 3U))); // The same again changes nothing.

    // The operator's change stands across reads of the same session.
    editor.choose_model(2U);
    editor.set_baud(9600U);
    const auto mine = editor.draft();
    CHECK(editor.edited());
    info.binding.radio_state = station::RadioControlState::transmitting;
    CHECK_FALSE(editor.take(view_of(info, 7U, 4U)));
    CHECK(editor.draft() == mine);

    // Reselecting the model the modem holds brings back the values it holds.
    editor.choose_model(1U);
    CHECK(editor.draft() == saved);
    CHECK_FALSE(editor.edited());

    // Revert does the same from anywhere.
    editor.choose_model(2U);
    editor.revert();
    CHECK(editor.draft() == saved);

    // Once the modem holds what was drafted, the draft is no longer an edit.
    editor.choose_model(2U);
    info.saved = station::RadioRecord{2U, editor.draft()};
    CHECK_FALSE(editor.take(view_of(info, 7U, 5U)));
    CHECK_FALSE(editor.edited());

    // A new session: the draft is the new session's records, whatever was being edited.
    editor.set_baud(38400U);
    REQUIRE(editor.edited());
    auto other = modem_test::board_radio_info();
    CHECK(editor.take(view_of(other, 8U, 1U)));
    CHECK(editor.draft() == station::RadioSetup{});
    CHECK(editor.edit_scope() == 8U);

    // No records: nothing to draft on.
    ModemRadioView gone{};
    gone.edit_scope = 9U;
    CHECK(editor.take(gone));
    CHECK_FALSE(editor.loaded());
    CHECK_FALSE(editor.take(gone));
}

TEST_CASE("The saved setup and the radio in use are told in separate sentences", "[modem-radio][words]")
{
    auto info = modem_test::board_radio_info();
    CHECK(radio_saved_text(info) == "Nothing is saved on the modem. It runs automatic: it picks the radio by USB identity.");
    CHECK(radio_binding_text(info) == "In use: Icom IC-9100, USB 10C4:EA60, control port 0. Radio control: in receive.");

    station::RadioSetup automatic{};
    info.saved = station::RadioRecord{2U, automatic};
    CHECK(radio_saved_text(info) == "Saved on the modem (revision 2): automatic, picked by the modem from the USB identity.");

    station::RadioSetup icom{};
    icom.model = 1U;
    icom.baud = 19200U;
    icom.stop_bits = 1U;
    icom.civ_address = std::uint8_t{0x7CU};
    icom.use_tuner = true;
    info.saved = station::RadioRecord{4U, icom};
    CHECK(radio_saved_text(info) == "Saved on the modem (revision 4): Icom IC-9100: 19200 baud, 1 stop bit, PTT: CAT command, CI-V address 7Ch, antenna tuner used, audio: USB audio of the radio.");

    // An FT-817 is saved and the modem waits for it: the IC-9100 it used before is not claimed.
    station::RadioSetup yaesu{};
    yaesu.model = 2U;
    yaesu.baud = 4800U;
    yaesu.stop_bits = 2U;
    yaesu.audio_path = station::radio_audio_data_jack;
    info.saved = station::RadioRecord{5U, yaesu};
    info.binding = {};
    info.binding.state = station::RadioBindingState::waiting;
    info.binding.model = 2U;
    REQUIRE(info.binding.reason.assign("no FT-817 adapter on the USB host port"));
    CHECK(radio_saved_text(info) == "Saved on the modem (revision 5): Yaesu FT-817: 4800 baud, 2 stop bits, PTT: CAT command, audio: DATA jack.");
    CHECK(radio_binding_text(info) == "Waiting for Yaesu FT-817: no device the setup accepts is attached to the modem. The modem says: no FT-817 adapter on the USB host port.");

    info.binding.state = station::RadioBindingState::refused;
    info.binding.usb_vid = 0x0403U;
    info.binding.usb_pid = 0x6015U;
    REQUIRE(info.binding.reason.assign("the radio did not answer"));
    CHECK(radio_binding_text(info) == "Refused: Yaesu FT-817 (USB 0403:6015) is attached and could not be used. The modem says: the radio did not answer.");

    info.binding = {};
    CHECK(radio_binding_text(info) == "No radio in use.");
    info.binding.state = station::RadioBindingState::waiting;
    CHECK(radio_binding_text(info) == "Waiting for a radio: no device the setup accepts is attached to the modem.");
}

TEST_CASE("A refused setup's fields are named in words", "[modem-radio][words]")
{
    const std::vector<station::FieldError> errors{{station::field_radio_baud, std::nullopt, std::nullopt, station::Status::invalid},
                                                  {station::field_radio_tuner, std::nullopt, std::nullopt, station::Status::unsupported},
                                                  {99U, std::nullopt, std::nullopt, station::Status::invalid}};
    CHECK(radio_field_errors_text(errors) == "baud rate: not valid; antenna tuner: not offered for this radio; field 99: not valid");
    CHECK(radio_field_errors_text({}).empty());
}

TEST_CASE("The panel says where the page stands and keeps the saved setup apart from the radio in use", "[modem-radio][panel]")
{
    SECTION("a station on this PC has no modem radio")
    {
        const auto panel = make_modem_radio_panel(false, {}, {});
        CHECK_FALSE(panel.embedded);
        CHECK(panel.saved.empty());
        CHECK(panel.binding.empty());
    }
    SECTION("not connected")
    {
        const auto panel = make_modem_radio_panel(true, "Embedded modem on COM7 (not connected)", {});
        CHECK(panel.embedded);
        CHECK(panel.target == "Embedded modem on COM7 (not connected)");
        CHECK(panel.status == "Connect to the modem on the Modem tab. Its radio is read when it answers.");
        CHECK(panel.saved.empty());
    }
    SECTION("older firmware, or a board with no radio to choose")
    {
        ModemRadioView view{};
        view.availability = ModemRadioAvailability::not_offered;
        const auto panel = make_modem_radio_panel(true, "Embedded modem on COM7, firmware 0.9", view);
        CHECK(panel.status == modem_radio_not_offered_text());
        CHECK(panel.saved.empty());
        CHECK(panel.binding.empty());
    }
    SECTION("records held")
    {
        auto view = view_of(modem_test::board_radio_info());
        auto panel = make_modem_radio_panel(true, "Embedded modem on COM7, firmware 1.4", view);
        CHECK(panel.status.empty());
        CHECK(panel.saved == radio_saved_text(view.info));
        CHECK(panel.binding == radio_binding_text(view.info));
        view.reading = true;
        CHECK(make_modem_radio_panel(true, {}, view).status == "Reading the modem's radio information again.");
        view.read_fault = "The modem did not answer the request for its radio information.";
        CHECK(make_modem_radio_panel(true, {}, view).status == "The modem did not answer the request for its radio information. What is shown was read before.");
        REQUIRE(view.apply_errors.push_back(station::FieldError{station::field_radio_ptt, std::nullopt, std::nullopt, station::Status::unsupported}));
        CHECK(make_modem_radio_panel(true, {}, view).apply_errors == "PTT method: not offered for this radio");
    }
}

} // namespace modem_app::terminal
