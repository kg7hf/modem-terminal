/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/live_input.hpp"
#include "shared/ale/source_selector.hpp"
#include "platform/file_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <span>
#include <string_view>
#include <thread>

namespace modem_test
{
using namespace ::modem_app;
using namespace std::chrono_literals;

class CaptureClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {std::chrono::steady_clock::time_point{std::chrono::milliseconds{ticks.load()}}, {}}; }

    std::atomic<std::int64_t> ticks{};
};

class FakeCaptureDevice final : public AleCaptureDevice
{
public:
    [[nodiscard]] Status open(std::string_view identity, AleReceiveEpoch epoch, AleCaptureSink& sink) noexcept override
    {
        ++opens;
        if (open_fails)
        {
            return {StatusCode::io_error, "Fake capture open failed"};
        }

        device = identity;
        current = epoch;
        receiver = &sink;
        return Status::success();
    }

    [[nodiscard]] Status start() noexcept override
    {
        ++starts;
        if (start_fails)
        {
            const std::array<float, 1U> early_sample{};
            samples(early_sample);
            return {StatusCode::io_error, "Fake capture Start failed after resource acquisition"};
        }
        return Status::success();
    }

    [[nodiscard]] Status stop() noexcept override
    {
        ++stops;
        return stop_fails ? Status{StatusCode::io_error, "Fake capture still owns input"} : Status::success();
    }

    [[nodiscard]] Status close() noexcept override
    {
        ++closes;
        receiver = nullptr;
        return Status::success();
    }

    [[nodiscard]] bool is_open() const noexcept override { return receiver != nullptr; }
    [[nodiscard]] std::uint32_t stream_errors() const noexcept override { return errors; }
    [[nodiscard]] Result<std::uint8_t> set_level(std::uint8_t percent) noexcept override
    {
        level = percent;
        return level;
    }

    void samples(std::span<const float> block) const noexcept { receiver->on_capture_samples(current, block); }
    void gap(std::uint64_t frames) const noexcept { receiver->on_capture_gap(current, reported_capture_gap(frames)); }

    AleCaptureSink* receiver{};
    AleReceiveEpoch current{};
    std::string_view device{};
    std::size_t opens{};
    std::size_t starts{};
    std::size_t stops{};
    std::size_t closes{};
    std::uint32_t errors{};
    std::uint8_t level{};
    bool open_fails{};
    bool start_fails{};
    bool stop_fails{};
};

static constexpr AleReceiveProfileDraft live_profile{"NORTH", AleSourceKind::live, "fake-input", "local", 7'102'000U};

class SelectedReplay final : public AleReceiveInput
{
public:
    [[nodiscard]] Status start(const AleReceiveProfile&, AleReceiveEpoch, AleObservationSink&) noexcept override
    {
        ++starts;
        return Status::success();
    }
    [[nodiscard]] Status stop_and_drain() noexcept override
    {
        ++stops;
        return pending ? Status{StatusCode::io_error, "Replay still owns its input"} : Status::success();
    }

    std::size_t starts{};
    std::size_t stops{};
    bool pending{};
};

static HostRequestToken start_live(AleReceiveService& service)
{
    const auto started = service.start(1U);
    REQUIRE(started.has_value());
    REQUIRE(service.snapshot().session.phase == HostSessionPhase::active);
    return started.value();
}

TEST_CASE("ALE live Open and Start failures return capture ownership", "[ale-terminal][ale-p05]")
{
    FakeCaptureDevice device;
    CaptureClock clock;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(live_profile).has_value());

    SECTION("Failure before open")
    {
        device.open_fails = true;
    }
    SECTION("Failure after open and an early device callback")
    {
        device.start_fails = true;
    }
    REQUIRE(service.start(1U).has_value());
    CHECK(service.can_destroy());
    CHECK_FALSE(device.is_open());
    CHECK(service.snapshot().session.phase == HostSessionPhase::faulted);
    CHECK(input.live_snapshot().phase == AleLivePhase::faulted);
    CHECK(input.live_snapshot().processed_samples == 0U);
    CHECK(service.poll_observation().error().code == StatusCode::unavailable);
}

TEST_CASE("ALE live capture retains failed Stop and rejects callbacks from a retired epoch", "[ale-terminal][ale-p05]")
{
    FakeCaptureDevice device;
    CaptureClock clock;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(live_profile).has_value());
    auto request = start_live(service);
    CHECK(device.device == "fake-input");
    const auto old = device.current;
    const auto* old_sink = device.receiver;
    const auto level = input.set_receive_level(75U);
    REQUIRE(level.has_value());
    CHECK(level.value() == 75U);

    device.stop_fails = true;
    const HostRequestToken stop{request.session, 2U};
    REQUIRE(service.stop(stop).has_value());
    CHECK(service.snapshot().session.stop_retry_required);
    CHECK_FALSE(service.can_destroy());
    CHECK(device.is_open());
    CHECK(device.closes == 0U);
    device.stop_fails = false;
    REQUIRE(service.retry_stop(stop).is_ok());
    CHECK(service.can_destroy());
    CHECK_FALSE(device.is_open());

    request = start_live(service);
    CHECK(device.receiver == old_sink);
    const std::array<float, 11U> discarded{};
    device.receiver->on_capture_samples(old, discarded);
    CHECK(input.live_snapshot().captured_samples == 0U);
    device.samples(discarded);
    REQUIRE(service.stop({request.session, 2U}).has_value());
    CHECK(input.live_snapshot().processed_samples == discarded.size());
    CHECK(device.closes == 2U);
}

