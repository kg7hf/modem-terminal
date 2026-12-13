/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "tests/shared/ale/ale_gate_capture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <span>
#include <string_view>
#include <thread>

namespace modem_test
{
using namespace ::modem_app;
using namespace std::chrono_literals;

[[nodiscard]] static bool processed(AleLiveInput& input, std::uint64_t count) noexcept
{
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (input.live_snapshot().processed_samples < count && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
    }
    return input.live_snapshot().processed_samples == count;
}

TEST_CASE("ALE live admission retains the confirmed tag only for samples from its own channel", "[ale-terminal][ale-p07]")
{
    GateClock clock;
    GateCapture device;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    constexpr std::array channels{AleScanChannel{{'A'}, 7'102'000U}, AleScanChannel{{'B'}, 14'109'000U}};
    REQUIRE(input.configure_channels(channels).is_ok());
    REQUIRE(service.apply_profile({"NORTH", AleSourceKind::live, "mock", "initial", 6'500'000U}).has_value());
    const auto started = service.start(1U);
    REQUIRE(started.has_value());

    const std::array<float, AleLiveInput::maximum_capture_samples> samples{};
    CHECK_FALSE(device.is_open());
    CHECK(input.live_snapshot().processed_samples == 0U);
    const auto first_tag = input.admit_channel(0U);
    REQUIRE(first_tag.has_value());
    REQUIRE(input.set_receive_level(35U).has_value());
    const auto old_epoch = device.capture_epoch;
    auto* old_sink = device.receiver;
    device.samples(samples);
    CHECK(processed(input, samples.size()));
    REQUIRE(input.suspend_samples().is_ok());
    CHECK_FALSE(device.is_open());
    old_sink->on_capture_samples(old_epoch, samples);
    CHECK(input.live_snapshot().processed_samples == samples.size());
    const auto second_tag = input.admit_channel(1U);
    REQUIRE(second_tag.has_value());
    CHECK(second_tag.value() != first_tag.value());
    CHECK(device.level == 35U);
    CHECK(device.capture_epoch != old_epoch);
    old_sink->on_capture_samples(old_epoch, samples);
    CHECK(input.live_snapshot().captured_samples == samples.size());
    device.samples(samples);
    CHECK(processed(input, 2U * samples.size()));
    device.gap(500U);
    device.samples(samples);
    REQUIRE(service.stop({started.value().session, 2U}).has_value());
    CHECK(input.live_snapshot().processed_samples == 3U * samples.size());
    CHECK(input.live_snapshot().captured_samples == 3U * samples.size());
    CHECK(input.live_snapshot().dropped_blocks == 0U);

    const auto pre_scan = service.poll_observation();
    REQUIRE(pre_scan.has_value());
    CHECK(pre_scan.value().capture_tag == 0U);
    CHECK_FALSE(pre_scan.value().confirmed_frequency_hz.has_value());
    const auto previous = service.poll_observation();
    REQUIRE(previous.has_value());
    CHECK(previous.value().capture_tag == first_tag.value());
    CHECK(previous.value().confirmed_frequency_hz == channels.at(0).frequency_hz);
    CHECK(std::string_view{previous.value().channel_identity.data()} == "A");
    const auto next = service.poll_observation();
    REQUIRE(next.has_value());
    CHECK(next.value().capture_tag == second_tag.value());
    CHECK(next.value().confirmed_frequency_hz == channels.at(1).frequency_hz);
    CHECK_FALSE(next.value().declared_frequency_hz.has_value());
    CHECK(std::string_view{next.value().channel_identity.data()} == "B");
    CHECK(next.value().position.sample_index == 2U * samples.size() + 500U);
    CHECK(service.poll_observation().error().code == StatusCode::unavailable);

    const auto restarted = service.start(1U);
    REQUIRE(restarted.has_value());
    CHECK(restarted.value().session != started.value().session);
    CHECK_FALSE(device.is_open()); // stale confirmed admission cannot survive Start
    CHECK_FALSE(input.activity().has_value());
    old_sink->on_capture_samples(old_epoch, samples);
    CHECK(input.live_snapshot().captured_samples == 0U);
    REQUIRE(service.stop({restarted.value().session, 2U}).has_value());
}

TEST_CASE("ALE cannot admit a reopened channel if its confirmed receive level cannot be restored", "[ale-terminal][ale-p07]")
{
    GateClock clock;
    GateCapture device;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    constexpr std::array channels{AleScanChannel{{'A'}, 7'102'000U}};
    REQUIRE(input.configure_channels(channels).is_ok());
    REQUIRE(service.apply_profile({"NORTH", AleSourceKind::live, "mock", "initial"}).has_value());
    const auto started = service.start(1U);
    REQUIRE(started.has_value());
    REQUIRE(input.admit_channel(0U).has_value());
    REQUIRE(input.set_receive_level(35U).has_value());
    REQUIRE(input.suspend_samples().is_ok());

    device.level_fails = true;
    CHECK(input.admit_channel(0U).error().code == StatusCode::io_error);
    CHECK_FALSE(input.activity().has_value());
    REQUIRE(service.stop({started.value().session, 2U}).has_value());
    CHECK(service.can_destroy());
}

} // namespace modem_test
