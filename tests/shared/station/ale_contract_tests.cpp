/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Portable station contract: what does not fit a bounded record, what a copied
// request owns, and how results are reserved. Built by the desktop graph and
// by the standalone portable/ entry from this one source.
#include "shared/station/ale_contract.hpp"
#include "shared/station/ale_result_reservations.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace modem_test
{
namespace
{
using namespace modem_app::station;

TEST_CASE("A bounded record takes nothing that does not fit and keeps what it held", "[standalone-terminal][remote-ale-p1]")
{
    Address address{};
    REQUIRE(address.assign("KG7HF"));
    // One byte past the bound is refused whole; the stored address is intact.
    CHECK_FALSE(address.assign("ABCDEFGHIJKLMNOP"));
    CHECK(address.view() == "KG7HF");
    REQUIRE(address.assign("ABCDEFGHIJKLMNO"));
    CHECK(address.size() == max_address_bytes);

    BoundedList<std::uint8_t, max_group_members> members{};
    for (std::size_t index = 0U; index < max_group_members; ++index)
    {
        REQUIRE(members.push_back(static_cast<std::uint8_t>(index)));
    }
    CHECK_FALSE(members.push_back(std::uint8_t{99U}));
    CHECK(members.size() == max_group_members);
    CHECK(members.values().back() == 31U);
    const std::array<std::uint8_t, max_group_members + 1U> too_many{};
    CHECK_FALSE(members.assign(too_many));
    CHECK(members.values().back() == 31U);

    // Editing in place: the source is the list's own storage.
    BoundedList<std::uint8_t, max_group_members> indices{};
    const std::array<std::uint8_t, 3U> three{std::uint8_t{4U}, std::uint8_t{5U}, std::uint8_t{6U}};
    REQUIRE(indices.assign(three));
    REQUIRE(indices.assign(indices.values()));
    CHECK(std::ranges::equal(indices.values(), three));
    // Removing the first member keeps the others, in order.
    REQUIRE(indices.assign(indices.values().subspan(1U)));
    REQUIRE(indices.size() == 2U);
    CHECK(indices.values()[0] == 5U);
    CHECK(indices.values()[1] == 6U);
    // The element that fell off the end is cleared, so equal lists compare equal.
    BoundedList<std::uint8_t, max_group_members> expected{};
    REQUIRE(expected.push_back(std::uint8_t{5U}));
    REQUIRE(expected.push_back(std::uint8_t{6U}));
    CHECK(indices == expected);

    // The same holds for text taken from its own view.
    REQUIRE(address.assign("KG7HF"));
    REQUIRE(address.assign(address.view()));
    CHECK(address.view() == "KG7HF");
    REQUIRE(address.assign(address.view().substr(2U)));
    CHECK(address.view() == "7HF");
    REQUIRE(address.assign(address.view().substr(0U, 1U)));
    CHECK(address.view() == "7");
}

TEST_CASE("A settings record at every wire maximum fits and compares as a value", "[standalone-terminal][remote-ale-p1]")
{
    const std::string id(max_id_bytes, 'i');
    const std::string name(max_name_bytes, 'n');
    // The record is about ten kilobytes; it lives on the heap in this test only.
    auto settings = std::make_unique<Settings>();
    REQUIRE(settings->profile_id.assign(id));
    REQUIRE(settings->profile_name.assign(std::string(max_profile_name_bytes, 'p')));
    REQUIRE(settings->own.assign("ABCDEFGHIJKLMNO"));
    for (std::size_t index = 0U; index < max_channels; ++index)
    {
        Channel channel{};
        REQUIRE(channel.id.assign(id));
        REQUIRE(channel.name.assign(name));
        channel.frequency_hz = min_frequency_hz + index;
        REQUIRE(settings->channels.push_back(channel));
    }
    CHECK_FALSE(settings->channels.push_back(Channel{}));
    for (std::size_t index = 0U; index < max_groups; ++index)
    {
        Group group{};
        REQUIRE(group.id.assign(id));
        REQUIRE(group.name.assign(name));
        for (std::size_t member = 0U; member < max_group_members; ++member)
        {
            REQUIRE(group.channel_indices.push_back(static_cast<std::uint8_t>(member)));
        }
        group.dwell_ms = max_dwell_ms;
        REQUIRE(settings->groups.push_back(group));
    }
    CHECK_FALSE(settings->groups.push_back(Group{}));
    settings->selected_group = std::uint8_t{15U};
    settings->parked_tx_hz = max_frequency_hz;
    settings->loss_policy = LossPolicy::receive_scan_only;

    auto copy = std::make_unique<Settings>(*settings);
    CHECK(*copy == *settings);
    copy->groups.values().back().channel_indices.values().back() = 0U;
    CHECK_FALSE(*copy == *settings);
}

TEST_CASE("A copied request owns its text and candidate after the caller's storage is gone", "[standalone-terminal][remote-ale-p1]")
{
    auto request = std::make_unique<StationRequest>();
    {
        auto peer = std::make_unique<std::string>("W1AW");
        auto text = std::make_unique<std::string>("QSL AT 1800Z");
        auto candidate = std::make_unique<Settings>();
        REQUIRE(candidate->own.assign("KG7HF"));
        const StationRequestView message{
            .correlation = 7U, .operation = Operation::call_with_message, .binding = 1U, .scope = {.station_epoch = 3U, .command_scope = 4U}, .peer = *peer, .text = *text};
        REQUIRE(copy_request(message, *request) == Status::ok);
        const StationRequestView apply{.correlation = 8U, .operation = Operation::apply_settings, .binding = 1U, .apply_mode = ApplyMode::durable, .candidate = candidate.get()};
        auto applied = std::make_unique<StationRequest>();
        REQUIRE(copy_request(apply, *applied) == Status::ok);
        // The caller's buffers are overwritten and then freed.
        peer->assign(peer->size(), '#');
        text->assign(text->size(), '#');
        REQUIRE(candidate->own.assign("#####"));
        peer.reset();
        text.reset();
        candidate.reset();
        REQUIRE(applied->candidate.has_value());
        CHECK(applied->candidate->own.view() == "KG7HF");
        CHECK(applied->apply_mode == ApplyMode::durable);
    }
    CHECK(request->correlation == 7U);
    CHECK(request->binding == 1U);
    CHECK(request->peer.view() == "W1AW");
    CHECK(request->text.view() == "QSL AT 1800Z");
    CHECK(request->scope.command_scope == 4U);

    // A refused shape leaves the destination exactly as it was.
    const auto before = std::make_unique<StationRequest>(*request);
    const std::string long_peer(max_address_bytes + 1U, 'A');
    const Settings stray{};
    CHECK(copy_request({.correlation = 0U, .operation = Operation::unlink, .binding = 1U}, *request) == Status::invalid);
    // A request that names no binding cannot be tied to a station.
    CHECK(copy_request({.correlation = 9U, .operation = Operation::unlink}, *request) == Status::invalid);
    CHECK(copy_request({.correlation = 9U, .operation = Operation::hello, .binding = 1U}, *request) == Status::unsupported);
    CHECK(copy_request({.correlation = 9U, .operation = Operation::apply_settings, .binding = 1U}, *request) == Status::invalid);
    CHECK(copy_request({.correlation = 9U, .operation = Operation::scan, .binding = 1U, .candidate = &stray}, *request) == Status::invalid);
    CHECK(copy_request({.correlation = 9U, .operation = Operation::call, .binding = 1U, .peer = long_peer}, *request) == Status::limit);
    CHECK(*request == *before);
}

TEST_CASE("Stop and Disable TX are admitted while every ordinary place is taken", "[standalone-terminal][remote-ale-p1]")
{
    // The wire's three admission lists, checked against the function.
    CHECK(admission_class(Operation::stop_ale, false) == AdmissionClass::cleanup);
    CHECK(admission_class(Operation::set_transmit_enabled, false) == AdmissionClass::cleanup);
    CHECK(admission_class(Operation::set_transmit_enabled, true) == AdmissionClass::ordinary);
    for (const auto operation : {Operation::hello, Operation::heartbeat, Operation::get_snapshot, Operation::get_request_result, Operation::detach, Operation::get_time, Operation::read_settings,
                                 Operation::validate_settings, Operation::read_events})
    {
        CHECK(admission_class(operation, false) == AdmissionClass::control);
    }
    for (const auto operation : {Operation::set_utc, Operation::apply_settings, Operation::save_settings, Operation::set_receive_enabled, Operation::scan, Operation::sound, Operation::call,
                                 Operation::call_with_message, Operation::send_linked_message, Operation::unlink, Operation::resume_after_controller_loss})
    {
        CHECK(admission_class(operation, false) == AdmissionClass::ordinary);
    }

    ResultReservations ledger{};
    std::uint64_t correlation{};
    for (std::size_t index = 0U; index < max_ordinary_outstanding; ++index)
    {
        REQUIRE(ledger.reserve(++correlation, AdmissionClass::ordinary) == SubmitStatus::accepted);
    }
    CHECK(ledger.reserve(++correlation, AdmissionClass::ordinary) == SubmitStatus::busy);
    // Saturated ordinary traffic does not take the cleanup places.
    const auto stop = ++correlation;
    const auto disable = ++correlation;
    REQUIRE(ledger.reserve(stop, AdmissionClass::cleanup) == SubmitStatus::accepted);
    REQUIRE(ledger.reserve(disable, AdmissionClass::cleanup) == SubmitStatus::accepted);
    CHECK(ledger.reserve(++correlation, AdmissionClass::cleanup) == SubmitStatus::busy);
    for (std::size_t index = 0U; index < max_control_outstanding; ++index)
    {
        REQUIRE(ledger.reserve(++correlation, AdmissionClass::control) == SubmitStatus::accepted);
    }
    CHECK(ledger.reserve(++correlation, AdmissionClass::control) == SubmitStatus::busy);
    CHECK(ledger.reserve(0U, AdmissionClass::control) == SubmitStatus::invalid);
    CHECK(ledger.reserve(stop, AdmissionClass::cleanup) == SubmitStatus::invalid);

    // Every admitted command can publish all of its results at once, and
    // that total is the stated bound.
    for (std::uint64_t id = 1U; id <= correlation; ++id)
    {
        static_cast<void>(ledger.publish(id, Phase::accepted));
        static_cast<void>(ledger.publish(id, Phase::completed));
    }
    CHECK(ledger.waiting_results() == ResultReservations::max_live_results);
}

TEST_CASE("Each admitted command gets its reserved results once and then frees its place", "[standalone-terminal][remote-ale-p1]")
{
    ResultReservations ledger{};
    REQUIRE(ledger.reserve(1U, AdmissionClass::ordinary) == SubmitStatus::accepted);
    REQUIRE(ledger.reserve(2U, AdmissionClass::control) == SubmitStatus::accepted);

    // A read has one terminal result and no accepted result.
    CHECK_FALSE(ledger.publish(2U, Phase::accepted));
    REQUIRE(ledger.publish(2U, Phase::completed));
    CHECK_FALSE(ledger.publish(2U, Phase::completed));

    // A mutation has an accepted result, then exactly one terminal result.
    CHECK_FALSE(ledger.consume(1U, Phase::accepted));
    REQUIRE(ledger.publish(1U, Phase::accepted));
    CHECK_FALSE(ledger.publish(1U, Phase::accepted));
    REQUIRE(ledger.publish(1U, Phase::failed));
    CHECK_FALSE(ledger.publish(1U, Phase::completed));
    CHECK(ledger.waiting_results() == 3U);

    // The reader takes them in order; the place is held until the last one.
    CHECK_FALSE(ledger.consume(1U, Phase::failed));
    REQUIRE(ledger.consume(1U, Phase::accepted));
    CHECK(ledger.outstanding(AdmissionClass::ordinary) == 1U);
    REQUIRE(ledger.consume(1U, Phase::failed));
    CHECK(ledger.outstanding(AdmissionClass::ordinary) == 0U);
    CHECK_FALSE(ledger.consume(1U, Phase::failed));
    REQUIRE(ledger.consume(2U, Phase::completed));
    CHECK(ledger.waiting_results() == 0U);
    // A result nobody reserved is never published.
    CHECK_FALSE(ledger.publish(5U, Phase::completed));

    // A command rejected by the station has a terminal result alone.
    REQUIRE(ledger.reserve(3U, AdmissionClass::cleanup) == SubmitStatus::accepted);
    REQUIRE(ledger.publish(3U, Phase::rejected));
    REQUIRE(ledger.consume(3U, Phase::rejected));
    CHECK(ledger.outstanding(AdmissionClass::cleanup) == 0U);
}

// --- The radio an embedded modem drives (ALE1 1.1) ---------------------------------

[[nodiscard]] RadioModel catalog_model(std::uint16_t id, std::uint8_t protocol, std::initializer_list<std::uint32_t> bauds, std::uint8_t stop_bits, std::uint8_t ptt_methods,
                                       std::optional<std::uint8_t> civ_address, bool tuner, std::uint8_t audio_paths)
{
    RadioModel model{};
    model.model = id;
    model.protocol = protocol;
    for (const auto baud : bauds)
    {
        REQUIRE(model.bauds.push_back(baud));
    }
    model.stop_bits = stop_bits;
    model.ptt_methods = ptt_methods;
    model.civ_address = civ_address;
    model.tuner = tuner;
    model.audio_paths = audio_paths;
    return model;
}

using Refusals = std::vector<std::pair<std::uint16_t, Status>>;

[[nodiscard]] Refusals refusals(const RadioSetup& setup, std::span<const RadioModel> catalog)
{
    Refusals out;
    const auto errors = check_radio_setup(setup, catalog);
    for (const auto& error : errors.values())
    {
        out.emplace_back(error.field, error.status);
    }
    return out;
}

TEST_CASE("The two radio operations are commands by their own numbers, and no number near them is", "[standalone-terminal][remote-ale-p1][radio]")
{
    CHECK(is_station_command(Operation::read_radio));
    CHECK(is_station_command(Operation::apply_radio));
    for (const std::uint16_t near : {std::uint16_t{0x002AU}, std::uint16_t{0x0030U}, std::uint16_t{0x0031U}, std::uint16_t{0x003FU}, std::uint16_t{0x0042U}, std::uint16_t{0x0050U}})
    {
        INFO("operation " << near);
        CHECK_FALSE(is_station_command(static_cast<Operation>(near)));
    }
    // A read asks for nothing to change; an apply is a mutation like any other.
    CHECK(admission_class(Operation::read_radio, false) == AdmissionClass::control);
    CHECK(admission_class(Operation::apply_radio, false) == AdmissionClass::ordinary);

    auto request = std::make_unique<StationRequest>();
    const RadioSetup ft817{.model = 2U, .baud = 4800U, .stop_bits = 2U, .ptt = radio_ptt_cat, .civ_address = std::nullopt, .use_tuner = false, .audio_path = radio_audio_data_jack};
    {
        auto setup = std::make_unique<RadioSetup>(ft817);
        REQUIRE(copy_request({.correlation = 5U, .operation = Operation::apply_radio, .binding = 1U, .radio = setup.get()}, *request) == Status::ok);
        *setup = RadioSetup{};
    }
    REQUIRE(request->radio.has_value());
    CHECK(*request->radio == ft817); // The copy owns the setup once the caller's is gone.
    const auto before = std::make_unique<StationRequest>(*request);
    // An apply with no setup, and a setup on anything that is not an apply, are refused shapes.
    CHECK(copy_request({.correlation = 6U, .operation = Operation::apply_radio, .binding = 1U}, *request) == Status::invalid);
    CHECK(copy_request({.correlation = 6U, .operation = Operation::read_radio, .binding = 1U, .radio = &ft817}, *request) == Status::invalid);
    CHECK(copy_request({.correlation = 6U, .operation = Operation::scan, .binding = 1U, .radio = &ft817}, *request) == Status::invalid);
    CHECK(*request == *before);
    REQUIRE(copy_request({.correlation = 6U, .operation = Operation::read_radio, .binding = 1U}, *request) == Status::ok);
    CHECK_FALSE(request->radio.has_value());
}

TEST_CASE("A radio setup is judged by the modem's catalog, field by field, as the modem judges it", "[standalone-terminal][remote-ale-p1][radio]")
{
    // The catalog of the embedded modem's firmware: IC-9100, FT-817, radio simulator.
    const std::array catalog{catalog_model(1U, radio_protocol_icom_civ, {4800U, 9600U, 19200U}, radio_stop_bits_one, 0x01U, std::uint8_t{0x7CU}, true, 0x01U),
                             catalog_model(2U, radio_protocol_yaesu_cat, {4800U, 9600U, 38400U}, radio_stop_bits_one | radio_stop_bits_two, 0x01U, std::nullopt, false, 0x06U),
                             catalog_model(3U, radio_protocol_icom_civ, {19200U}, radio_stop_bits_one, 0x01U, std::uint8_t{0x7CU}, true, 0x01U)};

    // Automatic is model zero with every other field zero and no address.
    CHECK(refusals(RadioSetup{}, catalog).empty());
    CHECK(refusals(RadioSetup{}, {}).empty()); // It needs no catalog entry.
    CHECK(refusals(RadioSetup{.model = 0U, .baud = 19200U}, catalog) == Refusals{{field_radio_model, Status::invalid}});
    CHECK(refusals(RadioSetup{.model = 0U, .civ_address = std::uint8_t{0x7CU}}, catalog) == Refusals{{field_radio_model, Status::invalid}});
    // A model the catalog does not list is not this firmware's to drive.
    CHECK(refusals(RadioSetup{.model = 4U, .baud = 19200U, .stop_bits = 1U}, catalog) == Refusals{{field_radio_model, Status::unsupported}});

    // The IC-9100: CI-V with an address, one stop bit, its own USB audio, a tuner.
    const RadioSetup ic9100{.model = 1U, .baud = 19200U, .stop_bits = 1U, .ptt = radio_ptt_cat, .civ_address = std::uint8_t{0x7CU}, .use_tuner = true, .audio_path = radio_audio_own_usb};
    CHECK(refusals(ic9100, catalog).empty());
    auto bad = ic9100;
    bad.baud = 38400U; // The FT-817's speed, not this radio's.
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_baud, Status::invalid}});
    bad = ic9100;
    bad.stop_bits = 2U;
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_stop_bits, Status::invalid}});
    bad = ic9100;
    bad.ptt = 1U; // RTS keying: reserved, and no model offers it.
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_ptt, Status::unsupported}});
    bad = ic9100;
    bad.civ_address.reset();
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_civ_address, Status::invalid}});
    bad.civ_address = std::uint8_t{0xE0U}; // Past the last bus address.
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_civ_address, Status::invalid}});
    bad.civ_address = std::uint8_t{0U};
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_civ_address, Status::invalid}});
    bad = ic9100;
    bad.audio_path = radio_audio_data_jack;
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_audio_path, Status::unsupported}});
    bad.audio_path = 9U; // Not a bit of the set at all.
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_audio_path, Status::unsupported}});

    // The FT-817: Yaesu CAT with no address, either stop-bit count, the data or
    // the microphone jack, and no tuner.
    const RadioSetup ft817{.model = 2U, .baud = 4800U, .stop_bits = 2U, .ptt = radio_ptt_cat, .civ_address = std::nullopt, .use_tuner = false, .audio_path = radio_audio_data_jack};
    CHECK(refusals(ft817, catalog).empty());
    bad = ft817;
    bad.stop_bits = 1U;
    bad.baud = 38400U;
    bad.audio_path = radio_audio_mic_jack;
    CHECK(refusals(bad, catalog).empty());
    bad = ft817;
    bad.baud = 19200U; // The IC-9100's speed.
    bad.civ_address = std::uint8_t{0x7CU};
    bad.use_tuner = true;
    bad.audio_path = radio_audio_own_usb;
    CHECK(refusals(bad, catalog) ==
          Refusals{{field_radio_baud, Status::invalid}, {field_radio_civ_address, Status::invalid}, {field_radio_tuner, Status::unsupported}, {field_radio_audio_path, Status::unsupported}});
    bad = ft817;
    bad.baud = 0U;
    bad.stop_bits = 0U;
    CHECK(refusals(bad, catalog) == Refusals{{field_radio_baud, Status::invalid}, {field_radio_stop_bits, Status::invalid}});
}

} // namespace
} // namespace modem_test
