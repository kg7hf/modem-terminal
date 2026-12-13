/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio_tx_tap.hpp"
#include "native_audio_session.hpp"
#include "recording_session.hpp"
#include "platform/file_io.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;

AudioDeviceId tx_device(std::string_view name)
{
    AudioDeviceId id{};
    std::ranges::copy(name, id.value.begin());
    return id;
}

NativeAudioConfiguration tx_configuration(bool monitor = false)
{
    NativeAudioConfiguration configuration{};
    configuration.playback = AudioEndpointSelection{tx_device("0|fake-output"), replay_pcm16_format};
    if (monitor)
    {
        auto stereo = replay_pcm16_format;
        stereo.channels = 2U;
        stereo.channel_order = {AudioChannel::front_left, AudioChannel::front_right};
        configuration.monitor = AudioEndpointSelection{tx_device("1|fake-output-b"), stereo};
    }
    return configuration;
}

std::vector<std::byte> tx_samples(std::size_t frames)
{
    std::vector<std::byte> bytes(frames * 2U);
    for (std::size_t i = 1U; i < bytes.size(); i += 2U)
    {
        bytes[i] = std::byte{0x40}; // +16384; half level is exactly +8192.
    }
    return bytes;
}

TEST_CASE("TX observation copies accepted post-gain samples across bursts and excludes monitor", "[standalone-terminal][audio-tx-tap]")
{
    ModuleRegistry registry;
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    NativeAudioSession audio{registry, library};
    REQUIRE(audio.start(tx_configuration(true)) == ModuleStatus::ok);
    const auto input = audio.begin_tx_observation();
    REQUIRE(input);
    CHECK(input->source.source == audio.endpoints().playback_stream);
    const auto observer = audio.tx_subscriptions().attach();
    REQUIRE(observer);
    CHECK(audio.begin_tx_observation().error() == ModuleStatus::busy);
    CHECK(audio.release_tx_observation() == ModuleStatus::busy);
    const auto original = tx_samples(480U);
    auto caller = original;
    std::array<std::byte, audio_block_max_bytes> seen{};

    const auto monitor = audio.begin_playback(audio.endpoints().monitor_stream);
    REQUIRE(monitor);
    REQUIRE(audio.submit_playback(*monitor, 0U, tx_samples(960U)) == ModuleStatus::ok);
    REQUIRE(audio.finish_playback(*monitor, 480U) == ModuleStatus::ok);
    REQUIRE(audio.playback_progress(*monitor));
    const auto empty = audio.tx_subscriptions().take(*observer, seen);
    REQUIRE(empty);
    CHECK(std::holds_alternative<AudioPending>(*empty));
    CHECK(audio.tx_observation_timeline().empty());

    std::uint64_t offset = 0U;
    for (const auto level : {5000U, 10000U})
    {
        REQUIRE(audio.set_output_level(level) == ModuleStatus::ok);
        const auto token = audio.begin_playback(audio.endpoints().playback_stream);
        REQUIRE(token);
        REQUIRE(audio.submit_playback(*token, 0U, caller) == ModuleStatus::ok);
        CHECK(caller == original);
        const auto event = audio.tx_subscriptions().take(*observer, seen);
        REQUIRE(event);
        const auto* block = std::get_if<AudioBlockInfo>(&*event);
        REQUIRE(block);
        CHECK(block->source == input->source);
        CHECK(block->format == *input->actual_format);
        CHECK(block->first_frame == offset);
        CHECK(block->frames == 480U);
        auto expected = original;
        if (level == 5000U)
        {
            for (std::size_t i = 1U; i < expected.size(); i += 2U)
            {
                expected[i] = std::byte{0x20};
            }
        }
        CHECK(std::ranges::equal(expected, std::span{seen}.first(expected.size())));
        REQUIRE(audio.finish_playback(*token, 480U) == ModuleStatus::ok);
        const auto progress = audio.playback_progress(*token);
        REQUIRE(progress);
        CHECK(progress->phase == AudioPlaybackPhase::played);
        const auto& burst = audio.tx_observation_timeline().back();
        CHECK(burst.token == *token);
        CHECK(burst.playback_first_frame == 0U);
        CHECK(burst.observation_first_frame == offset);
        CHECK(burst.accepted_frames == 480U);
        REQUIRE(burst.begin_monotonic_ns);
        CHECK(*burst.begin_monotonic_ns <= burst.first_accepted_monotonic_ns);
        CHECK(burst.first_accepted_monotonic_ns <= burst.last_accepted_monotonic_ns);
        CHECK(burst.declared_end_frame == 480U);
        REQUIRE(burst.finish_monotonic_ns);
        CHECK(*burst.finish_monotonic_ns <= burst.progress_monotonic_ns);
        CHECK(burst.outcome == AudioTxBurstOutcome::played);
        offset += 480U;
    }
    REQUIRE(audio.tx_observation_timeline().size() == 2U);
    CHECK(audio.tx_observation_timeline()[0].token != audio.tx_observation_timeline()[1].token);
    audio.end_tx_observation();
    CHECK_FALSE(audio.tx_observation_partial());
    CHECK(audio.begin_tx_observation().error() == ModuleStatus::busy);
    const auto ended = audio.tx_subscriptions().take(*observer, seen);
    REQUIRE(ended);
    REQUIRE(std::get_if<AudioEnd>(&*ended));
    CHECK(std::get<AudioEnd>(*ended).end_frame == 960U);
    REQUIRE(audio.tx_subscriptions().detach(*observer) == ModuleStatus::ok);
    REQUIRE(audio.release_tx_observation() == ModuleStatus::ok);
    const auto next = audio.begin_tx_observation();
    REQUIRE(next);
    CHECK(next->source.session == input->source.session);
    CHECK(next->source.source == input->source.source);
    CHECK(next->source.epoch != input->source.epoch);
    audio.end_tx_observation();
    REQUIRE(audio.release_tx_observation() == ModuleStatus::ok);
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("TX observation starts mid-burst and never publishes rejected submissions", "[standalone-terminal][audio-tx-tap]")
{
    ModuleRegistry registry;
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    NativeAudioSession audio{registry, library};
    REQUIRE(audio.start(tx_configuration(true)) == ModuleStatus::ok);
    const auto token = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE(token);
    REQUIRE(audio.submit_playback(*token, 0U, tx_samples(480U)) == ModuleStatus::ok);
    const auto input = audio.begin_tx_observation();
    REQUIRE(input);
    const auto observer = audio.tx_subscriptions().attach();
    REQUIRE(observer);
    REQUIRE(audio.submit_playback(*token, 480U, tx_samples(7U * 480U)) == ModuleStatus::ok);
    // The deterministic fake output FIFO is full; no callback pumps it until
    // Finish. Busy consumes no bytes and must produce no duplicate TX block.
    CHECK(audio.submit_playback(*token, 8U * 480U, tx_samples(480U)) == ModuleStatus::busy);
    CHECK(audio.submit_playback(*token, 0U, tx_samples(480U)) != ModuleStatus::ok);
    auto stale = *token;
    ++stale.request;
    CHECK(audio.submit_playback(stale, 8U * 480U, tx_samples(480U)) == ModuleStatus::stale);
    REQUIRE(audio.tx_observation_timeline().size() == 1U);
    CHECK(audio.tx_observation_timeline()[0].playback_first_frame == 480U);
    CHECK(audio.tx_observation_timeline()[0].observation_first_frame == 0U);
    CHECK(audio.tx_observation_timeline()[0].accepted_frames == 7U * 480U);
    CHECK_FALSE(audio.tx_observation_timeline()[0].begin_monotonic_ns);
    std::array<std::byte, audio_block_max_bytes> bytes{};
    const auto event = audio.tx_subscriptions().take(*observer, bytes);
    REQUIRE(event);
    REQUIRE(std::get_if<AudioBlockInfo>(&*event));
    CHECK(std::get<AudioBlockInfo>(*event).frames == 7U * 480U);
    const auto empty = audio.tx_subscriptions().take(*observer, bytes);
    REQUIRE(empty);
    CHECK(std::holds_alternative<AudioPending>(*empty));
    // Finishing the independent monitor advances the existing fake backend's
    // output pump. The modem FIFO gains room, so retry the exact busy request.
    const auto monitor = audio.begin_playback(audio.endpoints().monitor_stream);
    REQUIRE(monitor);
    REQUIRE(audio.submit_playback(*monitor, 0U, tx_samples(960U)) == ModuleStatus::ok);
    REQUIRE(audio.finish_playback(*monitor, 480U) == ModuleStatus::ok);
    REQUIRE(audio.playback_progress(*monitor));
    REQUIRE(audio.submit_playback(*token, 8U * 480U, tx_samples(480U)) == ModuleStatus::ok);
    const auto retried = audio.tx_subscriptions().take(*observer, bytes);
    REQUIRE(retried);
    REQUIRE(std::get_if<AudioBlockInfo>(&*retried));
    CHECK(std::get<AudioBlockInfo>(*retried).first_frame == 7U * 480U);
    CHECK(std::get<AudioBlockInfo>(*retried).frames == 480U);
    CHECK(audio.tx_observation_timeline()[0].accepted_frames == 8U * 480U);
    REQUIRE(audio.abort_playback(*token) == ModuleStatus::ok);
    const auto& burst = audio.tx_observation_timeline()[0];
    CHECK(burst.outcome == AudioTxBurstOutcome::aborted);
    REQUIRE(burst.progress);
    CHECK(burst.progress->phase == AudioPlaybackPhase::cancelled);
    CHECK(burst.progress->submitted_frames == 9U * 480U); // includes pre-observation samples
    audio.end_tx_observation();
    REQUIRE(audio.tx_subscriptions().detach(*observer) == ModuleStatus::ok);
    REQUIRE(audio.release_tx_observation() == ModuleStatus::ok);
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("TX observer loss stays independent and output replacement preserves the frozen prefix", "[standalone-terminal][audio-tx-tap]")
{
    ModuleRegistry registry;
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    NativeAudioSession audio{registry, library};
    REQUIRE(audio.start(tx_configuration()) == ModuleStatus::ok);
    const auto input = audio.begin_tx_observation();
    REQUIRE(input);
    const auto slow = audio.tx_subscriptions().attach();
    const auto fast = audio.tx_subscriptions().attach();
    REQUIRE(slow);
    REQUIRE(fast);
    const auto token = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE(token);
    std::array<std::byte, audio_block_max_bytes> bytes{};
    for (std::uint64_t frame = 0U; frame < 3U; ++frame)
    {
        REQUIRE(audio.submit_playback(*token, frame, tx_samples(1U)) == ModuleStatus::ok);
        const auto event = audio.tx_subscriptions().take(*fast, bytes);
        REQUIRE(event);
        REQUIRE(std::get_if<AudioBlockInfo>(&*event));
        CHECK(std::get<AudioBlockInfo>(*event).first_frame == frame);
    }
    const auto loss = audio.tx_subscriptions().take(*slow, bytes);
    REQUIRE(loss);
    REQUIRE(std::get_if<AudioDiscontinuity>(&*loss));
    CHECK(std::get<AudioDiscontinuity>(*loss).lost_frames == 1U);
    CHECK(audio.tx_subscriptions().stats(*fast)->dropped_frames == 0U);
    CHECK(audio.tx_observation_timeline()[0].accepted_frames == 3U);
    REQUIRE(audio.stop() == ModuleStatus::ok);
    CHECK(audio.tx_observation_partial());
    CHECK(audio.tx_observation_timeline()[0].outcome == AudioTxBurstOutcome::pending);
    // Source Stop does not reset these queues or pretend the samples played.
    for (std::uint64_t frame = 1U; frame < 3U; ++frame)
    {
        const auto event = audio.tx_subscriptions().take(*slow, bytes);
        REQUIRE(event);
        REQUIRE(std::get_if<AudioBlockInfo>(&*event));
        CHECK(std::get<AudioBlockInfo>(*event).first_frame == frame);
    }
    REQUIRE(audio.start(tx_configuration()) == ModuleStatus::ok);
    CHECK(audio.begin_tx_observation().error() == ModuleStatus::busy);
    REQUIRE(audio.tx_subscriptions().detach(*slow) == ModuleStatus::ok);
    REQUIRE(audio.tx_subscriptions().detach(*fast) == ModuleStatus::ok);
    REQUIRE(audio.release_tx_observation() == ModuleStatus::ok);
    const auto replacement = audio.begin_tx_observation();
    REQUIRE(replacement);
    CHECK(replacement->source != input->source);
    audio.end_tx_observation();
    REQUIRE(audio.release_tx_observation() == ModuleStatus::ok);
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("TX metadata exhaustion freezes before an unrepresented burst without dropping queued samples", "[standalone-terminal][audio-tx-tap]")
{
    AudioTxTap tap;
    const AudioSourceStamp source{{4U, 2U}, 8U, 1U};
    REQUIRE(tap.begin(source, replay_pcm16_format));
    const auto observer = tap.subscriptions().attach();
    REQUIRE(observer);
    const auto payload = tx_samples(1U);
    std::array<std::byte, 2U> bytes{};
    for (std::uint64_t request = 1U; request <= audio_tx_burst_capacity; ++request)
    {
        const AudioPlaybackToken token{source.session, source.source, request};
        tap.began(token, request * 10U);
        tap.accepted(token, 0U, payload, request * 10U + 1U);
        if (request + 2U <= audio_tx_burst_capacity)
        {
            const auto taken = tap.subscriptions().take(*observer, bytes);
            REQUIRE(taken);
            REQUIRE(std::get_if<AudioBlockInfo>(&*taken));
        }
    }
    tap.accepted({source.session, source.source, audio_tx_burst_capacity + 1U}, 0U, payload, 2000U);
    CHECK(tap.partial());
    CHECK(tap.timeline().size() == audio_tx_burst_capacity);
    for (unsigned remaining = 0U; remaining < 2U; ++remaining)
    {
        const auto event = tap.subscriptions().take(*observer, bytes);
        REQUIRE(event);
        REQUIRE(std::get_if<AudioBlockInfo>(&*event));
    }
    const auto ended = tap.subscriptions().take(*observer, bytes);
    REQUIRE(ended);
    REQUIRE(std::get_if<AudioEnd>(&*ended));
    CHECK(std::get<AudioEnd>(*ended).end_frame == audio_tx_burst_capacity);
    CHECK(tap.begin(source, replay_pcm16_format).error() == ModuleStatus::busy);
    REQUIRE(tap.subscriptions().detach(*observer) == ModuleStatus::ok);
    REQUIRE(tap.release() == ModuleStatus::ok);
}

TEST_CASE("Recording drains frozen TX samples through the real WAV provider", "[standalone-terminal][audio-tx-tap]")
{
    const modem_system_test::ScratchDirectory scratch{"TX recording"};
    ModuleRegistry registry;
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    NativeAudioSession audio{registry, library};
    REQUIRE(audio.start(tx_configuration()) == ModuleStatus::ok);
    REQUIRE(audio.set_output_level(5000U) == ModuleStatus::ok);
    const auto input = audio.begin_tx_observation();
    REQUIRE(input);
    RecordingSession recorder{registry};
    const auto path = scratch.path() / "tx.wav";
    REQUIRE(recorder.start(audio.tx_subscriptions(), TERMINAL_RECORDING_MODULE, path.generic_string(), *input) == ModuleStatus::ok);
    const auto token = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE(token);
    REQUIRE(audio.submit_playback(*token, 0U, tx_samples(1U)) == ModuleStatus::ok);
    REQUIRE(audio.submit_playback(*token, 1U, tx_samples(1U)) == ModuleStatus::ok);
    audio.end_tx_observation(); // both copied blocks must drain before EOF
    CHECK_FALSE(audio.tx_observation_partial());
    REQUIRE(audio.finish_playback(*token, 2U) == ModuleStatus::ok);
    REQUIRE(audio.playback_progress(*token));
    CHECK(audio.tx_observation_timeline()[0].outcome == AudioTxBurstOutcome::pending); // frozen before outcome
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
    while (recorder.active() && std::chrono::steady_clock::now() < deadline)
    {
        const auto step = recorder.step();
        REQUIRE((step == ModuleStatus::ok || step == ModuleStatus::busy));
        if (step == ModuleStatus::busy)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    CHECK_FALSE(recorder.active());
    CHECK(recorder.end_reason() == RecordingEnd::stopped);
    CHECK(recorder.progress().committed_frames == 2U);
    CHECK(recorder.progress().fault == ModuleStatus::ok);
    modem_app::VectorFileSource file;
    REQUIRE(file.open_mono_wav(path, 48000U));
    std::array<std::byte, 4U> read{};
    const auto count = file.read_mono_wav_pcm16(read);
    REQUIRE(count);
    CHECK(count.value() == 2U);
    const std::array expected{std::byte{0x00}, std::byte{0x20}, std::byte{0x00}, std::byte{0x20}};
    CHECK(read == expected);
    REQUIRE(file.close().is_ok());
    REQUIRE(audio.release_tx_observation() == ModuleStatus::ok);
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

} // namespace
} // namespace modem_test
