/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Icom Radio provider lifecycle, terminal role v10, driven directly over
// the fake endpoints: the two scripted failure scenarios and the simulated
// radio. These are the provider's own product fixtures; the loaded-DLL
// registry proof is central and owns its own assertions.
#include "fake_civ_link.hpp"
#include "fake_ft817_link.hpp"
#include "icom_radio_module.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <functional>
#include <thread>

namespace
{

using modem_app::terminal::ModuleStatus;
using modem_app::terminal::RadioAudioPath;
using modem_app::terminal::RadioCompletion;
using modem_app::terminal::RadioEndpoint;
using modem_app::terminal::RadioLinkState;
using modem_app::terminal::RadioModel;
using modem_app::terminal::RadioOperation;
using modem_app::terminal::RadioRequest;
using modem_app::terminal::RadioTicket;
using modem_modules::FakeCivScriptedLink;
using modem_modules::IcomRadioModule;
using modem_test::SimulatedFt817Link;

// The provider's worker runs on its own thread; every wait here is bounded
// far beyond the protocol's own reply timeouts.
constexpr auto settle_limit = std::chrono::seconds{5};

[[nodiscard]] RadioEndpoint endpoint_named(const char* name)
{
    RadioEndpoint endpoint{};
    for (std::size_t index = 0U; name[index] != '\0'; ++index)
    {
        endpoint.device[index] = name[index];
    }
    return endpoint;
}

[[nodiscard]] bool eventually(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + settle_limit;
    while (!condition())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

// Start, then wait for the worker to finish opening.
void start_and_settle(IcomRadioModule& module)
{
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().state != RadioLinkState::connecting; }));
}

// Submit one transaction and collect its terminal copy.
[[nodiscard]] RadioCompletion run(IcomRadioModule& module, RadioRequest request)
{
    const auto ticket = module.submit(request);
    REQUIRE(ticket);
    std::optional<RadioCompletion> completion{};
    REQUIRE(eventually(
        [&]
        {
            auto polled = module.poll_operation();
            REQUIRE(polled);
            completion = *polled;
            return completion.has_value();
        }));
    CHECK(completion->ticket == *ticket);
    CHECK(completion->operation == request.operation);
    CHECK_FALSE(module.snapshot().in_flight);
    return *completion;
}

// Drain until the worker has finished; returns the first settled result.
[[nodiscard]] ModuleStatus drain_settled(IcomRadioModule& module)
{
    ModuleStatus status = ModuleStatus::busy;
    REQUIRE(eventually(
        [&]
        {
            status = module.drain();
            return status != ModuleStatus::busy;
        }));
    return status;
}

TEST_CASE("ALE VFO parking and tuner policy follow confirmed receive and same-channel TX", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};
    auto endpoint = endpoint_named("fake-civ-radio");
    endpoint.use_tuner = true;
    REQUIRE(module.configure(endpoint) == ModuleStatus::ok);
    start_and_settle(module);
    CHECK(module.snapshot().capabilities.split_scan);
    CHECK_FALSE(link.split());
    CHECK(link.tuner_writes() == 0U);
    CHECK(link.last_tx_hz() == 0U);

    constexpr std::uint64_t park = 10'145'500U;
    constexpr std::uint64_t channel = 14'109'000U;
    link.recall_tuner_on_tune();
    REQUIRE(run(module, {RadioOperation::prepare_ale_scan, park}).status == ModuleStatus::ok);
    CHECK(link.split());
    CHECK(link.vfo_b_hz() == park);
    REQUIRE(run(module, {RadioOperation::tune_usb, channel}).status == ModuleStatus::ok);
    CHECK(link.frequency_hz() == channel);
    CHECK(link.vfo_b_hz() == park);
    CHECK_FALSE(link.tuner_inline());

    REQUIRE(run(module, {RadioOperation::key, channel}).status == ModuleStatus::ok);
    CHECK(link.transmitting());
    CHECK_FALSE(link.split());
    CHECK(link.tuner_inline());
    CHECK(link.last_tx_hz() == channel);
    REQUIRE(run(module, {RadioOperation::unkey, 0U}).status == ModuleStatus::ok);
    CHECK_FALSE(link.transmitting());
    CHECK(link.split());
    CHECK_FALSE(link.tuner_inline());
    CHECK(link.vfo_b_hz() == park);
    REQUIRE(run(module, {RadioOperation::end_ale_scan, 0U}).status == ModuleStatus::ok);
    CHECK_FALSE(link.split());
    CHECK_FALSE(link.tuner_inline());
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    CHECK(drain_settled(module) == ModuleStatus::ok);
}