TEST_CASE("ALE source selection reuses the owner and drains the previous input before switching", "[ale-terminal][ale-p05]")
{
    FakeCaptureDevice device;
    CaptureClock clock;
    AleLiveInput live{device, clock};
    SelectedReplay replay;
    AleSourceSelector selected{replay, &live};
    AleReceiveService service{selected, clock};
    REQUIRE(service.apply_profile({"NORTH", AleSourceKind::replay, "file", "recorded"}).has_value());
    const auto original = start_live(service);
    const HostRequestToken stop{original.session, 2U};
    replay.pending = true;
    REQUIRE(service.stop(stop).has_value());
    CHECK(service.apply_profile(live_profile).error().code == StatusCode::busy);
    CHECK(device.opens == 0U);
    replay.pending = false;
    REQUIRE(service.retry_stop(stop).is_ok());
    while (service.poll_control_event())
    {
    }
    REQUIRE(service.apply_profile(live_profile).has_value());
    const auto next = start_live(service);
    CHECK(next.session != original.session);
    CHECK(device.opens == 1U);
    CHECK(replay.starts == 1U);
    REQUIRE(service.stop({next.session, 2U}).has_value());
    CHECK(replay.stops == 2U);
}

TEST_CASE("ALE live capture reports stalled delivery stream failure and discontinuities", "[ale-terminal][ale-p05]")
{
    FakeCaptureDevice device;
    CaptureClock clock;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(live_profile).has_value());
    const auto request = start_live(service);
    CHECK(input.live_snapshot().phase == AleLivePhase::running);
    clock.ticks.store(std::chrono::duration_cast<std::chrono::milliseconds>(AleLiveInput::capture_stall_timeout).count());
    CHECK(input.live_snapshot().phase == AleLivePhase::stalled);
    CHECK(input.live_snapshot().error.code == StatusCode::timeout);

    const std::array<float, 137U> initial{};
    device.samples(initial);
    CHECK(input.live_snapshot().phase == AleLivePhase::running);
    device.gap(1000U);
    const std::array<float, AleLiveInput::maximum_capture_samples + 1U> oversized{};
    device.samples(oversized);
    device.samples(initial);
    device.errors = 1U;
    CHECK(input.live_snapshot().phase == AleLivePhase::faulted);
    REQUIRE(service.stop({request.session, 2U}).has_value());
    CHECK(service.can_destroy());
    const auto health = input.live_snapshot();
    CHECK(health.capture_gaps == 1U);
    CHECK(health.dropped_blocks == 1U);
    CHECK(health.captured_samples == initial.size() * 2U + oversized.size());
    CHECK(health.processed_samples == initial.size() * 2U);
    const auto discontinuity = service.poll_observation();
    REQUIRE(discontinuity.has_value());
    CHECK(discontinuity.value().kind == AleObservationKind::discontinuity);
    CHECK(discontinuity.value().position.sample_index == initial.size() + 1000U + oversized.size());
    CHECK(discontinuity.value().declared_frequency_hz == live_profile.declared_frequency_hz);
    CHECK_FALSE(discontinuity.value().confirmed_frequency_hz.has_value());
}

TEST_CASE("ALE fake live capture decodes the independent ION2G vector through a capture gap", "[.independent][ale-terminal][ale-p05]")
{
    VectorFileSource file;
    const char* path = std::getenv("MODEM_ALE_ION2G_VECTOR");
    REQUIRE(path != nullptr);
    REQUIRE(file.open(path, VectorFormat::pcm_s16_le).is_ok());
    FakeCaptureDevice device;
    CaptureClock clock;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile(live_profile).has_value());
    const auto request = start_live(service);
    device.gap(1024U);

    constexpr std::size_t block_count = 48U;
    std::array<float, AleLiveInput::maximum_capture_samples> audio{};
    while (true)
    {
        const auto read = file.read(audio);
        REQUIRE(read.has_value());
        if (read.value() == 0U)
        {
            break;
        }
        device.samples(std::span{audio}.first(read.value()));
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        auto health = input.live_snapshot();
        while (health.captured_samples - health.processed_samples >= block_count * audio.size() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
            health = input.live_snapshot();
        }
        REQUIRE(health.dropped_blocks == 0U);
    }

    REQUIRE(service.stop({request.session, 2U}).has_value());
    CHECK(service.can_destroy());
    CHECK(input.live_snapshot().processed_samples == 912'000U);
    const auto gap = service.poll_observation();
    REQUIRE(gap.has_value());
    CHECK(gap.value().kind == AleObservationKind::discontinuity);
    const auto observation = service.poll_observation();
    REQUIRE(observation.has_value());
    CHECK(observation.value().kind == AleObservationKind::call);
    CHECK(std::string_view{observation.value().origin_address.data()} == "KG7HF");
    CHECK(std::string_view{observation.value().destination_address.data()} == "ABC");
    CHECK(observation.value().source == AleSourceKind::live);
    CHECK_FALSE(observation.value().confirmed_frequency_hz.has_value());
    CHECK(service.poll_observation().error().code == StatusCode::unavailable);
    REQUIRE(file.close().is_ok());
}

} // namespace modem_test
