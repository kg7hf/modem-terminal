/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/scan_coordinator.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace modem_test
{
using namespace ::modem_app;
using namespace std::chrono_literals;

class ScanClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {current, {}}; }

    std::chrono::steady_clock::time_point current{};
};

class FakeScanCapture final : public AleScanCapture
{
public:
    [[nodiscard]] Status configure_channels(std::span<const AleScanChannel> channels) noexcept override
    {
        configured = channels.size();
        return Status::success();
    }
    [[nodiscard]] Status suspend_samples() noexcept override
    {
        admission_open = false;
        ++suspends;
        return suspend_status;
    }
    [[nodiscard]] Result<std::uint64_t> admit_channel(std::size_t channel) noexcept override
    {
        if (channel >= configured)
        {
            return Status{StatusCode::invalid_argument, "Fake capture channel outside its plan"};
        }
        admission_open = true;
        active_channel = channel;
        ++admits;
        return admits;
    }
    [[nodiscard]] std::optional<AleScanActivity> activity() const noexcept override { return verdict; }
    [[nodiscard]] Status capture_health() noexcept override { return health; }

    std::optional<AleScanActivity> verdict{};
    std::size_t configured{};
    std::size_t active_channel{};
    std::size_t suspends{};
    std::uint64_t admits{};
    bool admission_open{};
    Status suspend_status{};
    Status health{};
};

class FakeScanRadio final : public AleScanRadio
{
public:
    FakeScanRadio(ScanClock& clock, const FakeScanCapture& capture) noexcept : clock{clock}, capture{capture} {}

    [[nodiscard]] bool available() const noexcept override { return online; }
    [[nodiscard]] Result<AleConfirmedTune> tune_usb(std::uint64_t hertz) noexcept override
    {
        CHECK_FALSE(capture.admission_open);
        ++tunes;
        clock.current += transaction_duration;
        if (!error.is_ok())
        {
            return error;
        }
        return AleConfirmedTune{hertz + mismatch_hz, usb};
    }

    ScanClock& clock;
    const FakeScanCapture& capture;
    std::chrono::milliseconds transaction_duration{20};
    Status error{};
    std::uint64_t mismatch_hz{};
    std::size_t tunes{};
    bool online{true};
    bool usb{true};
};

static constexpr std::array channels{AleScanChannel{{'A'}, 7'102'000U}, AleScanChannel{{'B'}, 14'109'000U}};