TEST_CASE("Ambiguous VFO or failed simplex readback cannot key the radio", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};
    REQUIRE(module.configure(endpoint_named("fake-civ-radio")) == ModuleStatus::ok);
    start_and_settle(module);

    SECTION("B select acknowledges without actually switching VFO")
    {
        link.ignore_next_vfo_b_select();
        CHECK(run(module, {RadioOperation::prepare_ale_scan, 10'145'500U}).status == ModuleStatus::invalid);
    }
    SECTION("The current dial alone is insufficient when simplex is not confirmed")
    {
        constexpr std::uint64_t channel = 14'109'000U;
        REQUIRE(run(module, {RadioOperation::tune_usb, channel}).status == ModuleStatus::ok);
        link.set_front_panel_split(true);
        link.fail_next_split_readback();
        CHECK(run(module, {RadioOperation::key, channel}).status == ModuleStatus::failed);
    }
    CHECK(module.snapshot().state == RadioLinkState::unknown);
    CHECK_FALSE(module.snapshot().confirmed);
    CHECK_FALSE(link.transmitting());
    CHECK(link.last_tx_hz() == 0U);
    CHECK(run(module, {RadioOperation::end_ale_scan, 0U}).status == ModuleStatus::ok);
    CHECK(module.snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(link.split());
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    CHECK(drain_settled(module) == ModuleStatus::ok);
}

TEST_CASE("Radio requires tuner readback before TX readiness and scopes cancellation", "[standalone-terminal][standalone-st06b]")
{
    bool cancel{};
    bool restore_failure{};
    bool stop{};
    bool fail_tuner{};
    SECTION("Tuner readback and confirmed PTT precede the ready result") {}
    SECTION("Cancellation is scoped and idempotent") { cancel = true; }
    SECTION("A failed split restoration remains unknown") { cancel = true; restore_failure = true; }
    SECTION("Stop interrupts and retires a preparing key") { stop = true; }
    SECTION("Failed tuner confirmation blocks PTT") { fail_tuner = true; }

    FakeCivScriptedLink link{};
    IcomRadioModule module{link};
    auto endpoint = endpoint_named("fake-civ-radio");
    endpoint.use_tuner = true;
    REQUIRE(module.configure(endpoint) == ModuleStatus::ok);
    start_and_settle(module);
    constexpr std::uint64_t park = 10'145'500U;
    constexpr std::uint64_t channel = 14'109'000U;
    REQUIRE(run(module, {RadioOperation::prepare_ale_scan, park}).status == ModuleStatus::ok);
    REQUIRE(run(module, {RadioOperation::tune_usb, channel}).status == ModuleStatus::ok);

    if (fail_tuner)
    {
        link.fail_next_tuner_readback();
        CHECK(run(module, {RadioOperation::key, channel}).status == ModuleStatus::failed);
        CHECK(module.snapshot().state == RadioLinkState::unknown);
        CHECK_FALSE(link.transmitting());
        CHECK(link.last_tx_hz() == 0U);
    }
    else
    {
        link.hold_next_tuner_readback();
        const auto ticket = module.submit({RadioOperation::key, channel, 3000U});
        REQUIRE(ticket);
        REQUIRE(eventually([&] { return link.holding_tuner_readback(); }));
        CHECK(module.snapshot().state == RadioLinkState::preparing_transmit);
        CHECK_FALSE(link.transmitting());
        CHECK(link.last_tx_hz() == 0U);
        CHECK_FALSE(link.split());
        CHECK(link.tuner_inline());
        CHECK(module.snapshot().in_flight == ticket.value());
        const auto still_pending = module.poll_operation();
        REQUIRE(still_pending);
        CHECK_FALSE(still_pending->has_value());
        CHECK(module.submit({RadioOperation::key, channel}).error() == ModuleStatus::busy);

        if (cancel)
        {
            CHECK(module.cancel_key(RadioTicket{ticket->value + 1U}) == ModuleStatus::stale);
            if (restore_failure)
            {
                link.fail_next_split_readback();
            }
            REQUIRE(module.cancel_key(*ticket) == ModuleStatus::ok);
            CHECK(module.cancel_key(*ticket) == ModuleStatus::ok);
        }
        if (stop)
        {
            REQUIRE(module.request_stop() == ModuleStatus::ok);
        }
        link.release_tuner_readback();

        std::optional<RadioCompletion> completion;
        REQUIRE(eventually([&]
        {
            const auto polled = module.poll_operation();
            REQUIRE(polled);
            completion = *polled;
            return completion.has_value();
        }));
        CHECK(completion->ticket == *ticket);
        CHECK(completion->operation == RadioOperation::key);
        if (cancel || stop)
        {
            CHECK(completion->status == (restore_failure ? ModuleStatus::failed : ModuleStatus::unavailable));
            CHECK_FALSE(link.transmitting());
            CHECK(link.last_tx_hz() == 0U);
            CHECK_FALSE(link.tuner_inline());
            if (restore_failure)
            {
                CHECK(module.snapshot().state == RadioLinkState::unknown);
                CHECK_FALSE(module.submit({RadioOperation::tune_usb, channel}));
            }
            else if (!stop)
            {
                CHECK(module.snapshot().state == RadioLinkState::receive_confirmed);
                CHECK(link.split());
            }
        }
        else
        {
            CHECK(completion->status == ModuleStatus::ok);
            CHECK(module.snapshot().state == RadioLinkState::transmit_confirmed);
            CHECK(link.transmitting());
            CHECK(link.last_tx_hz() == channel);
            REQUIRE(run(module, {RadioOperation::unkey}).status == ModuleStatus::ok);
        }
    }
    if (!stop)
    {
        REQUIRE(run(module, {RadioOperation::end_ale_scan}).status == ModuleStatus::ok);
        REQUIRE(module.request_stop() == ModuleStatus::ok);
    }
    CHECK(drain_settled(module) == ModuleStatus::ok);
    CHECK_FALSE(link.split());
    CHECK_FALSE(link.transmitting());
    CHECK_FALSE(link.tuner_inline());
}

