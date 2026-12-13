/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07B Recording: the provider over an in-memory file seam. Byte and header
// fidelity, exclusive creation, Stop/flush failure and the accurate committed
// count are the review-required cases; no test touches a real disk fault or
// device.
#include "recording_io.hpp"
#include "recording_module.hpp"
#include "wav_format.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{

using modem_app::terminal::AudioBitAlignment;
using modem_app::terminal::AudioBlockInfo;
using modem_app::terminal::AudioEncoding;
using modem_app::terminal::AudioFormat;
using modem_app::terminal::AudioSourceStamp;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::RecordingProgress;
using modem_modules::RecordingModule;

namespace wav = modem_modules::wav;

#if defined(_WIN32)
constexpr std::string_view fixture_destination = "C:/rec/test.wav";
#else
constexpr std::string_view fixture_destination = "/rec/test.wav";
#endif

// In-memory file: exclusive creation, sequential writes, patches, injectable
// existing-file, write-failure and flush-failure outcomes.
class FakeRecordingIo final : public modem_modules::RecordingIo
{
public:
    [[nodiscard]] modem_modules::Status create_exclusive(const char* path) noexcept override
    {
        ++creations;
        last_path = path;

        if (exists)
        {
            return {::modem::common::StatusCode::unavailable, "fake file already exists"};
        }

        open = true;
        return modem_modules::Status::success();
    }

    [[nodiscard]] bool is_open() const noexcept override { return open; }

    [[nodiscard]] modem_modules::Result<std::size_t> write_sequential(std::span<const std::byte> bytes) noexcept override
    {
        // A held writer models a stalled disk: the worker sits here while the
        // host's drain keeps answering busy, never blocked.
        while (hold_writes.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }

        if (!open)
        {
            return modem_modules::Status{::modem::common::StatusCode::unavailable, "fake file is not open"};
        }

        std::size_t accepted = bytes.size();

        // A limited fake disk accepts a successful PARTIAL prefix before it
        // cuts off, exactly like a filling volume.
        if (fail_after_bytes != 0U && file.size() + bytes.size() > fail_after_bytes)
        {
            accepted = fail_after_bytes > file.size() ? fail_after_bytes - file.size() : 0U;

            if (accepted == 0U)
            {
                return modem_modules::Status{::modem::common::StatusCode::io_error, "fake write failed"};
            }
        }

        file.insert(file.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(accepted));
        return accepted;
    }

    [[nodiscard]] modem_modules::Status patch(std::uint64_t offset, std::span<const std::byte> bytes) noexcept override
    {
        // The stalled-disk gate also parks finalize attempts, so the
        // retry-path nonblocking requirement is provable.
        while (hold_writes.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }

        if (!open || offset + bytes.size() > file.size())
        {
            return {::modem::common::StatusCode::io_error, "fake patch out of range"};
        }

        std::memcpy(file.data() + offset, bytes.data(), bytes.size());
        return modem_modules::Status::success();
    }

    [[nodiscard]] modem_modules::Status flush() noexcept override
    {
        if (reject_flushes_remaining != 0U)
        {
            --reject_flushes_remaining;
            ++rejected_flushes;
            return {::modem::common::StatusCode::io_error, "fake flush rejected"};
        }

        return modem_modules::Status::success();
    }

    [[nodiscard]] modem_modules::Status close() noexcept override
    {
        open = false;
        ++closes;
        return modem_modules::Status::success();
    }

    [[nodiscard]] std::uint32_t read_u32(std::size_t offset) const noexcept
    {
        std::uint32_t value = 0U;

        for (unsigned byte = 0U; byte < 4U; ++byte)
        {
            value |= static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(file[offset + byte])) << (byte * 8U);
        }

        return value;
    }

    std::vector<std::byte> file{};
    std::string last_path{};
    std::atomic<bool> hold_writes{};
    std::size_t fail_after_bytes{};
    bool exists{};
    bool open{};
    unsigned reject_flushes_remaining{};
    unsigned creations{};
    unsigned closes{};
    unsigned rejected_flushes{};
};

// Drain is deliberately nonblocking: it answers busy while the worker still
// writes or finalizes. The fixtures settle it with a bounded poll.
[[nodiscard]] ModuleStatus drain_settled(RecordingModule& module)
{
    ModuleStatus result = ModuleStatus::busy;

    for (unsigned attempt = 0U; attempt < 4000U && result == ModuleStatus::busy; ++attempt)
    {
        result = module.drain();

        if (result == ModuleStatus::busy)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }

    return result;
}