TEST_CASE("ALE scan confirms and settles before admitting samples and never reuses an old tag", "[ale-terminal][ale-p07]")
{
    ScanClock clock;
    FakeScanCapture capture;
    FakeScanRadio radio{clock, capture};
    AleScanCoordinator scan{radio, capture, clock};
    REQUIRE(scan.configure("NORTH", channels, 200ms, 80ms).is_ok());
    CHECK_FALSE(scan.start(AleSourceKind::replay).is_ok());
    CHECK(radio.tunes == 0U);
    REQUIRE(scan.start(AleSourceKind::live).is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::settling);
    CHECK(scan.snapshot().confirmed->frequency_hz == channels.front().frequency_hz);
    CHECK_FALSE(capture.admission_open);
    clock.current += 79ms;
    REQUIRE(scan.tick().is_ok());
    CHECK_FALSE(capture.admission_open);
    clock.current += 1ms;
    REQUIRE(scan.tick().is_ok());
    CHECK(capture.admission_open);
    CHECK(capture.active_channel == 0U);
    const auto first_tag = scan.snapshot().capture_tag;
    clock.current += 250ms;
    REQUIRE(scan.tick().is_ok());
    CHECK(radio.tunes == 1U); // a default presence window can outlast 200 ms
    capture.verdict = AleScanActivity{first_tag, 13'000U, false};
    REQUIRE(scan.tick().is_ok());
    CHECK(radio.tunes == 2U);
    CHECK_FALSE(capture.admission_open);
    clock.current += 80ms;
    REQUIRE(scan.tick().is_ok());
    CHECK(capture.active_channel == 1U);
    CHECK(scan.snapshot().capture_tag != first_tag);
    capture.verdict = AleScanActivity{first_tag, 14'000U, true};
    REQUIRE(scan.tick().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::scanning);
    REQUIRE(scan.stop().is_ok());
    clock.current += 3s;
    REQUIRE(scan.tick().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::stopped);
    CHECK_FALSE(capture.admission_open);
    CHECK(radio.tunes == 2U);
}

TEST_CASE("ALE scan separates reception hold manual hold and partial timeout", "[ale-terminal][ale-p07]")
{
    ScanClock clock;
    FakeScanCapture capture;
    FakeScanRadio radio{clock, capture};
    AleScanCoordinator scan{radio, capture, clock};
    REQUIRE(scan.configure("NORTH", channels, 200ms, 0ms).is_ok());
    REQUIRE(scan.start(AleSourceKind::live).is_ok());
    REQUIRE(scan.tick().is_ok());
    const auto tag = scan.snapshot().capture_tag;
    capture.verdict = AleScanActivity{tag, 13000U, true};
    REQUIRE(scan.tick().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::signal_hold);
    AleReceiveObservation frame{};
    frame.source = AleSourceKind::live;
    frame.kind = AleObservationKind::partial_frame;
    frame.capture_tag = tag;
    scan.observe(frame);
    CHECK(scan.snapshot().phase == AleScanPhase::signal_hold);
    clock.current += 2s;
    REQUIRE(scan.tick().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::scanning);

    capture.verdict = AleScanActivity{tag, 26000U, true};
    REQUIRE(scan.tick().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::signal_hold);
    frame.kind = AleObservationKind::call;
    scan.observe(frame);
    CHECK(scan.snapshot().phase == AleScanPhase::scanning);

    REQUIRE(scan.hold().is_ok());
    clock.current += 30s;
    REQUIRE(scan.tick().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::manual_hold);
    CHECK(capture.admission_open);
    CHECK(radio.tunes == 1U);
    CHECK(scan.configure("NORTH", channels, 200ms).code == StatusCode::busy);
    REQUIRE(scan.resume().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::scanning);
    REQUIRE(scan.stop().is_ok());
}

TEST_CASE("ALE scan gap retries share one fresh capture deadline", "[ale-terminal][ale-p07]")
{
    ScanClock clock;
    FakeScanCapture capture;
    FakeScanRadio radio{clock, capture};
    AleScanCoordinator scan{radio, capture, clock};
    REQUIRE(scan.configure("NORTH", channels, 1200ms, 0ms).is_ok());
    REQUIRE(scan.start(AleSourceKind::live).is_ok());
    REQUIRE(scan.tick().is_ok());
    const auto first_tag = scan.snapshot().capture_tag;
    capture.verdict = AleScanActivity{first_tag, 480U, false};
    REQUIRE(scan.tick().is_ok());

    const auto start_recovery = clock.current;
    REQUIRE(scan.recover_capture().is_ok());
    CHECK(scan.recovering_capture());
    REQUIRE(scan.tick().is_ok());
    CHECK(scan.snapshot().capture_tag != first_tag);
    CHECK(capture.active_channel == 0U);
    CHECK(scan.recovering_capture()); // Old-generation activity is not fresh.

    clock.current = start_recovery + 900ms;
    REQUIRE(scan.recover_capture().is_ok());
    REQUIRE(scan.tick().is_ok());
    CHECK(radio.tunes == 3U);
    CHECK(capture.active_channel == 0U);
    CHECK(scan.recovering_capture());

    clock.current = start_recovery + AleScanCoordinator::missing_verdict_timeout;
    CHECK(scan.tick().code == StatusCode::timeout);
    CHECK(scan.snapshot().phase == AleScanPhase::faulted);
    CHECK_FALSE(capture.admission_open);
    REQUIRE(scan.stop().is_ok());
    CHECK_FALSE(scan.recovering_capture());
}

TEST_CASE("ALE scan refuses unconfirmed channels and reports device failure", "[ale-terminal][ale-p07]")
{
    ScanClock clock;
    FakeScanCapture capture;
    FakeScanRadio radio{clock, capture};
    AleScanCoordinator scan{radio, capture, clock};
    CHECK(scan.configure("NORTH", {}, 200ms).code == StatusCode::invalid_configuration);
    const std::array<AleScanChannel, AleScanCoordinator::maximum_channels + 1U> too_many{};
    CHECK(scan.configure("NORTH", too_many, 200ms).code == StatusCode::invalid_configuration);
    REQUIRE(scan.configure("NORTH", channels, 200ms, 0ms).is_ok());
    SECTION("Frequency mismatch")
    {
        radio.mismatch_hz = 10U;
        CHECK(scan.start(AleSourceKind::live).code == StatusCode::io_error);
    }
    SECTION("Mode mismatch")
    {
        radio.usb = false;
        CHECK(scan.start(AleSourceKind::live).code == StatusCode::io_error);
    }
    SECTION("Serial deadline")
    {
        radio.error = {StatusCode::timeout, "Fake readback timed out"};
        CHECK(scan.start(AleSourceKind::live).code == StatusCode::timeout);
    }
    SECTION("Disconnect before settle")
    {
        REQUIRE(scan.start(AleSourceKind::live).is_ok());
        radio.online = false;
        CHECK(scan.tick().code == StatusCode::io_error);
    }
    SECTION("Capture failed to retire before tune")
    {
        capture.suspend_status = {StatusCode::io_error, "Old capture remains owned"};
        CHECK(scan.start(AleSourceKind::live).code == StatusCode::io_error);
        CHECK(radio.tunes == 0U);
        CHECK(scan.stop().code == StatusCode::io_error);
        capture.suspend_status = Status::success();
    }
    SECTION("Capture stalls after a successful settled visit")
    {
        REQUIRE(scan.start(AleSourceKind::live).is_ok());
        REQUIRE(scan.tick().is_ok());
        CHECK(capture.admission_open);
        capture.verdict = AleScanActivity{scan.snapshot().capture_tag, 13000U, false};
        REQUIRE(scan.tick().is_ok());
        capture.health = {StatusCode::timeout, "Capture stalled after earlier success"};
        clock.current += 300ms;
        CHECK(scan.tick().code == StatusCode::timeout);
        CHECK(radio.tunes == 1U);
    }
    CHECK(scan.snapshot().phase == AleScanPhase::faulted);
    CHECK_FALSE(scan.snapshot().confirmed.has_value());
    CHECK_FALSE(capture.admission_open);
    REQUIRE(scan.stop().is_ok());
    CHECK(scan.snapshot().phase == AleScanPhase::stopped);
}

} // namespace modem_test