TEST_CASE("An insufficient Radio preparation budget refuses key before any command", "[standalone-terminal][standalone-st06b]")
{
    const bool use_tuner = GENERATE(false, true);
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};
    auto endpoint = endpoint_named("fake-civ-radio");
    endpoint.use_tuner = use_tuner;
    REQUIRE(module.configure(endpoint) == ModuleStatus::ok);
    start_and_settle(module);
    constexpr std::uint64_t channel = 14'109'000U;
    REQUIRE(run(module, {RadioOperation::tune_usb, channel}).status == ModuleStatus::ok);

    const auto tuner_writes = link.tuner_writes();
    const auto denied = module.submit({RadioOperation::key, channel, 99U});
    REQUIRE_FALSE(denied);
    CHECK(denied.error() == ModuleStatus::failed);
    CHECK(module.snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(module.snapshot().in_flight);
    CHECK_FALSE(link.transmitting());
    CHECK(link.last_tx_hz() == 0U);
    CHECK(link.tuner_writes() == tuner_writes);
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    CHECK(drain_settled(module) == ModuleStatus::ok);
}

TEST_CASE("configure validates the whole endpoint and stays inert", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};

    auto empty_name = endpoint_named("");
    CHECK(module.configure(empty_name) == ModuleStatus::invalid);

    auto bad_baud = endpoint_named("fake-civ");
    bad_baud.baud = 4800U;
    CHECK(module.configure(bad_baud) == ModuleStatus::invalid);

    auto unterminated = endpoint_named("fake-civ");
    unterminated.device.fill('a');
    CHECK(module.configure(unterminated) == ModuleStatus::invalid);

    auto dirty_tail = endpoint_named("fake-civ");
    dirty_tail.device[20U] = 'x'; // nonzero byte after the terminator
    CHECK(module.configure(dirty_tail) == ModuleStatus::invalid);

    // A valid endpoint is accepted without opening or transacting.
    REQUIRE(module.configure(endpoint_named("fake-civ")) == ModuleStatus::ok);
    CHECK_FALSE(link.is_open());
    CHECK(module.snapshot().state == RadioLinkState::disconnected);
    CHECK_FALSE(module.snapshot().confirmed.has_value());
    CHECK_FALSE(module.submit({RadioOperation::tune_usb, 14'109'000U}));
    CHECK(module.roles().radio == &module);
    CHECK(module.roles().audio == nullptr);
    CHECK(module.roles().ale_receive == nullptr);

    // Never started: Stop and Drain retire it with no I/O.
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    CHECK(module.drain() == ModuleStatus::ok);
    CHECK(link.close_attempts() == 0U);
}

