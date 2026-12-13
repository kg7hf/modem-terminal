/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07B: the exact-format native audio backend over the deterministic fake,
// speaking the frozen portable DTOs. No test opens a physical device; the
// platform backend is only asked questions it answers without touching
// hardware.
#include "fake_audio_backend.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <memory>
#include <vector>

namespace
{

using ::modem::common::StatusCode;
using modem_app::terminal::AudioDeviceDescriptor;
using modem_app::terminal::AudioDeviceId;
using modem_app::terminal::AudioEncoding;
using modem_app::terminal::AudioFormat;
using modem_modules::AudioDirection;
using modem_modules::canonical_format;
using modem_modules::FakeAudioBackend;
using modem_modules::NativeAudioDeviceSelector;
using modem_modules::NativeAudioEndpoint;

[[nodiscard]] NativeAudioDeviceSelector select_device(std::uint32_t index, const char* expected_name)
{
    NativeAudioDeviceSelector selector{};
    selector.use_default = false;
    selector.native_index = index;
    std::memcpy(selector.expected_name.data(), expected_name, std::strlen(expected_name));
    return selector;
}

class RecordingSink final : public modem_modules::NativeAudioRawSink
{
public:
    void on_captured(std::span<const std::byte> interleaved, std::uint64_t first_frame, std::uint32_t frames) noexcept override
    {
        bytes.assign(interleaved.begin(), interleaved.end());
        last_first_frame = first_frame;
        last_frames = frames;
        ++blocks;
    }

    std::vector<std::byte> bytes{};
    std::uint64_t last_first_frame{};
    std::uint32_t last_frames{};
    unsigned blocks{};
};

class PatternSource final : public modem_modules::NativeAudioRawSource
{
public:
    [[nodiscard]] std::uint32_t fill_playback(std::span<std::byte> interleaved, std::uint64_t, std::uint32_t frames) noexcept override
    {
        const std::uint32_t produced = frames < shortfall ? frames : frames - shortfall;
        std::fill(interleaved.begin(), interleaved.end(), fill_byte);
        return produced;
    }

    std::uint32_t shortfall{};
    std::byte fill_byte{0x40};
};

TEST_CASE("format helpers validate the frozen shapes exactly", "[standalone-terminal][standalone-st07b]")
{
    const auto alt = canonical_format(96000U, AudioEncoding::signed_pcm, 32U, 24U, 2U);
    CHECK(modem_modules::well_formed(alt));
    CHECK(modem_modules::backend_expressible(alt));
    CHECK(modem_modules::bytes_per_frame(alt) == 8U);
    CHECK(alt.bit_alignment == modem_app::terminal::AudioBitAlignment::most_significant);

    const auto pcm16 = canonical_format(8000U, AudioEncoding::signed_pcm, 16U, 16U, 1U);
    CHECK(modem_modules::bytes_per_frame(pcm16) == 2U);
    CHECK(pcm16.bit_alignment == modem_app::terminal::AudioBitAlignment::least_significant);

    auto malformed = pcm16;
    malformed.sample_rate_hz = 0U;
    CHECK_FALSE(modem_modules::well_formed(malformed));

    auto zero_valid = pcm16;
    zero_valid.valid_bits = 0U;
    CHECK_FALSE(modem_modules::well_formed(zero_valid));

    auto float_padded = canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U);
    float_padded.valid_bits = 24U;
    CHECK_FALSE(modem_modules::well_formed(float_padded)); // float valid == container

    auto unsigned_pcm = pcm16;
    unsigned_pcm.encoding = AudioEncoding::unsigned_pcm;
    CHECK(modem_modules::well_formed(unsigned_pcm));
    CHECK_FALSE(modem_modules::backend_expressible(unsigned_pcm)); // truthfully inexpressible here

    auto relabeled = alt;
    relabeled.channel_order[0] = modem_app::terminal::AudioChannel::front_right;
    CHECK_FALSE(modem_modules::backend_expressible(relabeled)); // no channel relabeling
}

TEST_CASE("an alternate-rate alternate-bit format crosses the boundary unchanged", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    RecordingSink sink{};
    const AudioFormat format = canonical_format(96000U, AudioEncoding::signed_pcm, 32U, 24U, 2U);
    const auto selector = select_device(0U, "fake-input");

    // The exact capability answer precedes any open; nothing is substituted.
    REQUIRE(backend.test_format(AudioDirection::capture, selector, format).is_ok());
    CHECK_FALSE(backend.actual_state(NativeAudioEndpoint::capture)); // nothing open yet

    REQUIRE(backend.open_capture(selector, format, 32U, sink).is_ok());
    const auto actual = backend.actual_state(NativeAudioEndpoint::capture);
    REQUIRE(actual);
    CHECK(actual.value().format == format); // no relabeling, no narrowing
    CHECK(actual.value().frames_per_block == 32U);
    CHECK_FALSE(actual.value().driver_level_control);

    REQUIRE(backend.start(NativeAudioEndpoint::capture).is_ok());
    REQUIRE(backend.pump_capture(2U).is_ok());

    // Delivered bytes are exactly the generator's values: 32 frames x 2 ch x
    // 4-byte container, second block starting at frame 32.
    CHECK(sink.blocks == 2U);
    CHECK(sink.bytes.size() == 32U * 2U * 4U);
    CHECK(sink.last_first_frame == 32U);
    CHECK(sink.last_frames == 32U);
    std::vector<std::byte> expected(sink.bytes.size());
    FakeAudioBackend::generate_pattern(expected, format, 32U);
    CHECK(std::memcmp(sink.bytes.data(), expected.data(), expected.size()) == 0);
}