[[nodiscard]] AudioFormat pcm16_stereo()
{
    AudioFormat format{};
    format.sample_rate_hz = 48000U;
    format.encoding = AudioEncoding::signed_pcm;
    format.container_bits = 16U;
    format.valid_bits = 16U;
    format.channels = 2U;
    format.channel_order = {modem_app::terminal::AudioChannel::front_left, modem_app::terminal::AudioChannel::front_right};
    return format;
}

[[nodiscard]] AudioSourceStamp stamp()
{
    return {.session = {1U, 1U}, .source = 7U, .epoch = 2U};
}

[[nodiscard]] AudioBlockInfo block_info(const AudioFormat& format, std::uint64_t first_frame, std::uint32_t frames)
{
    AudioBlockInfo info{};
    info.source = stamp();
    info.format = format;
    info.first_frame = first_frame;
    info.frames = frames;
    return info;
}

TEST_CASE("unsupported representations are refused at configure", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    RecordingModule module{io};

    auto big_endian = pcm16_stereo();
    big_endian.byte_order = modem_app::terminal::AudioByteOrder::big_endian;
    CHECK(module.configure(fixture_destination, stamp(), big_endian) == ModuleStatus::unsupported);

    auto unsigned_pcm = pcm16_stereo();
    unsigned_pcm.encoding = AudioEncoding::unsigned_pcm;
    CHECK(module.configure(fixture_destination, stamp(), unsigned_pcm) == ModuleStatus::unsupported);

    auto lsb_padded = pcm16_stereo();
    lsb_padded.container_bits = 32U;
    lsb_padded.valid_bits = 24U;
    lsb_padded.bit_alignment = AudioBitAlignment::least_significant;
    CHECK(module.configure(fixture_destination, stamp(), lsb_padded) == ModuleStatus::unsupported); // WAV pads MSB-justified

    CHECK(module.configure("relative.wav", stamp(), pcm16_stereo()) == ModuleStatus::invalid);
    AudioSourceStamp zero{};
    CHECK(module.configure(fixture_destination, zero, pcm16_stereo()) == ModuleStatus::invalid);

    REQUIRE(module.configure(fixture_destination, stamp(), pcm16_stereo()) == ModuleStatus::ok);
    CHECK(io.creations == 0U); // inert: nothing exists yet
}

TEST_CASE("headers say exactly what the format is", "[standalone-terminal][standalone-recording]")
{
    // Classic integer PCM: 44 bytes, tag 1, no fact chunk.
    const auto classic = wav::build_header(pcm16_stereo());
    CHECK(classic.size == 44U);
    CHECK(classic.fact_frames_offset == 0U);
    CHECK(std::to_integer<std::uint8_t>(classic.bytes[20]) == 0x01U);
    CHECK(std::to_integer<std::uint8_t>(classic.bytes[22]) == 2U); // channels

    // Float carries the fact chunk and tag 3.
    auto float_mono = pcm16_stereo();
    float_mono.encoding = AudioEncoding::ieee_float;
    float_mono.container_bits = 32U;
    float_mono.valid_bits = 32U;
    float_mono.channels = 1U;
    float_mono.channel_order = {modem_app::terminal::AudioChannel::mono};
    const auto with_fact = wav::build_header(float_mono);
    CHECK(std::to_integer<std::uint8_t>(with_fact.bytes[20]) == 0x03U);
    CHECK(with_fact.fact_frames_offset != 0U);

    // Padded 24-in-32 goes extensible: tag FFFE and the valid-bits field.
    auto padded = pcm16_stereo();
    padded.container_bits = 32U;
    padded.valid_bits = 24U;
    padded.bit_alignment = AudioBitAlignment::most_significant;
    const auto extensible = wav::build_header(padded);
    CHECK(std::to_integer<std::uint8_t>(extensible.bytes[20]) == 0xFEU);
    CHECK(std::to_integer<std::uint8_t>(extensible.bytes[21]) == 0xFFU);
    CHECK(std::to_integer<std::uint8_t>(extensible.bytes[38]) == 24U); // wValidBitsPerSample
    CHECK(extensible.fact_frames_offset != 0U);
}