[[nodiscard]] RadioEndpoint ft817_endpoint(RadioAudioPath path = RadioAudioPath::data_jack)
{
    auto endpoint = endpoint_named("fake-ft817");
    endpoint.model = RadioModel::yaesu_ft817;
    endpoint.baud = 4800U;
    endpoint.audio_path = path;
    return endpoint;
}

TEST_CASE("each radio takes only its own serial speeds, and the endpoint's model and audio path are checked", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};

    auto yaesu_fast = ft817_endpoint();
    yaesu_fast.baud = 19200U; // an Icom speed
    CHECK(module.configure(yaesu_fast) == ModuleStatus::invalid);
    auto icom_slow = endpoint_named("fake-civ");
    icom_slow.baud = 4800U; // a Yaesu speed
    CHECK(module.configure(icom_slow) == ModuleStatus::invalid);
    auto bad_path = ft817_endpoint();
    bad_path.audio_path = static_cast<RadioAudioPath>(9U);
    CHECK(module.configure(bad_path) == ModuleStatus::invalid);
    auto bad_model = ft817_endpoint();
    bad_model.model = static_cast<RadioModel>(9U);
    CHECK(module.configure(bad_model) == ModuleStatus::invalid);

    for (const auto baud : {4800U, 9600U, 38400U})
    {
        FakeCivScriptedLink fresh_link{};
        IcomRadioModule fresh{fresh_link};
        auto endpoint = ft817_endpoint();
        endpoint.baud = baud;
        CHECK(fresh.configure(endpoint) == ModuleStatus::ok);
    }
}