TEST_CASE("device identities resolve strictly and enumeration is bounded", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};

    std::array<AudioDeviceDescriptor, 8U> descriptors{};
    const auto listed = backend.enumerate(AudioDirection::capture, descriptors);
    REQUIRE(listed);
    CHECK(listed.value().count == 3U); // explicit default + two devices
    CHECK_FALSE(listed.value().truncated);
    CHECK(descriptors[0].is_default);
    CHECK(std::strcmp(descriptors[1].id.value.data(), "0|fake-input") == 0);

    std::array<AudioDeviceDescriptor, 1U> small{};
    const auto truncated = backend.enumerate(AudioDirection::capture, small);
    REQUIRE(truncated);
    CHECK(truncated.value().truncated);

    NativeAudioDeviceSelector selector{};
    AudioDeviceId id{};
    std::memcpy(id.value.data(), "0|fake-input", 12U);
    REQUIRE(backend.selector_from_id(id, selector).is_ok());
    CHECK_FALSE(selector.use_default);
    CHECK(selector.native_index == 0U);

    AudioDeviceId dirty{};
    std::memcpy(dirty.value.data(), "0|fake-input", 12U);
    dirty.value[500U] = 'x'; // nonzero tail: reject, never truncate
    CHECK(backend.selector_from_id(dirty, selector).code == StatusCode::invalid_argument);

    // Formats listed for a device belong to that device alone.
    std::array<AudioFormat, 8U> formats{};
    const auto supported = backend.formats(AudioDirection::capture, select_device(1U, "fake-input-b"), formats);
    REQUIRE(supported);
    CHECK(supported.value().count == 1U);
    CHECK(formats[0] == canonical_format(8000U, AudioEncoding::signed_pcm, 16U, 16U, 1U));
}

TEST_CASE("unsupported requests are refused with no fallback and no side effects", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    RecordingSink sink{};
    const auto float48k = canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U);

    // Supported rate on the wrong device, unsupported rate on the right one,
    // stale name, missing index: each refusal names itself and opens nothing.
    CHECK(backend.test_format(AudioDirection::capture, select_device(1U, "fake-input-b"), float48k).code == StatusCode::unavailable);
    CHECK(backend.test_format(AudioDirection::capture, select_device(0U, "fake-input"), canonical_format(44100U, AudioEncoding::ieee_float, 32U, 32U, 1U)).code == StatusCode::unavailable);
    CHECK(backend.test_format(AudioDirection::capture, select_device(0U, "fake-input-b"), float48k).code == StatusCode::unavailable);
    CHECK(backend.test_format(AudioDirection::capture, select_device(7U, "fake-input"), float48k).code == StatusCode::unavailable);

    CHECK(backend.open_capture(select_device(0U, "fake-input"), canonical_format(44100U, AudioEncoding::ieee_float, 32U, 32U, 1U), 32U, sink).code == StatusCode::unavailable);
    CHECK_FALSE(backend.actual_state(NativeAudioEndpoint::capture));
    CHECK(backend.pump_capture(1U).code == StatusCode::invalid_argument); // nothing runs
}

TEST_CASE("meters measure the published samples without altering them", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    RecordingSink sink{};
    const auto format = canonical_format(8000U, AudioEncoding::signed_pcm, 16U, 16U, 1U);
    REQUIRE(backend.open_capture(select_device(1U, "fake-input-b"), format, 64U, sink).is_ok());
    CHECK_FALSE(backend.meter(NativeAudioEndpoint::capture)); // nothing measured yet
    REQUIRE(backend.start(NativeAudioEndpoint::capture).is_ok());
    REQUIRE(backend.pump_capture(1U).is_ok());

    const auto meter = backend.meter(NativeAudioEndpoint::capture);
    REQUIRE(meter);
    CHECK(meter.value().measured_blocks == 1U);
    // The 64-frame ramp peaks at sample value 6300: measured, not scaled.
    CHECK(meter.value().peak_full_scale == 6300.0F / 32768.0F);
    CHECK(meter.value().rms_full_scale > 0.0F);
    CHECK(meter.value().rms_full_scale < meter.value().peak_full_scale);
    CHECK(meter.value().clipped_samples == 0U);
    CHECK(meter.value().end_frame == 64U);
    std::vector<std::byte> expected(sink.bytes.size());
    FakeAudioBackend::generate_pattern(expected, format, 0U);
    CHECK(std::memcmp(sink.bytes.data(), expected.data(), expected.size()) == 0);
}

