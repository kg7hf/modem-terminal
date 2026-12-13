/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_settings_store.hpp"
#include "operator_controller.hpp"
#include "recording_collection.hpp"
#include "recording_settings_store.hpp"

#include "platform/file_io.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <thread>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;
using namespace std::chrono_literals;

AudioDeviceId device_id(std::string_view name)
{
    AudioDeviceId id;
    std::ranges::copy(name, id.value.begin());
    return id;
}

std::vector<std::byte> read_pcm16(const std::filesystem::path& path, std::uint32_t rate, std::size_t frames)
{
    modem_app::VectorFileSource file{};
    const auto opened = file.open_mono_wav(path, rate);
    REQUIRE(opened);
    REQUIRE(opened.value().sample_count == frames);
    std::vector<std::byte> bytes(frames * 2U);
    const auto read = file.read_mono_wav_pcm16(bytes);
    REQUIRE(read);
    CHECK(read.value() == frames);
    REQUIRE(file.close().is_ok());
    return bytes;
}

std::string read_text(const std::filesystem::path& path)
{
    const std::ifstream file{path, std::ios::binary};
    REQUIRE(file);
    return {std::istreambuf_iterator<char>{file.rdbuf()}, std::istreambuf_iterator<char>{}};
}

void stop_collection(RecordingCollection& collection)
{
    auto status = collection.stop(false);
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (status == ModuleStatus::busy && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(1ms);
        status = collection.stop(false);
    }
    REQUIRE(status == ModuleStatus::ok);
    REQUIRE_FALSE(collection.active());
}