TEST_CASE("an FT-817 is tuned, keyed and released through the same provider", "[standalone-terminal][standalone-st06b]")
{
    SimulatedFt817Link link{};
    link.set_retune_delay_polls(3U);
    auto* module = new IcomRadioModule{link};
    REQUIRE(module->configure(ft817_endpoint()) == ModuleStatus::ok);
    // No VFO select, so a scan is simplex: the provider does not offer the parked scan.
    CHECK_FALSE(module->snapshot().capabilities.split_scan);
    start_and_settle(*module);
    REQUIRE(module->snapshot().state == RadioLinkState::receive_confirmed);

    REQUIRE(run(*module, {RadioOperation::tune_usb, 7'102'000U}).status == ModuleStatus::ok);
    CHECK(link.frequency_hz() == 7'102'000U);
    CHECK(link.mode() == 0x0AU); // DIG, for the DATA jack
    REQUIRE(run(*module, {RadioOperation::key, 7'102'000U}).status == ModuleStatus::ok);
    CHECK(link.transmitting());
    CHECK(module->snapshot().state == RadioLinkState::transmit_confirmed);
    REQUIRE(run(*module, {RadioOperation::unkey, 0U}).status == ModuleStatus::ok);
    CHECK_FALSE(link.transmitting());
    CHECK(module->snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(link.wrote(0xBCU)); // the radio's menus are never written

    REQUIRE(module->request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(*module) == ModuleStatus::ok);
    CHECK_FALSE(link.is_open());
    REQUIRE(module->Release() == ModuleStatus::ok);
}

TEST_CASE("an FT-817 on the microphone jack is tuned to USB", "[standalone-terminal][standalone-st06b]")
{
    SimulatedFt817Link link{};
    link.set_retune_delay_polls(3U);
    auto* module = new IcomRadioModule{link};
    REQUIRE(module->configure(ft817_endpoint(RadioAudioPath::microphone_jack)) == ModuleStatus::ok);
    start_and_settle(*module);
    REQUIRE(run(*module, {RadioOperation::tune_usb, 7'102'000U}).status == ModuleStatus::ok);
    CHECK(link.mode() == 0x01U);
    REQUIRE(module->request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(*module) == ModuleStatus::ok);
    REQUIRE(module->Release() == ModuleStatus::ok);
}

TEST_CASE("an FT-817 whose antenna menu selects REAR for the band is not keyed", "[standalone-terminal][standalone-st06b]")
{
    SimulatedFt817Link link{};
    link.set_retune_delay_polls(3U);
    link.set_eeprom(0x7AU, 0x33U); // HF bit set: REAR
    auto* module = new IcomRadioModule{link};
    REQUIRE(module->configure(ft817_endpoint()) == ModuleStatus::ok);
    start_and_settle(*module);
    REQUIRE(run(*module, {RadioOperation::tune_usb, 7'102'000U}).status == ModuleStatus::ok);
    CHECK(run(*module, {RadioOperation::key, 7'102'000U}).status != ModuleStatus::ok);
    CHECK_FALSE(link.transmitting());
    CHECK_FALSE(link.wrote(0x08U)); // PTT was never sent
    REQUIRE(module->request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(*module) == ModuleStatus::ok);
    REQUIRE(module->Release() == ModuleStatus::ok);
}

TEST_CASE("the agreed confirmed scenario: tune, lost confirmation, close retry", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    auto* module = new IcomRadioModule{link};

    REQUIRE(module->configure(endpoint_named("fake-civ")) == ModuleStatus::ok);
    CHECK(module->configure(endpoint_named("fake-civ")) == ModuleStatus::ok); // created phase re-configure

    // Start returns at once; the worker opens the endpoint and confirms
    // receive by read-back.
    REQUIRE(module->start() == ModuleStatus::ok);
    CHECK(module->start() == ModuleStatus::invalid);
    CHECK(module->configure(endpoint_named("fake-civ")) == ModuleStatus::invalid); // not created phase
    REQUIRE(eventually([&] { return module->snapshot().state != RadioLinkState::connecting; }));
    CHECK(module->snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(module->snapshot().confirmed.has_value()); // confirmation is observed, never implied

    // First tune confirms exactly.
    const auto first = run(*module, {RadioOperation::tune_usb, 14'109'000U});
    CHECK(first.status == ModuleStatus::ok);
    REQUIRE(first.confirmed);
    CHECK(first.confirmed->frequency_hz == 14'109'000U);
    REQUIRE(module->snapshot().confirmed.has_value());
    CHECK(module->snapshot().confirmed->frequency_hz == 14'109'000U);

    // Second tune is admitted (prior confirmation cleared before side
    // effects) but its final read-back mismatches: no confirmed channel.
    const auto second = run(*module, {RadioOperation::tune_usb, 7'102'000U});
    CHECK(second.status == ModuleStatus::failed);
    CHECK_FALSE(second.confirmed);
    CHECK(module->snapshot().state == RadioLinkState::unknown);
    CHECK(module->snapshot().fault == ModuleStatus::failed);
    CHECK_FALSE(module->snapshot().confirmed.has_value());

    // The uncertain state bars tuning and keying; only unkey is admitted.
    CHECK_FALSE(module->submit({RadioOperation::tune_usb, 14'109'000U}));
    CHECK_FALSE(module->submit({RadioOperation::key, 14'109'000U}));

    // Stop closes command admission.
    REQUIRE(module->request_stop() == ModuleStatus::ok);
    CHECK_FALSE(module->submit({RadioOperation::tune_usb, 14'109'000U}));
    CHECK_FALSE(module->submit({RadioOperation::unkey, 0U}));
    CHECK(module->Release() == ModuleStatus::busy); // no Release before drain

    // The forced RX recovery succeeds, the first checked close is rejected
    // and the live handle stays with this owner.
    REQUIRE(drain_settled(*module) == ModuleStatus::failed);
    CHECK(module->Release() == ModuleStatus::busy);

    // The retry issues the close alone: the fake rejects any serial write
    // after the first close attempt, so violated() proves the rule.
    REQUIRE(drain_settled(*module) == ModuleStatus::ok);
    // The failed drain already woke the retry worker. Read the count only
    // after the successful drain has joined it.
    CHECK(link.close_attempts() == 2U);
    CHECK(module->drain() == ModuleStatus::ok);
    CHECK_FALSE(link.is_open());
    CHECK_FALSE(link.violated());
    CHECK(link.scenario_complete());
    CHECK(module->snapshot().state == RadioLinkState::disconnected);

    REQUIRE(module->Release() == ModuleStatus::ok);
}

TEST_CASE("locally invalid requests leave the confirmation intact", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};
    REQUIRE(module.configure(endpoint_named("fake-civ")) == ModuleStatus::ok);
    start_and_settle(module);
    REQUIRE(run(module, {RadioOperation::tune_usb, 14'109'000U}).status == ModuleStatus::ok);

    // Out of the 1.8-54 MHz range, a key on another channel, an unkey with a
    // frequency: each refused before admission, nothing on the wire.
    for (const RadioRequest request : {RadioRequest{RadioOperation::tune_usb, 144'000'000U}, RadioRequest{RadioOperation::key, 7'102'000U},
                                       RadioRequest{RadioOperation::unkey, 14'109'000U}})
    {
        const auto rejected = module.submit(request);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error() == ModuleStatus::invalid);
    }
    REQUIRE(module.snapshot().confirmed.has_value());
    CHECK(module.snapshot().confirmed->frequency_hz == 14'109'000U);
    CHECK(module.snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(link.violated());
}

TEST_CASE("unkey is the checked receive recovery after a lost confirmation", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};
    REQUIRE(module.configure(endpoint_named("fake-civ")) == ModuleStatus::ok);
    start_and_settle(module);
    REQUIRE(run(module, {RadioOperation::tune_usb, 14'109'000U}).status == ModuleStatus::ok);
    REQUIRE(run(module, {RadioOperation::tune_usb, 7'102'000U}).status == ModuleStatus::failed);
    CHECK(module.snapshot().state == RadioLinkState::unknown);

    // The recovery asks the radio: unconditional TX OFF plus RX read-back.
    const auto recovered = run(module, {RadioOperation::unkey, 0U});
    CHECK(recovered.status == ModuleStatus::ok);
    CHECK(module.snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(module.snapshot().confirmed.has_value()); // recovery never re-confirms a tune
    CHECK(link.scenario_complete());

    // With RX already confirmed, the cleanup's owned unkey returns without
    // I/O and the close retry still works close-only.
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(module) == ModuleStatus::failed); // first checked close rejected
    REQUIRE(drain_settled(module) == ModuleStatus::ok);
    CHECK_FALSE(link.violated());
}

