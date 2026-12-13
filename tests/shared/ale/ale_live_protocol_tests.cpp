/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "platform/file_io.hpp"
#include "tests/shared/ale/ale_gate_capture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <thread>

namespace modem_test
{
using namespace ::modem_app;
using namespace std::chrono_literals;

static void wait_samples(AleLiveInput& input, std::uint64_t target, std::uint64_t slack = 0U)
{
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    auto status = input.live_snapshot();
    while (status.processed_samples + slack < target && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
        status = input.live_snapshot();
    }
    REQUIRE(status.processed_samples + slack >= target);
    CHECK(status.dropped_blocks == 0U);
}

static void feed_call(const char* path, GateCapture& device, AleLiveInput& input, bool wait_for_final_block = true)
{
    VectorFileSource file;
    REQUIRE(file.open(path, VectorFormat::pcm_s16_le).is_ok());
    const auto before = input.live_snapshot().processed_samples;
    std::uint64_t fed = 0U;
    constexpr auto slack = AleLiveInput::capture_block_capacity / 2U * AleLiveInput::maximum_capture_samples;
    std::array<float, AleLiveInput::maximum_capture_samples> samples{};
    while (true)
    {
        const auto read = file.read(samples);
        REQUIRE(read.has_value());
        if (read.value() == 0U)
        {
            break;
        }
        device.samples(std::span{samples}.first(read.value()));
        fed += read.value();
        wait_samples(input, before + fed, slack);
    }
    CHECK(fed == 912'000U);
    REQUIRE(file.close().is_ok());

    // A live source has no EOF. Leave a full redundant-word interval so
    // the same assembler's concluded-frame silence rule can publish.
    samples.fill(0.0F);
    constexpr auto tail_blocks = (::modem::m141::ale_symbols_per_word * ::modem::m141::ale_samples_per_symbol / samples.size()) + 1U;
    for (std::size_t i = 0U; i < tail_blocks; ++i)
    {
        device.samples(samples);
        fed += samples.size();
        wait_samples(input, before + fed, slack);
    }
    if (wait_for_final_block)
    {
        wait_samples(input, before + fed);
    }
}

[[nodiscard]] static AleReceiveObservation display_call(AleReceiveService& service)
{
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const auto received = service.poll_observation();
        if (received && received.value().kind == AleObservationKind::call)
        {
            return received.value();
        }
        std::this_thread::yield();
    }
    FAIL("Live display call did not arrive");
    return {};
}

TEST_CASE("ALE capture checks health before TX and allows Stop after failed receive restoration", "[ale-terminal][ale-p09]")
{
    GateClock clock;
    GateCapture device;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    constexpr std::array channels{AleScanChannel{{'L', 'A', 'B'}, 28'312'500U}};
    REQUIRE(input.configure_channels(channels).is_ok());
    REQUIRE(service.apply_profile({"ABC", AleSourceKind::live, "test", "lab"}).has_value());
    const auto session = service.start(1U);
    REQUIRE(session.has_value());
    REQUIRE(input.admit_channel(0U).has_value());

    SECTION("A current capture error cannot be hidden by closing the device")
    {
        device.errors = 1U;
        CHECK(input.set_transmit_muted(true).code == StatusCode::io_error);
        CHECK(device.is_open());
        CHECK(input.live_snapshot().phase == AleLivePhase::faulted);
    }
    SECTION("An explicit Stop can clean up a failed fresh input binding")
    {
        REQUIRE(input.set_receive_level(35U).has_value());
        REQUIRE(input.set_transmit_muted(true).is_ok());
        CHECK_FALSE(device.is_open());
        device.level_fails = true;
        CHECK(input.set_transmit_muted(false).code == StatusCode::io_error);
        REQUIRE(device.is_open());
        const auto partially_opened = device.capture_epoch;
        input.close_channel_admission();
        REQUIRE(input.set_transmit_muted(false).is_ok());
        CHECK(device.capture_epoch == partially_opened);
        REQUIRE(input.suspend_samples().is_ok());
        CHECK_FALSE(device.is_open());
    }

    REQUIRE(service.stop({session.value().session, 2U}).has_value());
    CHECK(service.can_destroy());
}

TEST_CASE("ALE own-TX gating retires queued protocol frames and keeps the confirmed channel", "[.protocol_fixture][ale-terminal][ale-p09]")
{
    const auto* path = std::getenv("MODEM_ALE_ION2G_VECTOR");
    REQUIRE(path != nullptr);
    GateClock clock;
    GateCapture device;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    constexpr std::array channels{AleScanChannel{{'L', 'A', 'B'}, 28'312'500U}};
    REQUIRE(input.configure_channels(channels).is_ok());
    REQUIRE(service.apply_profile({"ABC", AleSourceKind::live, "test", "lab"}).has_value());
    const auto session = service.start(1U);
    REQUIRE(session.has_value());
    const auto tag = input.admit_channel(0U);
    REQUIRE(tag.has_value());
    input.set_protocol_observations(true);
    feed_call(path, device, input);
    const auto first = display_call(service);
    CHECK(first.capture_tag == tag.value());

    // Leave the first raw frame queued. Transmit mute must invalidate it
    // as well as any capture submitted while the simulated output is active.
    const auto before_mute = input.live_snapshot().processed_samples;
    const auto old_epoch = device.capture_epoch;
    auto* old_sink = device.receiver;
    REQUIRE(input.set_transmit_muted(true).is_ok());
    CHECK_FALSE(device.is_open());
    const std::array<float, AleLiveInput::maximum_capture_samples> muted_audio{};
    old_sink->on_capture_samples(old_epoch, muted_audio);
    REQUIRE(input.set_transmit_muted(false).is_ok());
    CHECK(device.capture_epoch != old_epoch);
    old_sink->on_capture_samples(old_epoch, muted_audio);
    CHECK(input.poll_protocol_observation().error().code == StatusCode::unavailable);
    CHECK(input.live_snapshot().processed_samples == before_mute);

    feed_call(path, device, input);
    const auto next = input.poll_protocol_observation();
    REQUIRE(next.has_value());
    CHECK(next.value().epoch.session == session.value().session);
    CHECK(next.value().channel_generation == tag.value());
    CHECK(next.value().reception_end.segment > first.position.segment);
    CHECK(next.value().reception_end.sample_index > first.position.sample_index);
    REQUIRE(next.value().frame.origin() != nullptr);
    CHECK(next.value().frame.origin()->view() == "KG7HF");
    CHECK(input.poll_protocol_observation().error().code == StatusCode::unavailable);
    CHECK(input.dropped_protocol_observations() == 0U);
    REQUIRE(service.stop({session.value().session, 2U}).has_value());
    CHECK(service.can_destroy());
}

class PausedPublicationClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override
    {
        // Simulate worker preemption while publishing. The production clock
        // remains bounded. The owner never waits inside its clock calls.
        if (std::this_thread::get_id() != mOwner && armed.exchange(false, std::memory_order_acq_rel))
        {
            paused.store(true, std::memory_order_release);
            mReleased.wait(false, std::memory_order_acquire);
        }
        return {std::chrono::steady_clock::now(), {}};
    }