TEST_CASE("a finished recording preserves every byte and tells the truth in its header", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    RecordingModule module{io};
    const auto format = pcm16_stereo();
    REQUIRE(module.configure(fixture_destination, stamp(), format) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);
    CHECK(io.last_path == fixture_destination);

    // Two contiguous raw blocks, a recognizable ramp.
    std::vector<std::byte> first(480U * 4U);
    std::vector<std::byte> second(480U * 4U);

    for (std::size_t index = 0U; index < first.size(); ++index)
    {
        first[index] = static_cast<std::byte>(index % 251U);
        second[index] = static_cast<std::byte>((index * 7U) % 249U);
    }

    REQUIRE(module.submit(block_info(format, 0U, 480U), first) == ModuleStatus::ok);
    REQUIRE(module.submit(block_info(format, 480U, 480U), second) == ModuleStatus::ok);

    // Non-contiguous, wrong-stamp and wrong-format blocks are refused whole.
    CHECK(module.submit(block_info(format, 2000U, 480U), first) == ModuleStatus::invalid);
    auto stale = block_info(format, 960U, 480U);
    stale.source.epoch = 9U;
    CHECK(module.submit(stale, first) == ModuleStatus::invalid);
    auto wrong_format = block_info(format, 960U, 480U);
    wrong_format.format.sample_rate_hz = 8000U;
    CHECK(module.submit(wrong_format, first) == ModuleStatus::invalid);

    REQUIRE(module.request_stop() == ModuleStatus::ok);
    CHECK(module.submit(block_info(format, 960U, 480U), first) == ModuleStatus::invalid); // admission closed
    REQUIRE(drain_settled(module) == ModuleStatus::ok);

    const RecordingProgress progress = module.progress();
    CHECK(progress.committed_frames == 960U);
    CHECK(progress.fault == ModuleStatus::ok);

    // Byte fidelity: payload exactly as submitted, right after the header.
    const auto header = wav::build_header(format);
    REQUIRE(io.file.size() == header.size + first.size() + second.size());
    CHECK(std::memcmp(io.file.data() + header.size, first.data(), first.size()) == 0);
    CHECK(std::memcmp(io.file.data() + header.size + first.size(), second.data(), second.size()) == 0);

    // Header truth: RIFF and data sizes match the committed prefix.
    CHECK(io.read_u32(header.riff_size_offset) == wav::riff_size(header.size, 960U * 4U));
    CHECK(io.read_u32(header.data_size_offset) == 960U * 4U);
    CHECK(io.closes == 1U);
    CHECK(module.drain() == ModuleStatus::ok); // idempotent
}

TEST_CASE("Start never replaces an existing file", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    io.exists = true;
    RecordingModule module{io};
    REQUIRE(module.configure(fixture_destination, stamp(), pcm16_stereo()) == ModuleStatus::ok);
    CHECK(module.start() == ModuleStatus::unavailable);
    CHECK(io.file.empty());
}

TEST_CASE("a write failure latches the fault with the accurate committed count", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    const auto format = pcm16_stereo();
    const auto header = wav::build_header(format);
    io.fail_after_bytes = header.size + 480U * 4U; // the second block cannot fit
    RecordingModule module{io};
    REQUIRE(module.configure(fixture_destination, stamp(), format) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    std::vector<std::byte> payload(480U * 4U, std::byte{0x5A});
    REQUIRE(module.submit(block_info(format, 0U, 480U), payload) == ModuleStatus::ok);
    REQUIRE(module.submit(block_info(format, 480U, 480U), payload) == ModuleStatus::ok);

    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(module) == ModuleStatus::ok); // the accepted prefix finalizes

    const RecordingProgress progress = module.progress();
    CHECK(progress.fault == ModuleStatus::failed); // the loss is visible
    CHECK(progress.committed_frames == 480U);      // exactly what reached the file
    CHECK(io.read_u32(header.data_size_offset) == 480U * 4U);
    CHECK(module.diagnostic().text[0] != '\0'); // the synchronized snapshot names the failure
}

TEST_CASE("a partial write keeps every whole frame that reached the file", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    const auto format = pcm16_stereo();
    const auto header = wav::build_header(format);
    io.fail_after_bytes = header.size + 480U * 4U + 240U * 4U; // half of the second block lands
    RecordingModule module{io};
    REQUIRE(module.configure(fixture_destination, stamp(), format) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    std::vector<std::byte> payload(480U * 4U, std::byte{0x7E});
    REQUIRE(module.submit(block_info(format, 0U, 480U), payload) == ModuleStatus::ok);
    REQUIRE(module.submit(block_info(format, 480U, 480U), payload) == ModuleStatus::ok);
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(module) == ModuleStatus::ok);

    const RecordingProgress progress = module.progress();
    CHECK(progress.fault == ModuleStatus::failed);
    CHECK(progress.committed_frames == 720U); // 480 + the 240 whole frames that landed
    CHECK(io.read_u32(header.data_size_offset) == 720U * 4U);
}