TEST_CASE("a partial raw open rolls back without serial writes", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    auto* module = new IcomRadioModule{link};
    REQUIRE(module->configure(endpoint_named("fake-civ-partial")) == ModuleStatus::ok);

    // Open allocates the raw handle and fails before any usable protocol
    // operation. The worker only latches the failure: the checked cleanup is
    // the single close authority, so no close happens yet.
    start_and_settle(*module);
    CHECK(module->snapshot().state == RadioLinkState::disconnected);
    CHECK(module->snapshot().fault != ModuleStatus::ok);
    CHECK_FALSE(link.is_open()); // never protocol-ready
    CHECK(link.close_attempts() == 0U);
    CHECK(module->start() == ModuleStatus::invalid);
    CHECK_FALSE(module->submit({RadioOperation::unkey, 0U}));

    REQUIRE(module->request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(*module) == ModuleStatus::failed); // first checked close rejected, raw handle retained
    CHECK(module->Release() == ModuleStatus::busy);
    REQUIRE(drain_settled(*module) == ModuleStatus::ok); // close alone; the retry succeeds
    CHECK(link.close_attempts() == 2U);
    CHECK_FALSE(link.violated()); // not one serial write happened
    CHECK(module->snapshot().state == RadioLinkState::disconnected);
    REQUIRE(module->Release() == ModuleStatus::ok);
}