TEST_CASE("Recording subscribes to independent RX and accepted TX WAV streams", "[standalone-terminal][recording-directions]")
{
    const modem_system_test::ScratchDirectory scratch{"standalone recording directions"};
    const std::filesystem::path native_library{TERMINAL_NATIVE_AUDIO_TEST_LIBRARY};
    const std::filesystem::path recorder_library{TERMINAL_RECORDING_TEST_LIBRARY};
    ModuleRegistry registry;
    NativeAudioSession audio{registry, native_library};
    RecordingCollection collection{registry, audio, recorder_library};
    auto rx_format = replay_pcm16_format;
    rx_format.sample_rate_hz = 8000U;
    auto monitor_format = replay_pcm16_format;
    monitor_format.channels = 2U;
    monitor_format.channel_order = {AudioChannel::front_left, AudioChannel::front_right};
    REQUIRE(audio.start({.capture = AudioEndpointSelection{device_id("1|fake-input-b"), rx_format},
                         .playback = AudioEndpointSelection{device_id("0|fake-output"), replay_pcm16_format},
                         .monitor = AudioEndpointSelection{device_id("1|fake-output-b"), monitor_format}}) == ModuleStatus::ok);
    const auto observer = audio.subscriptions().attach();
    REQUIRE(observer);

    unsigned session = 0U;
    for (const auto direction : {RecordingDirection::rx, RecordingDirection::tx, RecordingDirection::both})
    {
        ++session;
        const auto rx_path = scratch.path() / ("RX " + std::to_string(session) + ".wav");
        const auto tx_path = scratch.path() / ("TX " + std::to_string(session) + ".wav");
        collection.start({.direction = direction, .rx_source = audio.input().source, .tx_stream = audio.endpoints().playback_stream, .rx_path = rx_path, .tx_path = tx_path}, &audio.subscriptions(),
                         audio.input(), replay_pcm16_format);
        if (records_rx(direction))
        {
            REQUIRE(collection.rx().state == AudioRecordingState::recording);
        }
        if (records_tx(direction))
        {
            REQUIRE(collection.tx().state == AudioRecordingState::recording);
        }

        REQUIRE(audio.step() == ModuleStatus::ok);
        std::array<std::byte, 160U> raw_capture{};
        const auto read = audio.subscriptions().take(*observer, raw_capture);
        REQUIRE(read);
        REQUIRE(std::holds_alternative<AudioBlockInfo>(*read));
        collection.step_rx();

        const auto playback = audio.begin_playback(audio.endpoints().playback_stream);
        const auto monitor = audio.begin_playback(audio.endpoints().monitor_stream);
        REQUIRE(playback);
        REQUIRE(monitor);
        REQUIRE(audio.set_output_level(5000U) == ModuleStatus::ok);
        static constexpr std::array modem_samples{std::byte{0x00}, std::byte{0x40}, std::byte{0x00}, std::byte{0xC0}};
        static constexpr std::array monitor_samples{std::byte{0x99}, std::byte{0x00}, std::byte{0x88}, std::byte{0x00}};
        REQUIRE(audio.submit_playback(*playback, 0U, modem_samples) == ModuleStatus::ok);
        REQUIRE(audio.submit_playback(*monitor, 0U, monitor_samples) == ModuleStatus::ok);
        collection.step_tx();
        REQUIRE(audio.finish_playback(*playback, 2U) == ModuleStatus::ok);
        const auto played = audio.playback_progress(*playback);
        REQUIRE(played);
        REQUIRE(played->phase == AudioPlaybackPhase::played);
        REQUIRE(audio.abort_playback(*monitor) == ModuleStatus::ok);

        const auto aborted = audio.begin_playback(audio.endpoints().playback_stream);
        REQUIRE(aborted);
        REQUIRE(audio.set_output_level(10000U) == ModuleStatus::ok);
        REQUIRE(audio.submit_playback(*aborted, 0U, modem_samples) == ModuleStatus::ok);
        REQUIRE(audio.abort_playback(*aborted) == ModuleStatus::ok);
        // The final accepted TX copy is still at the Audio subscription
        // when Stop freezes it. It has to reach the writer before detach.
        stop_collection(collection);

        if (records_rx(direction))
        {
            CHECK(collection.rx().state == AudioRecordingState::complete);
            CHECK(collection.rx().format == rx_format);
            CHECK(std::ranges::equal(read_pcm16(rx_path, 8000U, 80U), raw_capture));
        }
        else
        {
            CHECK_FALSE(std::filesystem::exists(rx_path));
        }
        if (records_tx(direction))
        {
            CHECK(collection.tx().state == AudioRecordingState::complete);
            CHECK(collection.tx().format == replay_pcm16_format);
            static constexpr std::array expected{std::byte{0x00}, std::byte{0x20}, std::byte{0x00}, std::byte{0xE0}, std::byte{0x00}, std::byte{0x40}, std::byte{0x00}, std::byte{0xC0}};
            CHECK(std::ranges::equal(read_pcm16(tx_path, 48000U, 4U), expected));
            REQUIRE(collection.timing_path());
            const auto timing = read_text(*collection.timing_path());
            CHECK(timing.contains("audio_reported_played"));
            CHECK(timing.contains(",aborted,"));
            CHECK(timing.contains(",48000,1,16,16,4"));
            CHECK(timing.contains(",8000,1,16,16,80") == records_rx(direction));
            CHECK(timing.find("tx_burst," + std::to_string(playback->stream) + "," + std::to_string(playback->request) + ",0,0,2,2,") != std::string::npos);
            CHECK(timing.find("tx_burst," + std::to_string(aborted->stream) + "," + std::to_string(aborted->request) + ",0,2,2,2,") != std::string::npos);
        }
        else
        {
            CHECK_FALSE(std::filesystem::exists(tx_path));
            CHECK_FALSE(collection.timing_path());
        }
        CHECK(audio.input().phase == AudioStreamPhase::running);
        CHECK(audio.endpoints().actual_playback.has_value());
    }

    // Exclusive create failure on one path must preserve the other track
    // and must not take ownership of modem playback.
    const auto existing = scratch.path() / "RX 1.wav";
    const auto replacement_rx = scratch.path() / "RX isolation.wav";
    collection.start({.direction = RecordingDirection::both, .rx_source = audio.input().source, .tx_stream = audio.endpoints().playback_stream, .rx_path = replacement_rx, .tx_path = existing},
                     &audio.subscriptions(), audio.input(), replay_pcm16_format);
    REQUIRE(collection.rx().state == AudioRecordingState::recording);
    const auto output = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE(output);
    REQUIRE(audio.abort_playback(*output) == ModuleStatus::ok);
    REQUIRE(audio.step() == ModuleStatus::ok);
    collection.step_rx();
    stop_collection(collection);
    CHECK(collection.rx().state == AudioRecordingState::complete);
    CHECK(collection.tx().state == AudioRecordingState::faulted);
    CHECK(collection.rx().committed_frames == 80U);
    CHECK(read_pcm16(existing, 8000U, 80U).size() == 160U);
    REQUIRE(audio.stop() == ModuleStatus::ok);

    // The Audio host already supports mounting only modem output. TX
    // Recording has no dependency on a capture source or subscriber.
    REQUIRE(audio.start({.playback = AudioEndpointSelection{device_id("0|fake-output"), replay_pcm16_format}}) == ModuleStatus::ok);
    CHECK_FALSE(audio.input().actual_format);
    const auto output_only_path = scratch.path() / "TX only device.wav";
    collection.start({.direction = RecordingDirection::tx, .tx_stream = audio.endpoints().playback_stream, .tx_path = output_only_path}, nullptr, audio.input(), replay_pcm16_format);
    const auto output_only = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE(output_only);
    const std::array mono{std::byte{0x3A}, std::byte{0x12}};
    REQUIRE(audio.submit_playback(*output_only, 0U, mono) == ModuleStatus::ok);
    stop_collection(collection);
    CHECK(std::ranges::equal(read_pcm16(output_only_path, 48000U, 1U), mono));
    REQUIRE(audio.finish_playback(*output_only, 1U) == ModuleStatus::ok);
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("Recording restores a remembered direction without starting", "[standalone-terminal][recording-directions]")
{
    const modem_system_test::ScratchDirectory scratch{"standalone recording preference"};
    const auto settings = scratch.path() / "settings" / "recording-v1.conf";
    const OperatorProviders providers{.audio = {}, .ale = {}, .recording_settings = settings};
    CHECK(load_recording_direction(settings) == RecordingDirection::rx);
    REQUIRE(save_recording_direction(settings, RecordingDirection::tx) == ModuleStatus::ok);
    {
        OperatorController controller{providers};
        const auto restored = controller.recording_snapshot_after(0U);
        REQUIRE(restored);
        CHECK(restored->direction == RecordingDirection::tx);
        CHECK_FALSE(restored->collection_open);
        CHECK_FALSE(restored->start(RecordingDirection::tx).available);
        REQUIRE(controller.set_recording_direction(RecordingDirection::both).status == ModuleStatus::ok);
        CHECK(load_recording_direction(settings) == RecordingDirection::both);
    }
    {
        std::ofstream file{settings, std::ios::binary | std::ios::trunc};
        REQUIRE(file);
        file << "modem-terminal recording v1\ninvalid\n";
    }
    const auto malformed = read_text(settings);
    {
        OperatorController controller{providers};
        const auto restored = controller.recording_snapshot_after(0U);
        REQUIRE(restored);
        CHECK(restored->direction == RecordingDirection::rx);
        CHECK_FALSE(restored->settings_warning.empty());
        CHECK(read_text(settings) == malformed);
        REQUIRE(controller.set_recording_direction(RecordingDirection::rx).status == ModuleStatus::ok);
        REQUIRE(controller.recording_snapshot_after(0U)->settings_warning.empty());
    }
    CHECK(load_recording_direction(settings) == RecordingDirection::rx);

    auto configured = providers;
    configured.native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY;
    configured.recording = TERMINAL_RECORDING_TEST_LIBRARY;
    configured.audio_settings = scratch.path() / "settings" / "audio.conf";
    configured.recordings_directory = scratch.path() / "Recordings";
    auto capture = replay_pcm16_format;
    capture.sample_rate_hz = 8000U;
    AudioSettingsDraft audio{};
    audio.capture = AudioEndpointSelection{device_id("1|fake-input-b"), capture};
    audio.playback = AudioEndpointSelection{device_id("0|fake-output"), replay_pcm16_format};
    REQUIRE(save_audio_settings(configured.audio_settings, audio) == ModuleStatus::ok);
    OperatorController controller{configured, 2ms};
    const auto await = [&](auto predicate)
    {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        auto current = controller.recording_snapshot_after(0U);
        while (std::chrono::steady_clock::now() < deadline && (!current || !predicate(*current)))
        {
            std::this_thread::sleep_for(1ms);
            current = controller.recording_snapshot_after(0U);
        }
        REQUIRE(current);
        REQUIRE(predicate(*current));
        return *current;
    };
    const auto ready = await([](const auto& snapshot) { return snapshot.start(RecordingDirection::both).available; });
    CHECK_FALSE(std::filesystem::exists(configured.recordings_directory));
    RecordingStartRequest request{.direction = RecordingDirection::both,
                                  .rx_source = ready.rx_source,
                                  .tx_stream = ready.tx_stream,
                                  .rx_path = configured.recordings_directory / "capture.wav",
                                  .tx_path = configured.recordings_directory / "modem.wav"};
    auto stale = request;
    ++stale.tx_stream;
    CHECK(controller.start_recording(stale).status == ModuleStatus::stale);
    REQUIRE(controller.set_recording_direction(request.direction).status == ModuleStatus::ok);
    REQUIRE(controller.start_recording(request).status == ModuleStatus::ok);
    const auto active = await([](const auto& snapshot) { return snapshot.rx.committed_frames != 0U && snapshot.tx.state == AudioRecordingState::recording && snapshot.stop.available; });
    CHECK(active.direction == RecordingDirection::both);
    CHECK_FALSE(active.apply_settings.available);
    CHECK(controller.set_recording_direction(RecordingDirection::rx).status == ModuleStatus::busy);
    REQUIRE(controller.stop_recording().status == ModuleStatus::ok);
    const auto complete = await([](const auto& snapshot) { return !snapshot.collection_open && snapshot.start(RecordingDirection::both).available; });
    CHECK(complete.rx.state == AudioRecordingState::complete);
    CHECK(complete.tx.state == AudioRecordingState::complete);
    CHECK(complete.tx.committed_frames == 0U);
    CHECK(complete.timing_path.has_value());
    CHECK(std::filesystem::is_directory(configured.recordings_directory));
    const auto frames = static_cast<std::size_t>(complete.rx.committed_frames);
    const auto original = read_pcm16(request.rx_path, 8000U, frames);
    REQUIRE(controller.start_recording(request).status == ModuleStatus::ok);
    const auto refused =
        await([](const auto& snapshot) { return !snapshot.collection_open && snapshot.rx.state == AudioRecordingState::faulted && snapshot.tx.state == AudioRecordingState::faulted; });
    CHECK(refused.rx.committed_frames == 0U);
    CHECK(read_pcm16(request.rx_path, 8000U, frames) == original);
    CHECK(controller.audio_snapshot_after(0U)->input.phase == AudioStreamPhase::running);
}

} // namespace
} // namespace modem_test