TEST_CASE("odd data lengths carry the RIFF pad outside the data size", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    AudioFormat packed24{};
    packed24.sample_rate_hz = 48000U;
    packed24.encoding = AudioEncoding::signed_pcm;
    packed24.container_bits = 24U;
    packed24.valid_bits = 24U;
    packed24.channels = 1U;
    packed24.channel_order = {modem_app::terminal::AudioChannel::mono};
    RecordingModule module{io};
    REQUIRE(module.configure(fixture_destination, stamp(), packed24) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    std::vector<std::byte> payload(5U * 3U, std::byte{0x21}); // five packed frames: odd byte count
    auto info = block_info(packed24, 0U, 5U);
    REQUIRE(module.submit(info, payload) == ModuleStatus::ok);
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(drain_settled(module) == ModuleStatus::ok);

    const auto header = wav::build_header(packed24);
    REQUIRE(io.file.size() == header.size + 15U + 1U); // one zero pad byte after the data
    CHECK(std::to_integer<std::uint8_t>(io.file.back()) == 0U);
    CHECK(io.read_u32(header.data_size_offset) == 15U);                              // the pad is OUTSIDE the data size
    CHECK(io.read_u32(header.riff_size_offset) == wav::riff_size(header.size, 15U)); // and INSIDE the RIFF size
    CHECK(module.progress().committed_frames == 5U);
}

TEST_CASE("channel masks say the declared order or nothing", "[standalone-terminal][standalone-recording]")
{
    using modem_app::terminal::AudioChannel;
    auto format = pcm16_stereo();
    CHECK(wav::channel_mask(format).value() == 0x3U); // FL|FR

    AudioFormat eight = format;
    eight.channels = 8U;
    eight.channel_order = {AudioChannel::front_left, AudioChannel::front_right, AudioChannel::front_center, AudioChannel::low_frequency,
                           AudioChannel::back_left,  AudioChannel::back_right,  AudioChannel::side_left,    AudioChannel::side_right};
    CHECK(wav::channel_mask(eight).value() == 0x63FU); // the true 7.1 mask, never (1<<8)-1

    AudioFormat unpositioned = format;
    unpositioned.channels = 4U;
    unpositioned.channel_order = {};
    CHECK(wav::channel_mask(unpositioned).value() == 0U); // unpositioned is truthful
    CHECK(wav::writable(unpositioned));

    AudioFormat mixed = format;
    mixed.channel_order = {AudioChannel::front_left, AudioChannel::unspecified};
    CHECK_FALSE(wav::channel_mask(mixed).has_value()); // mixed cannot be said truthfully
    CHECK_FALSE(wav::writable(mixed));

    AudioFormat duplicated = format;
    duplicated.channel_order = {AudioChannel::front_left, AudioChannel::front_left};
    CHECK_FALSE(wav::writable(duplicated)); // never relabeled or reordered
}

TEST_CASE("drain answers busy on a stalled disk and completes after release", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    const auto format = pcm16_stereo();
    RecordingModule module{io};
    REQUIRE(module.configure(fixture_destination, stamp(), format) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    io.hold_writes.store(true); // the disk stalls AFTER the header landed
    std::vector<std::byte> payload(480U * 4U, std::byte{0x44});
    REQUIRE(module.submit(block_info(format, 0U, 480U), payload) == ModuleStatus::ok);
    REQUIRE(module.request_stop() == ModuleStatus::ok);

    // The worker is parked in the write: drain must answer busy PROMPTLY,
    // never join into the stall - the host's bounded retries stay bounded.
    CHECK(module.drain() == ModuleStatus::busy);
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
    CHECK(module.drain() == ModuleStatus::busy);

    io.hold_writes.store(false); // the disk recovers
    REQUIRE(drain_settled(module) == ModuleStatus::ok);
    CHECK(module.progress().committed_frames == 480U);
    CHECK(module.progress().fault == ModuleStatus::ok);
    CHECK(io.closes == 1U);
}

TEST_CASE("the finalize RETRY is scheduled off the host and stays busy through a stall", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    const auto format = pcm16_stereo();
    const auto header = wav::build_header(format);
    io.fail_after_bytes = header.size + 480U * 4U; // the second block's write faults the worker
    RecordingModule module{io};
    REQUIRE(module.configure(fixture_destination, stamp(), format) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);
    std::vector<std::byte> payload(480U * 4U, std::byte{0x19});
    REQUIRE(module.submit(block_info(format, 0U, 480U), payload) == ModuleStatus::ok);
    REQUIRE(module.submit(block_info(format, 480U, 480U), payload) == ModuleStatus::ok);

    // Wait for the fault: the worker quiesces WITHOUT finalizing.
    for (unsigned attempt = 0U; attempt < 2000U && module.progress().fault != ModuleStatus::failed; ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }

    REQUIRE(module.progress().fault == ModuleStatus::failed);
    REQUIRE(module.request_stop() == ModuleStatus::ok);

    // The disk stalls exactly when the RETRY finalize runs: drain schedules
    // the attempt on its own worker and answers busy, never blocking.
    io.hold_writes.store(true);
    CHECK(module.drain() == ModuleStatus::busy); // schedules the attempt
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
    CHECK(module.drain() == ModuleStatus::busy); // still parked in the stall

    io.hold_writes.store(false);
    REQUIRE(drain_settled(module) == ModuleStatus::ok); // the attempt completes and retires
    CHECK(module.progress().committed_frames == 480U);
    CHECK(io.read_u32(header.data_size_offset) == 480U * 4U);
}

TEST_CASE("masks imply ascending order and classic carries only its convention", "[standalone-terminal][standalone-recording]")
{
    using modem_app::terminal::AudioChannel;

    // WAV's mask denotes ascending speaker order: a reversed layout cannot be
    // said without reordering samples, so it is refused.
    AudioFormat reversed = pcm16_stereo();
    reversed.channel_order = {AudioChannel::front_right, AudioChannel::front_left};
    CHECK_FALSE(wav::channel_mask(reversed).has_value());
    CHECK_FALSE(wav::writable(reversed));

    // Classic fmt carries exactly its convention; unpositioned stereo goes
    // extensible with the truthful mask 0 instead of classic's implied FL/FR.
    CHECK_FALSE(wav::needs_extensible(pcm16_stereo()));
    AudioFormat unpositioned = pcm16_stereo();
    unpositioned.channel_order = {};
    CHECK(wav::needs_extensible(unpositioned));
    const auto header = wav::build_header(unpositioned);
    CHECK(std::to_integer<std::uint8_t>(header.bytes[20]) == 0xFEU); // extensible
    const bool mask_zero = header.bytes[40] == std::byte{} && header.bytes[41] == std::byte{} && header.bytes[42] == std::byte{} && header.bytes[43] == std::byte{};
    CHECK(mask_zero); // the truthful unpositioned mask

    AudioFormat center = pcm16_stereo();
    center.channels = 1U;
    center.channel_order = {AudioChannel::front_center};
    CHECK_FALSE(wav::needs_extensible(center)); // classic mono convention
}

TEST_CASE("the production file seam opens UTF-8 paths exclusively", "[standalone-terminal][standalone-recording]")
{
    const modem_system_test::ScratchDirectory scratch{"recording UTF-8"};
    const auto path = scratch.path() / std::filesystem::path{u8"st07b-rec-\u00fc\u00f1\u012b.wav"};
    const auto utf8 = path.u8string();
    const std::string narrow{reinterpret_cast<const char*>(utf8.data()), utf8.size()};
    std::error_code ignored{};

    modem_modules::CrtRecordingIo io{};
    REQUIRE(io.create_exclusive(narrow.c_str()).is_ok());
    const std::array<std::byte, 4U> bytes{std::byte{'R'}, std::byte{'I'}, std::byte{'F'}, std::byte{'F'}};
    const auto written = io.write_sequential(bytes);
    REQUIRE(written);
    CHECK(written.value() == bytes.size());
    REQUIRE(io.close().is_ok());
    CHECK(std::filesystem::exists(path, ignored));

    modem_modules::CrtRecordingIo second{};
    CHECK_FALSE(second.create_exclusive(narrow.c_str()).is_ok()); // exclusive: never replaced
}

TEST_CASE("a rejected flush keeps drain retryable with everything retained", "[standalone-terminal][standalone-recording]")
{
    FakeRecordingIo io{};
    io.reject_flushes_remaining = 2U; // the worker finalize and the first drain retry both fail
    const auto format = pcm16_stereo();
    RecordingModule module{io};
    REQUIRE(module.configure(fixture_destination, stamp(), format) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);
    std::vector<std::byte> payload(480U * 4U, std::byte{0x11});
    REQUIRE(module.submit(block_info(format, 0U, 480U), payload) == ModuleStatus::ok);
    REQUIRE(module.request_stop() == ModuleStatus::ok);

    CHECK(drain_settled(module) == ModuleStatus::failed); // flush failure is a checked failure
    CHECK(io.rejected_flushes == 2U);                     // the worker finalize and the drain retry each failed once
    CHECK(module.progress().fault == ModuleStatus::failed);
    CHECK(io.open); // retained for retry, nothing abandoned

    REQUIRE(drain_settled(module) == ModuleStatus::ok); // the retry finalizes
    CHECK(module.progress().committed_frames == 480U);
    CHECK(io.closes == 1U);
}

} // namespace
