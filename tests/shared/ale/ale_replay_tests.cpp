/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/replay_input.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>

namespace modem_test
{
using namespace ::modem_app;
using namespace std::chrono_literals;

class ReplayTestClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {}; }
};

class WavePath
{
public:
    WavePath()
    {
        std::error_code error;
        const auto temp = std::filesystem::temp_directory_path(error);
        REQUIRE_FALSE(error);
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = temp / ("modem-ale-replay-" + std::to_string(stamp) + ".wav");
    }

    ~WavePath() noexcept
    {
        std::error_code ignored;
        static_cast<void>(std::filesystem::remove(path, ignored));
    }

    WavePath(const WavePath&) = delete;
    WavePath& operator=(const WavePath&) = delete;
    WavePath(WavePath&&) = delete;
    WavePath& operator=(WavePath&&) = delete;

    std::filesystem::path path{};
};

struct WavFixture
{
    std::uint32_t rate_hz{48'000U};
    std::uint32_t samples{24'000U};
    std::uint16_t channels{1U};
    std::uint16_t bits{16U};
    bool truncate{};
};

static void write_little_endian(std::ofstream& stream, std::uint32_t value, std::size_t width)
{
    constexpr std::uint32_t byte_mask = 0xffU;
    constexpr std::uint32_t bits_per_byte = 8U;
    for (std::size_t byte = 0U; byte < width; ++byte)
    {
        stream.put(std::bit_cast<char>(static_cast<unsigned char>(value & byte_mask)));
        value >>= bits_per_byte;
    }
}

static void write_wav(const std::filesystem::path& path, WavFixture fixture)
{
    constexpr std::uint32_t word_bytes = 2U;
    constexpr std::uint32_t dword_bytes = 4U;
    // Include a padded odd-length RIFF chunk ahead of data.
    constexpr std::uint32_t riff_overhead = 46U;
    const auto data_bytes = fixture.samples * word_bytes;
    std::ofstream stream{path, std::ios::binary | std::ios::trunc};
    REQUIRE(stream.is_open());
    stream.write("RIFF", dword_bytes);
    write_little_endian(stream, riff_overhead + data_bytes, dword_bytes);
    stream.write("WAVEfmt ", 2U * dword_bytes);
    write_little_endian(stream, 16U, dword_bytes);
    write_little_endian(stream, 1U, word_bytes);
    write_little_endian(stream, fixture.channels, word_bytes);
    write_little_endian(stream, fixture.rate_hz, dword_bytes);
    write_little_endian(stream, fixture.rate_hz * word_bytes, dword_bytes);
    write_little_endian(stream, word_bytes, word_bytes);
    write_little_endian(stream, fixture.bits, word_bytes);
    stream.write("JUNK", dword_bytes);
    write_little_endian(stream, 1U, dword_bytes);
    stream.put('X');
    stream.put('\0');
    stream.write("data", dword_bytes);
    write_little_endian(stream, data_bytes, dword_bytes);

    const std::array<char, 128U> silence{};
    const auto bytes_to_write = fixture.truncate ? data_bytes / 2U : data_bytes;
    for (std::size_t written = 0U; written < bytes_to_write;)
    {
        const auto block = std::min(silence.size(), bytes_to_write - written);
        stream.write(silence.data(), static_cast<std::streamsize>(block));
        written += block;
    }
    stream.close();
    REQUIRE(stream.good());
}

[[nodiscard]] static AleReplaySnapshot wait_for_eof_or_failure(const AleReplayInput& input) noexcept
{
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    auto snapshot = input.replay_snapshot();
    while (snapshot.phase == AleReplayPhase::running && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(2ms);
        snapshot = input.replay_snapshot();
    }
    return snapshot;
}

TEST_CASE("ALE WAV replay pauses without losing samples and distinguishes EOF from cancellation", "[ale-terminal][ale-p02]")
{
    WavePath wave;
    const WavFixture fixture;
    write_wav(wave.path, fixture);
    AleReplayInput input;
    const ReplayTestClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(input.set_file(wave.path).is_ok());
    REQUIRE(service.apply_profile({"NORTH", AleSourceKind::replay, "pause.wav", "recorded"}).has_value());
    const auto first = service.start(1U);
    REQUIRE(first.has_value());
    CHECK(service.snapshot().session.phase == HostSessionPhase::active);
    REQUIRE(input.set_paused(true).is_ok());
    std::this_thread::sleep_for(25ms);
    const auto paused = input.replay_snapshot();
    std::this_thread::sleep_for(25ms);
    CHECK(input.replay_snapshot().phase == AleReplayPhase::paused);
    CHECK(input.replay_snapshot().processed_samples == paused.processed_samples);
    CHECK(input.set_file(wave.path).code == StatusCode::busy);
    REQUIRE(input.set_paused(false).is_ok());
    const auto eof = wait_for_eof_or_failure(input);
    CHECK(eof.phase == AleReplayPhase::eof);
    CHECK(eof.processed_samples == fixture.samples);
    CHECK(eof.total_samples == fixture.samples);
    CHECK(eof.sample_rate_hz == fixture.rate_hz);
    CHECK_FALSE(service.can_destroy());
    REQUIRE(service.stop({first.value().session, 2U}).has_value());
    CHECK(service.can_destroy());
    CHECK(input.replay_snapshot().phase == AleReplayPhase::eof);

    const auto second = service.start(1U);
    REQUIRE(second.has_value());
    CHECK(second.value().session != first.value().session);
    REQUIRE(input.set_paused(true).is_ok());
    REQUIRE(service.stop({second.value().session, 2U}).has_value());
    CHECK(input.replay_snapshot().phase == AleReplayPhase::cancelled);
    CHECK(input.replay_snapshot().processed_samples < fixture.samples);
    CHECK(service.can_destroy());
}

TEST_CASE("ALE WAV replay rejects truncated and unsupported recordings during Start", "[ale-terminal][ale-p02]")
{
    WavePath wave;
    WavFixture invalid;
    SECTION("Empty data")
    {
        invalid.samples = 0U;
    }
    SECTION("Truncated data")
    {
        invalid.truncate = true;
    }
    SECTION("Unsupported sample rate")
    {
        invalid.rate_hz = 44'100U;
    }
    SECTION("Unsupported sample representation")
    {
        invalid.bits = 24U;
    }
    SECTION("Unsupported channel layout")
    {
        invalid.channels = 2U;
    }
    write_wav(wave.path, invalid);

    AleReplayInput input;
    const ReplayTestClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(input.set_file(wave.path, AleReplayPacing::accelerated).is_ok());
    REQUIRE(service.apply_profile({"NORTH", AleSourceKind::replay, "bad.wav", "recorded"}).has_value());
    const auto start = service.start(1U);
    REQUIRE(start.has_value());
    CHECK(service.can_destroy());
    const auto replay = input.replay_snapshot();
    CHECK(replay.phase == AleReplayPhase::faulted);
    CHECK(replay.processed_samples == 0U);
    CHECK_FALSE(replay.error.is_ok());
    const auto admission = service.poll_control_event();
    REQUIRE(admission.has_value());
    CHECK(admission.value().event.kind == HostSessionEventKind::admitted);
    const auto failure = service.poll_control_event();
    REQUIRE(failure.has_value());
    CHECK(failure.value().event.kind == HostSessionEventKind::failed);
    CHECK(failure.value().event.token == start.value());
}

TEST_CASE("ALE WAV input reports a read error if the recording shrinks after open", "[ale-terminal][ale-p02]")
{
    WavePath wave;
    const WavFixture fixture;
    write_wav(wave.path, fixture);
    VectorFileSource reader;
    const auto opened = reader.open_mono_wav(wave.path, fixture.rate_hz);
    REQUIRE(opened.has_value());
    CHECK(opened.value().sample_count == fixture.samples);

    std::error_code error;
    constexpr std::uintmax_t header_size = 54U;
    std::filesystem::resize_file(wave.path, header_size, error);
    REQUIRE_FALSE(error);
    std::array<float, AleReceiveDecoder::maximum_input_samples> samples{};
    CHECK(reader.read(samples).error().code == StatusCode::io_error);
    CHECK(reader.close().is_ok());
}

} // namespace modem_test
