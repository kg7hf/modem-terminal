/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "live_audio_route.hpp"
#include "pcm16.hpp"
#include "recording_session.hpp"
#include "platform/file_io.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;

AudioDeviceId device_id(std::string_view name)
{
    AudioDeviceId id;
    std::ranges::copy(name, id.value.begin());
    return id;
}

TEST_CASE("Loaded native Audio preserves its exact format and retains an exclusive output grant", "[standalone-terminal][standalone-st07b]")
{
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    REQUIRE(std::filesystem::is_regular_file(library));
    ModuleRegistry registry;
    NativeAudioSession audio{registry, library};

    std::array<AudioDeviceDescriptor, 4U> devices{};
    const auto inputs = audio.enumerate(AudioDirection::capture, devices);
    REQUIRE(inputs);
    REQUIRE(inputs->count >= 1U);
    const auto capture_device = device_id("0|fake-input");
    REQUIRE(std::ranges::find(std::span{devices}.first(inputs->count), capture_device, &AudioDeviceDescriptor::id) !=
            std::span{devices}.first(inputs->count).end());
    CHECK_FALSE(audio.endpoints().actual_capture);

    std::array<AudioFormat, audio_max_formats> formats{};
    const auto offered = audio.formats(AudioDirection::capture, capture_device, formats);
    REQUIRE(offered);
    const auto choices = std::span{formats}.first(offered->count);
    const auto alternate = std::ranges::find_if(choices, [](const AudioFormat& format)
    {
        return format.sample_rate_hz == 96000U && format.container_bits == 32U && format.valid_bits == 24U && format.channels == 2U;
    });
    REQUIRE(alternate != choices.end());
    const AudioEndpointSelection capture{capture_device, *alternate};
    const AudioEndpointSelection modem{device_id("0|fake-output"), {
        .sample_rate_hz = 48000U, .container_bits = 16U, .valid_bits = 16U, .channels = 2U,
        .channel_order = {AudioChannel::front_left, AudioChannel::front_right}
    }};
    const AudioEndpointSelection monitor{device_id("1|fake-output-b"), modem.format};
    const NativeAudioConfiguration chosen{.capture = capture, .playback = modem, .monitor = monitor};
    auto absent = chosen;
    absent.capture->device = device_id("999|missing");
    CHECK(audio.validate(absent) != ModuleStatus::ok);
    REQUIRE(audio.start(chosen) == ModuleStatus::ok);
    CHECK(audio.endpoints().actual_capture == capture);
    CHECK(audio.endpoints().actual_playback == modem);
    CHECK(audio.endpoints().actual_monitor == monitor);
    CHECK(audio.endpoints().monitor_stream != audio.endpoints().playback_stream);
    CHECK(audio.input().actual_format == capture.format);
    const auto observer = audio.subscriptions().attach();
    REQUIRE(observer);
    REQUIRE(audio.step() == ModuleStatus::ok);
    std::array<std::byte, audio_block_max_bytes> received{};
    const auto delivered = audio.subscriptions().take(*observer, received);
    REQUIRE(delivered);
    const auto* block = std::get_if<AudioBlockInfo>(&*delivered);
    REQUIRE(block != nullptr);
    CHECK(block->format == capture.format);
    CHECK(block->first_frame == 0U);
    CHECK(block->frames == 960U);
    static constexpr std::array first_frame{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
                                             std::byte{0}, std::byte{0}, std::byte{0x80}, std::byte{0}};
    CHECK(std::ranges::equal(first_frame, std::span{received}.first(first_frame.size())));

    const auto token = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE(token);
    const auto contender = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE_FALSE(contender);
    CHECK(contender.error() == ModuleStatus::busy);
    const auto listening = audio.begin_playback(audio.endpoints().monitor_stream);
    REQUIRE(listening);
    std::array<std::byte, 16U> payload{};
    payload.fill(std::byte{0x2A});
    REQUIRE(audio.submit_playback(*token, 0U, payload) == ModuleStatus::ok);
    const auto accepted = audio.playback_progress(*token);
    REQUIRE(accepted);
    CHECK(accepted->submitted_frames == 4U);
    CHECK(accepted->played_frames == 0U);
    CHECK(accepted->phase != AudioPlaybackPhase::played);

    REQUIRE(audio.finish_playback(*token, 4U) == ModuleStatus::ok);
    const auto played = audio.playback_progress(*token);
    REQUIRE(played);
    CHECK(played->submitted_frames == 4U);
    CHECK(played->played_frames == 4U);
    CHECK(played->phase == AudioPlaybackPhase::played);
    const auto next_request = audio.begin_playback(audio.endpoints().playback_stream);
    REQUIRE(next_request);
    CHECK(*next_request != *token);
    CHECK(audio.abort_playback(*token) == ModuleStatus::stale);
    REQUIRE(audio.abort_playback(*listening) == ModuleStatus::ok);
    REQUIRE(audio.abort_playback(*next_request) == ModuleStatus::ok);
    REQUIRE(audio.stop() == ModuleStatus::ok);
    CHECK_FALSE(audio.endpoints().actual_capture);
    REQUIRE(audio.start(chosen) == ModuleStatus::ok);
    CHECK(audio.endpoints().playback_stream != token->stream);
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("Modem output level scales active output while monitor and caller bytes stay unchanged", "[standalone-terminal][standalone-st07c]")
{
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    ModuleRegistry registry;
    NativeAudioSession audio{registry, library};
    auto stereo = replay_pcm16_format;
    stereo.channels = 2U;
    stereo.channel_order = {AudioChannel::front_left, AudioChannel::front_right};
    REQUIRE(audio.start({.playback = AudioEndpointSelection{device_id("0|fake-output"), stereo},
                         .monitor = AudioEndpointSelection{device_id("1|fake-output-b"), stereo}}) == ModuleStatus::ok);
    std::array<std::byte, 1920U> raw{};
    for (std::size_t i = 0U; i < raw.size(); i += 2U)
    {
        raw[i + 1U] = std::byte{0x40}; // +16384 in both channels
    }
    const auto original = raw;
    for (const auto level : {5000U, 0U, 10000U})
    {
        const auto output = audio.begin_playback(audio.endpoints().playback_stream);
        const auto monitor = audio.begin_playback(audio.endpoints().monitor_stream);
        REQUIRE(output);
        REQUIRE(monitor);
        REQUIRE(audio.set_output_level(level) == ModuleStatus::ok); // active grant
        CHECK(audio.set_output_level(10001U) == ModuleStatus::invalid);
        CHECK(audio.output_level() == level);
        REQUIRE(audio.submit_playback(*output, 0U, raw) == ModuleStatus::ok);
        REQUIRE(audio.submit_playback(*monitor, 0U, raw) == ModuleStatus::ok);
        REQUIRE(audio.finish_playback(*output, 480U) == ModuleStatus::ok);
        const auto played = audio.playback_progress(*output);
        const auto monitored = audio.playback_progress(*monitor);
        REQUIRE(played);
        REQUIRE(monitored);
        REQUIRE(played->meter);
        REQUIRE(monitored->meter);
        CHECK(played->phase == AudioPlaybackPhase::played);
        CHECK(played->played_frames == 480U);
        if (level == 0U)
        {
            CHECK(std::isinf(played->meter->peak_dbfs));
            CHECK(played->meter->peak_dbfs < 0.0);
        }
        else
        {
            CHECK(std::abs(played->meter->peak_dbfs - 20.0 * std::log10(0.5 * level / 10000.0)) < 0.001);
        }
        CHECK(std::abs(monitored->meter->peak_dbfs - 20.0 * std::log10(0.5)) < 0.001);
        CHECK(raw == original);
        REQUIRE(audio.abort_playback(*monitor) == ModuleStatus::ok);
    }
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("Loaded sound card feeds ALE and isolates subscriber loss and detach", "[standalone-terminal][standalone-st07b]")
{
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    ModuleRegistry registry;
    NativeAudioSession audio{registry, library};
    LiveAleRoute route{registry};
    REQUIRE(audio.start({.capture = AudioEndpointSelection{device_id("0|fake-input"), replay_pcm16_format}}) == ModuleStatus::ok);
    REQUIRE(route.start(audio, TERMINAL_LIVE_ALE_MODULE, {"ABC", "Scripted sound card", "sound card"}) == ModuleStatus::ok);
    const auto observer = audio.subscriptions().attach();
    REQUIRE(observer);
    const auto original_route = route.subscription();
    using namespace std::chrono_literals;
    const auto wait_for = [](auto check)
    {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        while (!check() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }
        return check();
    };

    std::optional<AleRxObservation> call;
    for (std::uint64_t frames = 480U; frames <= 950400U && !call; frames += 480U)
    {
        REQUIRE(audio.step() == ModuleStatus::ok);
        REQUIRE(route.step(audio) == ModuleStatus::ok);
        REQUIRE(wait_for([&] { const auto progress = route.progress(); return progress && progress->processed_frames == frames; }));
        auto next = route.poll();
        REQUIRE(next);
        while (*next)
        {
            if ((**next).kind == AleRxObservationKind::call)
            {
                call = **next;
            }
            next = route.poll();
            REQUIRE(next);
        }
    }
    REQUIRE(call);
    CHECK(call->source_kind == AudioSourceKind::device);
    CHECK(std::string_view{call->origin_address.data()} == "KG7HF");
    CHECK(std::string_view{call->destination_address.data()} == "ABC");
    CHECK(call->sample_index == 899712U);
    CHECK_FALSE(call->declared_frequency_hz);

    for (unsigned n = 0U; n < 5U; ++n)
    {
        REQUIRE(audio.step() == ModuleStatus::ok); // let the decoder subscription overrun
    }
    REQUIRE(route.step(audio) == ModuleStatus::ok);
    CHECK_FALSE(route.adjusted_input_meter());
    std::optional<AleRxObservation> gap;
    REQUIRE(wait_for([&] {
        if (!gap)
        {
            const auto event = route.poll();
            if (event && *event)
            {
                gap = **event;
            }
        }
        return gap.has_value();
    }));
    CHECK(gap->kind == AleRxObservationKind::discontinuity);
    CHECK(gap->segment > call->segment);
    const auto stats = route.stats(audio);
    REQUIRE(stats);
    CHECK(stats->dropped_frames > 0U);
    CHECK(stats->gap_events == 1U);

    REQUIRE(route.stop(audio) == ModuleStatus::ok);
    CHECK(route.subscription().value == 0U);
    REQUIRE(audio.step() == ModuleStatus::ok);
    CHECK(audio.input().phase == AudioStreamPhase::running);
    std::array<std::byte, audio_block_max_bytes> bytes{};
    const auto retired = audio.subscriptions().take(original_route, bytes);
    REQUIRE_FALSE(retired);
    CHECK(retired.error() == ModuleStatus::stale);
    auto observed = audio.subscriptions().take(*observer, bytes);
    REQUIRE(observed);
    CHECK(std::holds_alternative<AudioDiscontinuity>(*observed));
    observed = audio.subscriptions().take(*observer, bytes);
    REQUIRE(observed);
    CHECK(std::holds_alternative<AudioBlockInfo>(*observed));
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("ALE input level scales only the route's copy and meters what ALE hears", "[standalone-terminal][standalone-st07c]")
{
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    ModuleRegistry registry;
    NativeAudioSession audio{registry, library};
    LiveAleRoute route{registry};
    CHECK(route.set_input_level(software_level_unity + 1U) == ModuleStatus::invalid);
    CHECK(route.input_level() == software_level_unity);
    REQUIRE(route.set_input_level(5000U) == ModuleStatus::ok);
    REQUIRE(audio.start({.capture = AudioEndpointSelection{device_id("0|fake-input"), replay_pcm16_format}}) == ModuleStatus::ok);
    REQUIRE(route.start(audio, TERMINAL_LIVE_ALE_MODULE, {"ABC", "Scripted sound card", "sound card"}) == ModuleStatus::ok);
    const auto observer = audio.subscriptions().attach();
    REQUIRE(observer);
    CHECK_FALSE(route.adjusted_input_meter());
    using namespace std::chrono_literals;
    const auto wait_for = [](auto check)
    {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        while (!check() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }
        return check();
    };

    // Half level is -6.02 dB. Compare on a block loud enough that rounding to
    // whole samples cannot move the figure by a hundredth of a dB.
    const double half_level_db = 20.0 * std::log10(0.5);
    bool compared = false;
    std::array<std::byte, audio_block_max_bytes> raw{};
    for (std::uint64_t frames = 480U; frames <= 950400U && !compared; frames += 480U)
    {
        REQUIRE(audio.step() == ModuleStatus::ok);
        REQUIRE(route.step(audio) == ModuleStatus::ok);
        REQUIRE(wait_for([&] { const auto progress = route.progress(); return progress && progress->processed_frames == frames; }));
        // Another subscriber gets the raw capture, untouched by the level.
        const auto observed = audio.subscriptions().take(*observer, raw);
        REQUIRE(observed);
        const auto* block = std::get_if<AudioBlockInfo>(&*observed);
        REQUIRE(block);
        const auto raw_meter = measure_pcm16(*block, std::span{raw}.first(static_cast<std::size_t>(block->frames) * 2U));
        const auto& adjusted = route.adjusted_input_meter();
        REQUIRE(adjusted);
        CHECK(adjusted->end_frame == raw_meter.end_frame);
        if (raw_meter.peak_dbfs > -30.0)
        {
            CHECK(std::abs(adjusted->peak_dbfs - (raw_meter.peak_dbfs + half_level_db)) < 0.01);
            CHECK(std::abs(adjusted->rms_dbfs - (raw_meter.rms_dbfs + half_level_db)) < 0.05);
            compared = true;
        }
    }
    CHECK(compared);
    const auto old_meter = route.adjusted_input_meter();
    REQUIRE(old_meter);
    REQUIRE(route.suspend_station(audio) == ModuleStatus::ok);
    CHECK_FALSE(route.adjusted_input_meter());
    CHECK(route.input_level() == 5000U);
    AleStationRxContext context{.generation = 1U, .confirmed_frequency_hz = 7102000U};
    std::ranges::copy(std::string_view{"40m"}, context.channel_identity.begin());
    REQUIRE(route.admit_station(audio, context) == ModuleStatus::busy);
    REQUIRE(audio.step() == ModuleStatus::ok);
    REQUIRE(route.step(audio) == ModuleStatus::ok); // skip the retune interval
    CHECK_FALSE(route.adjusted_input_meter());
    auto admitted = ModuleStatus::busy;
    REQUIRE(wait_for([&] {
        if (admitted == ModuleStatus::busy)
        {
            admitted = route.admit_station(audio, context);
        }
        return admitted != ModuleStatus::busy;
    }));
    REQUIRE(admitted == ModuleStatus::ok);
    CHECK_FALSE(route.adjusted_input_meter());
    REQUIRE(audio.step() == ModuleStatus::ok);
    REQUIRE(route.step(audio) == ModuleStatus::ok);
    REQUIRE(route.adjusted_input_meter());
    CHECK(route.adjusted_input_meter()->source == old_meter->source);
    CHECK(route.adjusted_input_meter()->end_frame > old_meter->end_frame);

    // A Radio connect or disconnect: the next admission carries a zero-length
    // discontinuity before its fence, which the loaded provider accepts at the
    // fence boundary (no stale refusal, same capture source, no source gap).
    route.invalidate_measurement_context();
    REQUIRE(route.suspend_station(audio) == ModuleStatus::ok);
    context.generation = 2U;
    admitted = ModuleStatus::busy;
    REQUIRE(wait_for([&] {
        if (admitted == ModuleStatus::busy)
        {
            REQUIRE(audio.step() == ModuleStatus::ok);
            REQUIRE(route.step(audio) == ModuleStatus::ok);
            admitted = route.admit_station(audio, context);
        }
        return admitted != ModuleStatus::busy;
    }));
    REQUIRE(admitted == ModuleStatus::ok);
    CHECK(route.source_gaps() == 0U);

    REQUIRE(route.stop(audio) == ModuleStatus::ok);
    CHECK_FALSE(route.adjusted_input_meter());
    CHECK(route.input_level() == 5000U);
}

TEST_CASE("Loaded recorder saves the raw prefix on loss and leaves capture running", "[standalone-terminal][standalone-st07b]")
{
    const modem_system_test::ScratchDirectory scratch{"standalone recorder"};
    const auto path = scratch.path() / "retained prefix.wav";
    const auto library = std::filesystem::current_path() / TERMINAL_NATIVE_AUDIO_FAKE_MODULE;
    ModuleRegistry registry;
    NativeAudioSession audio{registry, library};
    RecordingSession recorder{registry};
    auto format = replay_pcm16_format;
    format.sample_rate_hz = 8000U;
    REQUIRE(audio.start({.capture = AudioEndpointSelection{device_id("1|fake-input-b"), format}}) == ModuleStatus::ok);
    const auto observer = audio.subscriptions().attach();
    REQUIRE(observer);
    const auto* installed = std::getenv("TERMINAL_ST07B_INSTALLED_RECORDER");
    const std::filesystem::path recording_module{installed != nullptr ? installed : TERMINAL_RECORDING_MODULE};
    REQUIRE(std::filesystem::is_regular_file(recording_module));
    REQUIRE(recorder.start(audio.subscriptions(), recording_module, path.generic_string(), audio.input()) == ModuleStatus::ok);

    REQUIRE(audio.step() == ModuleStatus::ok);
    std::array<std::byte, 160U> original{};
    const auto first = audio.subscriptions().take(*observer, original);
    REQUIRE(first);
    const auto* block = std::get_if<AudioBlockInfo>(&*first);
    REQUIRE(block);
    CHECK(block->frames == 80U);
    REQUIRE(recorder.step() == ModuleStatus::ok);

    for (unsigned n = 0U; n < 5U; ++n)
    {
        REQUIRE(audio.step() == ModuleStatus::ok);
    }
    using namespace std::chrono_literals;
    auto retired = recorder.step();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (retired == ModuleStatus::busy && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(1ms);
        retired = recorder.step();
    }
    REQUIRE(retired == ModuleStatus::ok);
    CHECK_FALSE(recorder.active());
    CHECK(recorder.end_reason() == RecordingEnd::discontinuity);
    CHECK(recorder.progress().fault == ModuleStatus::ok);
    CHECK(recorder.progress().committed_frames == 80U);

    modem_app::VectorFileSource output{};
    const auto opened = output.open_mono_wav(path, 8000U);
    REQUIRE(opened);
    CHECK(opened.value().sample_count == 80U);
    std::array<std::byte, 160U> written{};
    const auto read = output.read_mono_wav_pcm16(written);
    REQUIRE(read);
    CHECK(read.value() == 80U);
    CHECK(written == original);
    REQUIRE(output.close().is_ok());
    REQUIRE(audio.step() == ModuleStatus::ok);
    CHECK(audio.input().phase == AudioStreamPhase::running);
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

} // namespace
} // namespace modem_test
