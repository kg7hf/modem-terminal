/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "module_registry.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string_view>
#include <thread>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

// The provider's serial worker runs on its own thread; each wait is bounded
// far beyond the protocol's reply timeouts.
constexpr auto settle_limit = std::chrono::seconds{5};

[[nodiscard]] RadioEndpoint fake_endpoint(std::string_view name)
{
    RadioEndpoint endpoint{};
    REQUIRE(name.size() < endpoint.device.size());
    std::ranges::copy(name, endpoint.device.begin());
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

[[nodiscard]] RadioLinkState settled_state(ModuleRegistry& registry, ModuleId module, SessionStamp session)
{
    RadioLinkState state{RadioLinkState::connecting};
    REQUIRE(eventually(
        [&]
        {
            const auto snapshot = registry.radio_snapshot(module, session);
            REQUIRE(snapshot);
            state = snapshot->state;
            return state != RadioLinkState::connecting;
        }));
    return state;
}

[[nodiscard]] RadioCompletion run(ModuleRegistry& registry, ModuleId module, SessionStamp session, RadioRequest request)
{
    const auto ticket = registry.submit_radio(module, session, request);
    REQUIRE(ticket);
    std::optional<RadioCompletion> completion{};
    REQUIRE(eventually(
        [&]
        {
            const auto polled = registry.poll_radio_operation(module, session);
            REQUIRE(polled);
            completion = *polled;
            return completion.has_value();
        }));
    CHECK(completion->ticket == *ticket);
    return *completion;
}

// Close until the provider's worker has settled; the first settled result.
[[nodiscard]] ModuleStatus close_settled(ModuleRegistry& registry, ModuleId module)
{
    ModuleStatus status = ModuleStatus::busy;
    REQUIRE(eventually(
        [&]
        {
            status = registry.close(module);
            return status != ModuleStatus::busy;
        }));
    return status;
}

TEST_CASE("loaded radio preserves the sole claim through a failed cleanup", "[standalone-terminal][standalone-st06][standalone-st06b]")
{
    const auto fixture = std::filesystem::current_path() / TERMINAL_ICOM_RADIO_FAKE_MODULE;
    const auto endpoint = fake_endpoint("fake-civ");
    constexpr SessionStamp first_session{1U, 1U};
    constexpr SessionStamp second_session{2U, 1U};
    constexpr std::uint64_t confirmed_hz = 14'109'000U;
    constexpr std::uint64_t lost_hz = 7'102'000U;

    ModuleRegistry registry;
    const auto generic = registry.load(fixture);
    REQUIRE(generic);
    CHECK(registry.create(*generic, first_session, ModuleRole::radio, Resources::audio) == ModuleStatus::invalid);
    CHECK(registry.create(*generic, first_session) == ModuleStatus::unsupported);
    CHECK(registry.start(*generic) == ModuleStatus::busy);
    REQUIRE(registry.close(*generic) == ModuleStatus::ok);

    const auto first = registry.load(fixture);
    const auto second = registry.load(fixture);
    REQUIRE(first);
    REQUIRE(second);
    REQUIRE(registry.create(*first, first_session, ModuleRole::radio) == ModuleStatus::ok);
    CHECK(registry.create(*second, second_session, ModuleRole::radio) == ModuleStatus::busy);
    CHECK(registry.start(*first) == ModuleStatus::unavailable);
    CHECK(registry.configure_radio(*first, second_session, endpoint) == ModuleStatus::stale);
    REQUIRE(registry.configure_radio(*first, first_session, endpoint) == ModuleStatus::ok);
    REQUIRE(registry.start(*first) == ModuleStatus::ok);
    REQUIRE(settled_state(registry, *first, first_session) == RadioLinkState::receive_confirmed);

    const auto tuned = run(registry, *first, first_session, {RadioOperation::tune_usb, confirmed_hz});
    CHECK(tuned.status == ModuleStatus::ok);
    REQUIRE(tuned.confirmed);
    CHECK(tuned.confirmed->frequency_hz == confirmed_hz);
    auto snapshot = registry.radio_snapshot(*first, first_session);
    REQUIRE(snapshot);
    CHECK(snapshot->state == RadioLinkState::receive_confirmed);
    REQUIRE(snapshot->confirmed);
    CHECK(snapshot->confirmed->frequency_hz == confirmed_hz);

    CHECK(run(registry, *first, first_session, {RadioOperation::tune_usb, lost_hz}).status == ModuleStatus::failed);
    snapshot = registry.radio_snapshot(*first, first_session);
    REQUIRE(snapshot);
    CHECK(snapshot->state == RadioLinkState::unknown);
    CHECK_FALSE(snapshot->confirmed);
    CHECK_FALSE(registry.submit_radio(*first, first_session, {RadioOperation::tune_usb, confirmed_hz}));

    CHECK(close_settled(registry, *first) != ModuleStatus::ok);
    CHECK(registry.create(*second, second_session, ModuleRole::radio) == ModuleStatus::busy);
    const auto stopping = registry.radio_snapshot(*first, first_session);
    REQUIRE_FALSE(stopping);
    CHECK(stopping.error() == ModuleStatus::unavailable);

    REQUIRE(close_settled(registry, *first) == ModuleStatus::ok);
    const auto retired = registry.radio_snapshot(*first, first_session);
    REQUIRE_FALSE(retired);
    CHECK(retired.error() == ModuleStatus::stale);
    REQUIRE(registry.create(*second, second_session, ModuleRole::radio) == ModuleStatus::ok);
    REQUIRE(registry.close(*second) == ModuleStatus::ok);
}

TEST_CASE("failed radio open retains raw link until checked close", "[standalone-terminal][standalone-st06][standalone-st06b]")
{
    const auto fixture = std::filesystem::current_path() / TERMINAL_ICOM_RADIO_FAKE_MODULE;
    constexpr SessionStamp first_session{1U, 1U};
    constexpr SessionStamp second_session{2U, 1U};

    ModuleRegistry registry;
    const auto first = registry.load(fixture);
    const auto second = registry.load(fixture);
    REQUIRE(first);
    REQUIRE(second);
    REQUIRE(registry.create(*first, first_session, ModuleRole::radio) == ModuleStatus::ok);
    REQUIRE(registry.configure_radio(*first, first_session, fake_endpoint("fake-civ-partial")) == ModuleStatus::ok);
    // Start admits the open; the worker reports its failure in the snapshot.
    REQUIRE(registry.start(*first) == ModuleStatus::ok);
    CHECK(settled_state(registry, *first, first_session) == RadioLinkState::disconnected);
    const auto failed = registry.radio_snapshot(*first, first_session);
    REQUIRE(failed);
    CHECK(failed->fault != ModuleStatus::ok);
    CHECK(registry.create(*second, second_session, ModuleRole::radio) == ModuleStatus::busy);

    // The fixture fails the first raw close and refuses protocol writes on
    // its unconfigured handle. Only the same owner's close can retire it.
    CHECK(close_settled(registry, *first) != ModuleStatus::ok);
    CHECK(registry.create(*second, second_session, ModuleRole::radio) == ModuleStatus::busy);
    REQUIRE(close_settled(registry, *first) == ModuleStatus::ok);
    REQUIRE(registry.create(*second, second_session, ModuleRole::radio) == ModuleStatus::ok);
    REQUIRE(registry.close(*second) == ModuleStatus::ok);
}

TEST_CASE("loaded simulated radio keys and unkeys with read-back", "[standalone-terminal][standalone-st06][standalone-st06b]")
{
    const auto fixture = std::filesystem::current_path() / TERMINAL_ICOM_RADIO_FAKE_MODULE;
    constexpr SessionStamp session{1U, 1U};
    constexpr std::uint64_t channel_hz = 18'106'000U;

    ModuleRegistry registry;
    const auto radio = registry.load(fixture);
    REQUIRE(radio);
    REQUIRE(registry.create(*radio, session, ModuleRole::radio) == ModuleStatus::ok);
    REQUIRE(registry.configure_radio(*radio, session, fake_endpoint("fake-civ-radio")) == ModuleStatus::ok);
    REQUIRE(registry.start(*radio) == ModuleStatus::ok);
    REQUIRE(settled_state(registry, *radio, session) == RadioLinkState::receive_confirmed);

    REQUIRE(run(registry, *radio, session, {RadioOperation::tune_usb, channel_hz}).status == ModuleStatus::ok);
    REQUIRE(run(registry, *radio, session, {RadioOperation::key, channel_hz}).status == ModuleStatus::ok);
    auto snapshot = registry.radio_snapshot(*radio, session);
    REQUIRE(snapshot);
    CHECK(snapshot->state == RadioLinkState::transmit_confirmed);
    REQUIRE(run(registry, *radio, session, {RadioOperation::unkey, 0U}).status == ModuleStatus::ok);
    snapshot = registry.radio_snapshot(*radio, session);
    REQUIRE(snapshot);
    CHECK(snapshot->state == RadioLinkState::receive_confirmed);
    REQUIRE(snapshot->confirmed);
    CHECK(snapshot->confirmed->frequency_hz == channel_hz);

    // The simulated radio's port closes the first time.
    REQUIRE(close_settled(registry, *radio) == ModuleStatus::ok);
}

} // namespace
} // namespace modem_test
