/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07C: the operator's software level on a consumer's private PCM16 copy.
#include "pcm16.hpp"
#include "software_gain.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;

[[nodiscard]] AudioFormat pcm16(std::uint8_t channels, AudioByteOrder order = AudioByteOrder::little_endian)
{
    AudioFormat format{};
    format.sample_rate_hz = 48000U;
    format.encoding = AudioEncoding::signed_pcm;
    format.byte_order = order;
    format.container_bits = 16U;
    format.valid_bits = 16U;
    format.channels = channels;
    return format;
}

[[nodiscard]] std::vector<std::byte> little_endian(std::initializer_list<std::int32_t> samples)
{
    std::vector<std::byte> bytes;
    for (const auto sample : samples)
    {
        const auto pattern = static_cast<std::uint32_t>(sample) & 0xFFFFU;
        bytes.push_back(static_cast<std::byte>(pattern & 0xFFU));
        bytes.push_back(static_cast<std::byte>(pattern >> 8U));
    }
    return bytes;
}

[[nodiscard]] std::vector<std::int32_t> samples_of(const std::vector<std::byte>& bytes)
{
    std::vector<std::int32_t> out;
    for (std::size_t offset = 0U; offset + 1U < bytes.size(); offset += 2U)
    {
        out.push_back(pcm16_sample(bytes[offset], bytes[offset + 1U]));
    }
    return out;
}

TEST_CASE("Unity level leaves PCM16 bytes exactly as captured", "[standalone-terminal][standalone-st07c]")
{
    SoftwareGain gain;
    CHECK(gain.level() == software_level_unity);
    auto bytes = little_endian({32767, -32768, 1, -1, 0, 12345, -23456});
    const auto original = bytes;
    REQUIRE(gain.apply(pcm16(1U), bytes) == ModuleStatus::ok);
    CHECK(bytes == original);
}

TEST_CASE("A level scales every channel, rounding half away from zero, and mute is silence", "[standalone-terminal][standalone-st07c]")
{
    SoftwareGain gain;
    REQUIRE(gain.set_level(5000U) == ModuleStatus::ok);
    auto stereo = little_endian({32767, -32768, 3, -3, 1, -1});
    REQUIRE(gain.apply(pcm16(2U), stereo) == ModuleStatus::ok);
    CHECK(samples_of(stereo) == std::vector<std::int32_t>{16384, -16384, 2, -2, 1, -1});

    REQUIRE(gain.set_level(2500U) == ModuleStatus::ok);
    auto quarter = little_endian({10000, -10000, 2, -2});
    REQUIRE(gain.apply(pcm16(1U), quarter) == ModuleStatus::ok);
    CHECK(samples_of(quarter) == std::vector<std::int32_t>{2500, -2500, 1, -1});

    REQUIRE(gain.set_level(software_level_mute) == ModuleStatus::ok);
    auto muted = little_endian({32767, -32768, 100});
    REQUIRE(gain.apply(pcm16(1U), muted) == ModuleStatus::ok);
    CHECK(samples_of(muted) == std::vector<std::int32_t>{0, 0, 0});
}

TEST_CASE("Big-endian PCM16 is scaled in its own byte order", "[standalone-terminal][standalone-st07c]")
{
    SoftwareGain gain;
    REQUIRE(gain.set_level(5000U) == ModuleStatus::ok);
    std::array<std::byte, 2U> sample{std::byte{0x40}, std::byte{0x00}}; // 0x4000 = 16384, high byte first
    REQUIRE(gain.apply(pcm16(1U, AudioByteOrder::big_endian), sample) == ModuleStatus::ok);
    CHECK(sample[0] == std::byte{0x20});
    CHECK(sample[1] == std::byte{0x00});
}

TEST_CASE("Out-of-range levels and malformed blocks are refused without change", "[standalone-terminal][standalone-st07c]")
{
    SoftwareGain gain;
    REQUIRE(gain.set_level(4000U) == ModuleStatus::ok);
    CHECK(gain.set_level(software_level_unity + 1U) == ModuleStatus::invalid);
    CHECK(gain.level() == 4000U);

    auto odd = little_endian({1000});
    odd.push_back(std::byte{0x01});
    const auto odd_original = odd;
    CHECK(gain.apply(pcm16(1U), odd) == ModuleStatus::invalid);
    CHECK(odd == odd_original);

    auto half_frame = little_endian({1000}); // one sample of a stereo frame
    CHECK(gain.apply(pcm16(2U), half_frame) == ModuleStatus::invalid);
    CHECK(samples_of(half_frame) == std::vector<std::int32_t>{1000});

    auto other = little_endian({1000, 2000});
    auto floating = pcm16(1U);
    floating.encoding = AudioEncoding::ieee_float;
    CHECK(gain.apply(floating, other) == ModuleStatus::invalid);
    auto twenty_four = pcm16(1U);
    twenty_four.valid_bits = 24U;
    CHECK(gain.apply(twenty_four, other) == ModuleStatus::invalid);
    CHECK(samples_of(other) == std::vector<std::int32_t>{1000, 2000});
}

TEST_CASE("A retried block is adjusted once and metered after the level", "[standalone-terminal][standalone-st07c]")
{
    SoftwareGainStage stage;
    REQUIRE(stage.set_level(5000U) == ModuleStatus::ok);
    CHECK_FALSE(stage.meter());
    const AudioSourceStamp source{{1U, 1U}, 7U, 1U};
    AudioBlockInfo block{source, pcm16(1U), 480U, 4U};
    auto bytes = little_endian({20000, -20000, 400, -400});

    REQUIRE(stage.adjust(block, bytes) == ModuleStatus::ok);
    const auto once = bytes;
    CHECK(samples_of(once) == std::vector<std::int32_t>{10000, -10000, 200, -200});
    // The same block again, as a busy submit's retry would present it.
    REQUIRE(stage.adjust(block, bytes) == ModuleStatus::ok);
    CHECK(bytes == once);
    CHECK(stage.adjusted_blocks() == 1U);
    REQUIRE(stage.meter());
    const auto expected = measure_pcm16(block, once);
    CHECK(stage.meter()->peak_dbfs == expected.peak_dbfs);
    CHECK(stage.meter()->rms_dbfs == expected.rms_dbfs);
    CHECK(stage.meter()->end_frame == 484U);

    // The next block, and a block after a source restart, are new.
    block.first_frame = 484U;
    auto next = little_endian({30000});
    block.frames = 1U;
    REQUIRE(stage.adjust(block, next) == ModuleStatus::ok);
    CHECK(samples_of(next) == std::vector<std::int32_t>{15000});
    block.source.epoch = 2U;
    auto restarted = little_endian({30000});
    REQUIRE(stage.adjust(block, restarted) == ModuleStatus::ok);
    CHECK(samples_of(restarted) == std::vector<std::int32_t>{15000});
    CHECK(stage.adjusted_blocks() == 3U);

    stage.reset();
    CHECK_FALSE(stage.meter());
    CHECK(stage.level() == 5000U);
}

} // namespace
} // namespace modem_test
