/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "radio_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

// The scripted provider's agreed endpoints: "fake-civ" answers a fixed
// scenario and rejects its first close; "fake-civ-partial" fails its open and
// its first close; "fake-civ-radio" is a simulated radio that answers any
// eligible command and closes the first time. 14.109 MHz confirms on
// "fake-civ"; 7.102 MHz loses the read-back the way a dropped reply does.
constexpr std::uint64_t confirmed_hz = 14'109'000U;
constexpr std::uint64_t lost_hz = 7'102'000U;
constexpr std::uint32_t civ_baud = 19200U;
// The provider's worker runs on its own thread; each wait is bounded far
// beyond the protocol's reply timeouts.
constexpr auto settle_limit = std::chrono::seconds{5};

[[nodiscard]] std::filesystem::path fake_provider()
{
    return std::filesystem::current_path() / TERMINAL_ICOM_RADIO_FAKE_MODULE;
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

void connect_settled(RadioSession& session)
{
    REQUIRE(session.connect() == ModuleStatus::ok);
    REQUIRE(eventually(
        [&]
        {
            session.step();
            return session.state().phase != RadioSessionPhase::connecting;
        }));
}

// The operator worker's loop for one transaction: submit, then poll on each
// turn until the terminal copy arrives.
[[nodiscard]] RadioCompletion run(RadioSession& session, RadioRequest request)
{
    const auto ticket = session.submit(request);
    REQUIRE(ticket);
    std::optional<RadioCompletion> completion{};
    REQUIRE(eventually(
        [&]
        {
            const auto polled = session.poll();
            REQUIRE(polled);
            completion = *polled;
            return completion.has_value();
        }));
    CHECK(completion->ticket == *ticket);
    return *completion;
}

// Disconnect on each worker turn until the provider has settled.
[[nodiscard]] ModuleStatus disconnect_settled(RadioSession& session)
{
    ModuleStatus status = ModuleStatus::busy;
    REQUIRE(eventually(
        [&]
        {
            status = session.disconnect();
            return status != ModuleStatus::busy;
        }));
    return status;
}

TEST_CASE("A package without a radio provider offers no radio", "[standalone-terminal][standalone-st06][standalone-st06d]")
{
    ModuleRegistry registry;
    RadioSession session{registry, {}};
    CHECK(session.state().phase == RadioSessionPhase::no_provider);
    CHECK(session.set_endpoint("COM4", civ_baud) == ModuleStatus::unavailable);
    CHECK(session.connect() == ModuleStatus::unavailable);
    CHECK_FALSE(session.submit({RadioOperation::tune_usb, confirmed_hz}));
    CHECK(session.disconnect() == ModuleStatus::ok);
}

TEST_CASE("One owner connects, tunes with read-back and keeps an unproven radio until it closes", "[standalone-terminal][standalone-st06][standalone-st06d]")
{
    ModuleRegistry registry;
    RadioSession session{registry, fake_provider()};
    RadioSession other{registry, fake_provider()};
    CHECK(session.state().phase == RadioSessionPhase::disconnected);

    // Connect needs an endpoint, and the name must fit the provider's field.
    CHECK(session.connect() == ModuleStatus::invalid);
    CHECK(session.set_endpoint(std::string(32U, 'x'), civ_baud) == ModuleStatus::invalid);
    REQUIRE(session.set_endpoint("fake-civ", civ_baud) == ModuleStatus::ok);
    CHECK_FALSE(session.submit({RadioOperation::tune_usb, confirmed_hz}));

    connect_settled(session);
    CHECK(session.state().phase == RadioSessionPhase::receive_confirmed);
    CHECK(session.connect() == ModuleStatus::ok);
    CHECK(session.set_endpoint("fake-civ", civ_baud) == ModuleStatus::busy);

    // The claim is sole: a second owner cannot take the radio meanwhile.
    REQUIRE(other.set_endpoint("fake-civ", civ_baud) == ModuleStatus::ok);
    CHECK(other.connect() == ModuleStatus::busy);
    CHECK_FALSE(other.holds_link());

    const auto tuned = run(session, {RadioOperation::tune_usb, confirmed_hz});
    CHECK(tuned.status == ModuleStatus::ok);
    CHECK(session.state().requested_hz == confirmed_hz);
    CHECK(session.state().confirmed_hz == confirmed_hz);
    CHECK_FALSE(session.state().in_flight);

    // Out of the provider's tuning range: refused before any serial traffic,
    // and the confirmed frequency stands.
    CHECK_FALSE(session.submit({RadioOperation::tune_usb, 60'000'000U}));
    session.step();
    CHECK(session.state().confirmed_hz == confirmed_hz);
    CHECK(session.state().phase == RadioSessionPhase::receive_confirmed);

    // The final read-back disagrees: the radio state is unproven.
    CHECK(run(session, {RadioOperation::tune_usb, lost_hz}).status == ModuleStatus::failed);
    CHECK(session.state().phase == RadioSessionPhase::unknown);
    CHECK(session.state().requested_hz == lost_hz);
    CHECK_FALSE(session.state().confirmed_hz);
    CHECK(session.state().fault == ModuleStatus::failed);
    const std::string tune_error{session.state().diagnostic.text.data()};
    REQUIRE_FALSE(tune_error.empty());
    session.step();
    CHECK(std::string{session.state().diagnostic.text.data()} == tune_error);
    CHECK_FALSE(session.submit({RadioOperation::tune_usb, confirmed_hz}));

    SECTION("A successful receive recovery supersedes the failed tune's diagnostic")
    {
        REQUIRE(run(session, {RadioOperation::unkey, 0U}).status == ModuleStatus::ok);
        CHECK(session.state().phase == RadioSessionPhase::receive_confirmed);
        CHECK(session.state().fault == ModuleStatus::ok);
        CHECK(session.state().diagnostic.text.front() == '\0');
    }
    SECTION("Disconnect itself recovers the unproven radio")
    {
        REQUIRE(session.state().phase == RadioSessionPhase::unknown);
        CHECK(std::string{session.state().diagnostic.text.data()} == tune_error);
    }

    // Disconnect forces receive if still unproven, then attempts the close
    // the provider first rejects. Until the retry, nothing else gets the radio.
    CHECK(disconnect_settled(session) != ModuleStatus::ok);
    CHECK(session.state().phase == RadioSessionPhase::cleanup_pending);
    CHECK(session.holds_link());
    CHECK(session.connect() == ModuleStatus::busy);
    CHECK_FALSE(session.submit({RadioOperation::unkey, 0U}));
    CHECK(other.connect() == ModuleStatus::busy);
    REQUIRE(disconnect_settled(session) == ModuleStatus::ok);
    CHECK(session.state().phase == RadioSessionPhase::disconnected);
    CHECK(session.disconnect() == ModuleStatus::ok);

    // The claim is free again.
    connect_settled(other);
    CHECK(other.state().phase == RadioSessionPhase::receive_confirmed);
    CHECK(disconnect_settled(other) != ModuleStatus::ok);
    REQUIRE(disconnect_settled(other) == ModuleStatus::ok);
}

TEST_CASE("A port that fails to open stays held until its close succeeds", "[standalone-terminal][standalone-st06][standalone-st06d]")
{
    ModuleRegistry registry;
    RadioSession session{registry, fake_provider()};
    RadioSession other{registry, fake_provider()};
    REQUIRE(session.set_endpoint("fake-civ-partial", civ_baud) == ModuleStatus::ok);
    REQUIRE(other.set_endpoint("fake-civ-radio", civ_baud) == ModuleStatus::ok);

    // The open is admitted, then fails on the provider's worker.
    connect_settled(session);
    CHECK(session.state().phase == RadioSessionPhase::disconnected);
    CHECK(session.state().fault != ModuleStatus::ok);
    const std::string open_error{session.state().diagnostic.text.data()};
    REQUIRE_FALSE(open_error.empty());
    session.step();
    CHECK(std::string{session.state().diagnostic.text.data()} == open_error);
    CHECK(session.holds_link());
    CHECK_FALSE(session.submit({RadioOperation::unkey, 0U}));
    CHECK(other.connect() == ModuleStatus::busy);

    CHECK(disconnect_settled(session) != ModuleStatus::ok);
    CHECK(session.state().phase == RadioSessionPhase::cleanup_pending);
    const std::string cleanup_error{session.state().diagnostic.text.data()};
    REQUIRE_FALSE(cleanup_error.empty());
    CHECK(session.connect() == ModuleStatus::busy);
    session.step();
    CHECK(std::string{session.state().diagnostic.text.data()} == cleanup_error);
    REQUIRE(disconnect_settled(session) == ModuleStatus::ok);
    CHECK_FALSE(session.holds_link());

    // Reconnect the SAME owner: its previous open/close failure must not
    // remain a current fault after this radio proves receive.
    REQUIRE(session.set_endpoint("fake-civ-radio", civ_baud) == ModuleStatus::ok);
    connect_settled(session);
    CHECK(session.state().phase == RadioSessionPhase::receive_confirmed);
    CHECK(session.state().fault == ModuleStatus::ok);
    CHECK(session.state().diagnostic.text.front() == '\0');
    CHECK(other.connect() == ModuleStatus::busy);
    REQUIRE(disconnect_settled(session) == ModuleStatus::ok);
    connect_settled(other);
    CHECK(other.state().phase == RadioSessionPhase::receive_confirmed);
    REQUIRE(disconnect_settled(other) == ModuleStatus::ok);
}

TEST_CASE("The station keys only a confirmed channel and the unkey ends transmit at once", "[standalone-terminal][standalone-st06][standalone-st06d]")
{
    constexpr std::uint64_t channel_hz = 10'145'500U;
    ModuleRegistry registry;
    RadioSession session{registry, fake_provider()};
    REQUIRE(session.set_endpoint("fake-civ-radio", civ_baud) == ModuleStatus::ok);
    connect_settled(session);
    REQUIRE(session.state().phase == RadioSessionPhase::receive_confirmed);

    CHECK_FALSE(session.submit({RadioOperation::key, channel_hz}));
    REQUIRE(run(session, {RadioOperation::tune_usb, channel_hz}).status == ModuleStatus::ok);
    REQUIRE(session.state().confirmed_hz == channel_hz);

    const auto keyed = run(session, {RadioOperation::key, channel_hz});
    CHECK(keyed.status == ModuleStatus::ok);
    CHECK(session.state().phase == RadioSessionPhase::transmit_confirmed);
    CHECK_FALSE(session.submit({RadioOperation::tune_usb, 14'109'000U}));

    // The admitted unkey: no playback gate may still see transmit.
    REQUIRE(session.submit({RadioOperation::unkey, 0U}));
    CHECK(session.state().phase != RadioSessionPhase::transmit_confirmed);
    REQUIRE(eventually(
        [&]
        {
            const auto polled = session.poll();
            REQUIRE(polled);
            return polled->has_value();
        }));
    CHECK(session.state().phase == RadioSessionPhase::receive_confirmed);
    CHECK(session.state().confirmed_hz == channel_hz);

    // Disconnect while keyed: the cleanup unkeys before the port closes.
    REQUIRE(run(session, {RadioOperation::key, channel_hz}).status == ModuleStatus::ok);
    REQUIRE(disconnect_settled(session) == ModuleStatus::ok);
    CHECK(session.state().phase == RadioSessionPhase::disconnected);
    CHECK_FALSE(session.state().confirmed_hz);
}

} // namespace
} // namespace modem_test