TEST_CASE("level controls are truthful driver capabilities", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    PatternSource source{};
    CHECK(backend.set_level_percent(NativeAudioEndpoint::capture, 50U).error().code == StatusCode::unavailable);
    CHECK(backend.level_percent(NativeAudioEndpoint::playback).error().code == StatusCode::unavailable); // not open

    REQUIRE(backend.open_output(NativeAudioEndpoint::playback, select_device(0U, "fake-output"), canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U), 16U, source).is_ok());
    const auto actual = backend.actual_state(NativeAudioEndpoint::playback);
    REQUIRE(actual);
    CHECK(actual.value().driver_level_control);
    const auto set = backend.set_level_percent(NativeAudioEndpoint::playback, 50U);
    REQUIRE(set);
    CHECK(set.value() == 50U); // readback, not an echo of the request
    CHECK(backend.level_percent(NativeAudioEndpoint::playback).value() == 50U);
}

TEST_CASE("playback shortfalls are counted and padded with digital silence", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    PatternSource source{};
    source.shortfall = 4U;
    REQUIRE(backend.open_output(NativeAudioEndpoint::playback, select_device(0U, "fake-output"), canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U), 16U, source).is_ok());
    REQUIRE(backend.start(NativeAudioEndpoint::playback).is_ok());
    REQUIRE(backend.pump_output(NativeAudioEndpoint::playback).is_ok());

    const auto counters = backend.counters(NativeAudioEndpoint::playback);
    CHECK(counters.played_blocks == 1U);
    CHECK(counters.completed_playback_blocks == 1U);
    CHECK(counters.output_underruns == 1U);

    // 12 filled frames keep the source byte; the 4-frame shortfall is zeros.
    const auto block = backend.last_playback_block();
    REQUIRE(block.size() == 16U * 4U);
    CHECK(block[12U * 4U - 1U] == std::byte{0x40});
    for (std::size_t offset = 12U * 4U; offset < block.size(); ++offset)
    {
        CHECK(block[offset] == std::byte{});
    }
}

TEST_CASE("device loss is a visible fault, never a fallback", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    RecordingSink sink{};
    REQUIRE(backend.open_capture(select_device(0U, "fake-input"), canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U), 32U, sink).is_ok());
    REQUIRE(backend.start(NativeAudioEndpoint::capture).is_ok());
    REQUIRE(backend.pump_capture(1U).is_ok());

    backend.lose_device(NativeAudioEndpoint::capture);
    CHECK(backend.pump_capture(1U).code == StatusCode::unavailable);
    CHECK(backend.counters(NativeAudioEndpoint::capture).device_errors == 1U);
    CHECK(backend.start(NativeAudioEndpoint::capture).code == StatusCode::unavailable); // no sideways restart onto another device
    CHECK(sink.blocks == 1U);                                                           // no silent substitute samples
}

TEST_CASE("checked stop and close retain state on failure and retire idempotently", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    RecordingSink sink{};
    REQUIRE(backend.open_capture(select_device(0U, "fake-input"), canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U), 32U, sink).is_ok());
    REQUIRE(backend.start(NativeAudioEndpoint::capture).is_ok());
    CHECK(backend.close_checked(NativeAudioEndpoint::capture).code == StatusCode::busy); // stop first

    backend.reject_next_close(NativeAudioEndpoint::capture);
    REQUIRE(backend.stop_checked(NativeAudioEndpoint::capture).is_ok());
    CHECK(backend.close_checked(NativeAudioEndpoint::capture).code == StatusCode::io_error);
    CHECK(backend.rejected_closes(NativeAudioEndpoint::capture) == 1U);
    CHECK(backend.actual_state(NativeAudioEndpoint::capture)); // retained for retry

    REQUIRE(backend.close_checked(NativeAudioEndpoint::capture).is_ok());
    CHECK(backend.close_checked(NativeAudioEndpoint::capture).is_ok()); // already closed closes again
    CHECK_FALSE(backend.actual_state(NativeAudioEndpoint::capture));
}

TEST_CASE("the platform backend answers device-free questions truthfully", "[standalone-terminal][standalone-st07b]")
{
    const std::unique_ptr<modem_modules::NativeAudioBackend> backend{modem_modules::create_platform_audio_backend()};
    REQUIRE(backend != nullptr);

    // Nothing is open: observed state and measurements are unavailable, a
    // nonexistent device index is refused without touching any device, and
    // physical level control is never offered where none exists.
    CHECK_FALSE(backend->actual_state(NativeAudioEndpoint::capture));
    CHECK_FALSE(backend->meter(NativeAudioEndpoint::playback));
    CHECK_FALSE(backend->level_percent(NativeAudioEndpoint::capture));
    NativeAudioDeviceSelector missing{};
    missing.use_default = false;
    missing.native_index = 0xFFFFFFFFU;
    const auto refused = backend->test_format(AudioDirection::capture, missing, canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U));
    CHECK_FALSE(refused.is_ok());
    CHECK(backend->stop_checked(NativeAudioEndpoint::capture).is_ok());
    CHECK(backend->close_checked(NativeAudioEndpoint::capture).is_ok()); // already closed
}

} // namespace