    void release() const noexcept
    {
        mReleased.store(true, std::memory_order_release);
        mReleased.notify_one();
    }

    mutable std::atomic<bool> armed{};
    mutable std::atomic<bool> paused{};

private:
    mutable std::atomic<bool> mReleased{};
    const std::thread::id mOwner{std::this_thread::get_id()};
};

struct ReleasePublication
{
    const PausedPublicationClock& clock;
    ~ReleasePublication() { clock.release(); }
};

TEST_CASE("ALE own-TX gating rejects a protocol publication interrupted by a fresh capture restart", "[.protocol_fixture][ale-terminal][ale-p09]")
{
    const auto* path = std::getenv("MODEM_ALE_ION2G_VECTOR");
    REQUIRE(path != nullptr);
    PausedPublicationClock clock;
    GateCapture device;
    AleLiveInput input{device, clock};
    AleReceiveService service{input, clock};
    const ReleasePublication release_on_failure{clock};
    constexpr std::array channels{AleScanChannel{{'L', 'A', 'B'}, 28'312'500U}};
    REQUIRE(input.configure_channels(channels).is_ok());
    REQUIRE(service.apply_profile({"ABC", AleSourceKind::live, "test", "lab"}).has_value());
    const auto session = service.start(1U);
    REQUIRE(session.has_value());
    const auto tag = input.admit_channel(0U);
    REQUIRE(tag.has_value());
    input.set_protocol_observations(true);

    // Consume the initial channel-boundary discontinuity first so the next
    // worker clock sample is for the independent call publication itself.
    constexpr std::array<float, AleLiveInput::maximum_capture_samples> lead{};
    device.samples(lead);
    wait_samples(input, lead.size());
    REQUIRE(service.poll_observation().has_value());
    clock.armed.store(true, std::memory_order_release);
    feed_call(path, device, input, false);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!clock.paused.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
    }

    const bool was_paused = clock.paused.load(std::memory_order_acquire);
    const auto muted = input.set_transmit_muted(true);
    const auto resumed = input.set_transmit_muted(false);
    clock.release();
    REQUIRE(was_paused);
    REQUIRE(muted.is_ok());
    REQUIRE(resumed.is_ok());
    const auto old_display = display_call(service);
    CHECK(old_display.capture_tag == tag.value());
    CHECK(input.poll_protocol_observation().error().code == StatusCode::unavailable);
    REQUIRE(service.stop({session.value().session, 2U}).has_value());
}

} // namespace modem_test