TEST_CASE("a key is confirmed by the radio and ends the moment its unkey is admitted", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    auto* module = new IcomRadioModule{link};
    REQUIRE(module->configure(endpoint_named("fake-civ-radio")) == ModuleStatus::ok);
    start_and_settle(*module);
    REQUIRE(module->snapshot().state == RadioLinkState::receive_confirmed);

    // Keying needs a confirmed channel first.
    CHECK_FALSE(module->submit({RadioOperation::key, 10'145'500U}));
    REQUIRE(run(*module, {RadioOperation::tune_usb, 10'145'500U}).status == ModuleStatus::ok);
    CHECK(link.frequency_hz() == 10'145'500U);
    CHECK(link.tuner_writes() == 0U);

    const auto ticket = module->submit({RadioOperation::key, 10'145'500U});
    REQUIRE(ticket);
    // One transaction at a time, and its copy must be collected first.
    CHECK(module->submit({RadioOperation::unkey, 0U}).error() == ModuleStatus::busy);
    std::optional<RadioCompletion> keyed{};
    REQUIRE(eventually(
        [&]
        {
            keyed = *module->poll_operation();
            return keyed.has_value();
        }));
    CHECK(keyed->ticket == *ticket);
    CHECK(keyed->status == ModuleStatus::ok);
    CHECK(module->snapshot().state == RadioLinkState::transmit_confirmed);
    CHECK(link.transmitting());
    CHECK_FALSE(module->poll_operation()->has_value()); // the copy is returned once

    // A keyed transmitter is never retuned.
    CHECK_FALSE(module->submit({RadioOperation::tune_usb, 14'109'000U}));

    // The admitted unkey ends the transmit claim before the radio answers.
    REQUIRE(module->submit({RadioOperation::unkey, 0U}));
    CHECK(module->snapshot().state != RadioLinkState::transmit_confirmed);
    REQUIRE(eventually([&] { return module->poll_operation()->has_value(); }));
    CHECK(module->snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(link.transmitting());
    REQUIRE(module->snapshot().confirmed);
    CHECK(module->snapshot().confirmed->frequency_hz == 10'145'500U);

    // Any eligible channel tunes on the simulated radio.
    REQUIRE(run(*module, {RadioOperation::tune_usb, 18'106'000U}).status == ModuleStatus::ok);

    REQUIRE(module->request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(*module) == ModuleStatus::ok);
    CHECK_FALSE(link.is_open());
    CHECK_FALSE(link.violated());
    REQUIRE(module->Release() == ModuleStatus::ok);
}

TEST_CASE("a key on a channel the radio has left is refused without transmitting", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    IcomRadioModule module{link};
    REQUIRE(module.configure(endpoint_named("fake-civ-radio")) == ModuleStatus::ok);
    start_and_settle(module);
    REQUIRE(run(module, {RadioOperation::tune_usb, 14'109'000U}).status == ModuleStatus::ok);

    // Between the tune and the call the operator turns the dial.
    link.set_front_panel_frequency(14'110'000U);
    const auto refused = run(module, {RadioOperation::key, 14'109'000U});
    CHECK(refused.status == ModuleStatus::invalid);
    CHECK_FALSE(link.transmitting());
    CHECK(module.snapshot().state == RadioLinkState::receive_confirmed);
    CHECK_FALSE(module.snapshot().confirmed);
    // No confirmed channel: no key until the station tunes again.
    CHECK_FALSE(module.submit({RadioOperation::key, 14'109'000U}));
    REQUIRE(run(module, {RadioOperation::tune_usb, 14'109'000U}).status == ModuleStatus::ok);
    REQUIRE(run(module, {RadioOperation::key, 14'109'000U}).status == ModuleStatus::ok);
    CHECK(link.transmitting());
    REQUIRE(run(module, {RadioOperation::unkey, 0U}).status == ModuleStatus::ok);
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(module) == ModuleStatus::ok);
}

TEST_CASE("Stop on a keyed radio drops the transmit claim and unkeys before the close", "[standalone-terminal][standalone-st06b]")
{
    FakeCivScriptedLink link{};
    auto* module = new IcomRadioModule{link};
    REQUIRE(module->configure(endpoint_named("fake-civ-radio")) == ModuleStatus::ok);
    start_and_settle(*module);
    REQUIRE(run(*module, {RadioOperation::tune_usb, 7'102'000U}).status == ModuleStatus::ok);
    REQUIRE(run(*module, {RadioOperation::key, 7'102'000U}).status == ModuleStatus::ok);
    REQUIRE(link.transmitting());

    REQUIRE(module->request_stop() == ModuleStatus::ok);
    CHECK(module->snapshot().state != RadioLinkState::transmit_confirmed);
    REQUIRE(drain_settled(*module) == ModuleStatus::ok);
    CHECK_FALSE(link.transmitting());
    CHECK_FALSE(link.is_open());
    CHECK_FALSE(link.violated());
    REQUIRE(module->Release() == ModuleStatus::ok);
}

} // namespace
