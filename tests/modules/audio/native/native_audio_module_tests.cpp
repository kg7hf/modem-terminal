/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07B: the native Audio root (Module + NativeAudio + AudioInput) over the
// deterministic fake backend. The host contract from ST07B-contract.md is
// exercised directly; the loaded-registry proof is central. No physical
// devices anywhere.
#include "fake_audio_backend.hpp"
#include "native_audio_module.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <variant>
#include <vector>

namespace
{

using modem_app::terminal::AudioBlockInfo;
using modem_app::terminal::AudioCaptureResult;
using modem_app::terminal::AudioDeviceId;
using modem_app::terminal::AudioDirection;
using modem_app::terminal::AudioDiscontinuity;
using modem_app::terminal::AudioEncoding;
using modem_app::terminal::AudioEndpointSelection;
using modem_app::terminal::AudioGapReason;
using modem_app::terminal::AudioLevelUnit;
using modem_app::terminal::AudioPending;
using modem_app::terminal::AudioPlaybackPhase;
using modem_app::terminal::AudioPlaybackToken;
using modem_app::terminal::AudioSourceStamp;
using modem_app::terminal::AudioStreamPhase;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::NativeAudioConfiguration;
using modem_modules::canonical_format;
using modem_modules::FakeAudioBackend;
using modem_modules::NativeAudioEndpoint;
using modem_modules::NativeAudioModule;

[[nodiscard]] AudioDeviceId device_id(const char* text)
{
    AudioDeviceId id{};
    std::memcpy(id.value.data(), text, std::strlen(text));
    return id;
}

[[nodiscard]] AudioSourceStamp stamp()
{
    return {.session = {1U, 1U}, .source = 7U, .epoch = 0U};
}

[[nodiscard]] NativeAudioConfiguration capture_configuration()
{
    NativeAudioConfiguration configuration{};
    configuration.source = stamp();
    configuration.capture = AudioEndpointSelection{device_id("0|fake-input"), canonical_format(96000U, AudioEncoding::signed_pcm, 32U, 24U, 2U)};
    return configuration;
}

[[nodiscard]] NativeAudioConfiguration playback_configuration()
{
    NativeAudioConfiguration configuration{};
    configuration.source = stamp();
    configuration.playback_stream = 11U;
    configuration.playback = AudioEndpointSelection{device_id("0|fake-output"), canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U)};
    return configuration;
}

[[nodiscard]] AudioPlaybackToken token(std::uint64_t request, std::uint64_t stream = 11U)
{
    return {.session = {1U, 1U}, .stream = stream, .request = request};
}

[[nodiscard]] NativeAudioConfiguration monitored_configuration(const char* monitor_device)
{
    NativeAudioConfiguration configuration = playback_configuration();
    configuration.monitor_stream = 12U;
    configuration.monitor = AudioEndpointSelection{device_id(monitor_device), canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U)};
    return configuration;
}

TEST_CASE("configure validates the whole selection and stays inert", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};

    NativeAudioConfiguration zero_stamp = capture_configuration();
    zero_stamp.source.source = 0U;
    CHECK(module.configure(zero_stamp) == ModuleStatus::invalid);

    NativeAudioConfiguration empty{};
    empty.source = stamp();
    CHECK(module.configure(empty) == ModuleStatus::invalid); // at least one direction

    NativeAudioConfiguration monitor_no_id = monitored_configuration("1|fake-output-b");
    monitor_no_id.monitor_stream = 0U;
    CHECK(module.configure(monitor_no_id) == ModuleStatus::invalid); // distinct nonzero IDs

    NativeAudioConfiguration monitor_same_id = monitored_configuration("1|fake-output-b");
    monitor_same_id.monitor_stream = monitor_same_id.playback_stream;
    CHECK(module.configure(monitor_same_id) == ModuleStatus::invalid);

    NativeAudioConfiguration shared_mismatch = monitored_configuration("0|fake-output");
    shared_mismatch.monitor->format = canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U);
    CHECK(module.configure(shared_mismatch) == ModuleStatus::invalid); // shared endpoint formats must agree

    NativeAudioConfiguration aliased = monitored_configuration("default");
    CHECK(module.configure(aliased) == ModuleStatus::invalid); // default + named may alias one physical endpoint

    NativeAudioConfiguration no_stream = playback_configuration();
    no_stream.playback_stream = 0U;
    CHECK(module.configure(no_stream) == ModuleStatus::invalid);

    NativeAudioConfiguration bad_format = capture_configuration();
    bad_format.capture->format.sample_rate_hz = 0U;
    CHECK(module.configure(bad_format) == ModuleStatus::invalid);

    REQUIRE(module.configure(capture_configuration()) == ModuleStatus::ok);
    CHECK_FALSE(backend.actual_state(NativeAudioEndpoint::capture)); // nothing opened
    CHECK(module.input_snapshot().phase == AudioStreamPhase::stopped);

    // Through the coordinated RoleViews the root exposes both
    // producer-owned audio views; against the v2 header there are none.
    const auto views = module.roles();
    [&module]<typename Views>(const Views& checked)
    {
        if constexpr (requires(Views v) {
                          v.audio_input;
                          v.native_audio;
                      })
        {
            CHECK(checked.audio_input == static_cast<modem_app::terminal::AudioInput*>(&module));
            CHECK(checked.native_audio == static_cast<modem_app::terminal::NativeAudio*>(&module));
        }
        else
        {
            static_cast<void>(checked);
        }
    }(views);
}

TEST_CASE("capture delivers raw blocks with observed state and pending truthfully", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(capture_configuration()) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    const auto snapshot = module.input_snapshot();
    CHECK(snapshot.phase == AudioStreamPhase::running);
    REQUIRE(snapshot.actual_format.has_value());
    CHECK(snapshot.actual_format.value() == capture_configuration().capture->format);

    // 96 kHz chooses 960-frame blocks: 960 frames x 2 ch x 4-byte container.
    std::vector<std::byte> output(960U * 8U);
    auto empty = module.capture(output);
    REQUIRE(empty);
    CHECK(std::holds_alternative<AudioPending>(empty.value())); // live lack of data

    REQUIRE(backend.pump_capture(2U).is_ok());
    const auto first = module.capture(output);
    REQUIRE(first);
    REQUIRE(std::holds_alternative<AudioBlockInfo>(first.value()));
    const auto& info = std::get<AudioBlockInfo>(first.value());
    CHECK(info.first_frame == 0U);
    CHECK(info.frames == 960U);
    CHECK(info.source.epoch == 0U);
    CHECK(info.format == capture_configuration().capture->format);

    std::vector<std::byte> expected(output.size());
    FakeAudioBackend::generate_pattern(expected, info.format, 0U);
    CHECK(std::memcmp(output.data(), expected.data(), expected.size()) == 0);

    // A too-small span consumes nothing.
    std::vector<std::byte> tiny(16U);
    CHECK_FALSE(module.capture(tiny));
    const auto second = module.capture(output);
    REQUIRE(second);
    CHECK(std::get<AudioBlockInfo>(second.value()).first_frame == 960U);

    const auto after = module.input_snapshot();
    CHECK(after.delivered_frames == 1920U);
    CHECK(after.next_frame == 1920U);
    REQUIRE(after.meter.has_value());
    CHECK(after.meter->peak_dbfs < 0.0);
    CHECK(after.meter->clipped_samples == 0U);
}

TEST_CASE("a slow reader loses the oldest block to a latched gap, never stalls capture", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(capture_configuration()) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    REQUIRE(backend.pump_capture(9U).is_ok()); // ring holds 8: the oldest drops

    std::vector<std::byte> output(960U * 8U);
    const auto gap = module.capture(output);
    REQUIRE(gap);
    REQUIRE(std::holds_alternative<AudioDiscontinuity>(gap.value()));
    const auto& loss = std::get<AudioDiscontinuity>(gap.value());
    CHECK(loss.reason == AudioGapReason::capture_loss); // loss AT THE SOURCE ring
    REQUIRE(loss.lost_frames.has_value());
    CHECK(loss.lost_frames.value() == 960U);
    CHECK(loss.next_frame == 960U); // the earliest RETAINED block
    CHECK(loss.source.epoch == 1U); // the gap carries the NEW epoch

    // The loss changed the epoch for everything after it; positions stay
    // monotonic within the stream.
    const auto next = module.capture(output);
    REQUIRE(next);
    REQUIRE(std::holds_alternative<AudioBlockInfo>(next.value()));
    CHECK(std::get<AudioBlockInfo>(next.value()).source.epoch == 1U);
    CHECK(std::get<AudioBlockInfo>(next.value()).first_frame == 960U);
    CHECK(module.input_snapshot().overrun_events == 1U);
    CHECK(module.input_snapshot().discarded_frames == 960U);
}

TEST_CASE("device loss is a published discontinuity then a checked failure", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(capture_configuration()) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(backend.pump_capture(1U).is_ok());

    backend.lose_device(NativeAudioEndpoint::capture);
    CHECK(backend.pump_capture(1U).code == ::modem::common::StatusCode::unavailable);

    std::vector<std::byte> output(960U * 8U);
    const auto gap = module.capture(output);
    REQUIRE(gap);
    REQUIRE(std::holds_alternative<AudioDiscontinuity>(gap.value()));
    CHECK(std::get<AudioDiscontinuity>(gap.value()).reason == AudioGapReason::capture_loss);
    CHECK_FALSE(std::get<AudioDiscontinuity>(gap.value()).lost_frames.has_value()); // unknown stays unknown
    CHECK(std::get<AudioDiscontinuity>(gap.value()).source.epoch == 1U);            // new epoch on the gap itself

    const auto failed = module.capture(output);
    REQUIRE_FALSE(failed);
    CHECK(failed.error() == ModuleStatus::failed); // loss is never EOF
    CHECK(module.input_snapshot().phase == AudioStreamPhase::faulted);
}

TEST_CASE("one playback grant owns the output through played completion", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(playback_configuration()) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    AudioPlaybackToken stale{};
    CHECK(module.begin_playback(stale) == ModuleStatus::invalid); // zero identities refused
    AudioPlaybackToken wrong_stream = token(1U);
    wrong_stream.stream = 99U;
    CHECK(module.begin_playback(wrong_stream) == ModuleStatus::invalid);

    REQUIRE(module.begin_playback(token(1U)) == ModuleStatus::ok);
    CHECK(module.begin_playback(token(2U)) == ModuleStatus::busy); // competing producer

    // Startup silence is pumped and completed BEFORE any payload: it must
    // never be credited as played modem audio.
    REQUIRE(backend.pump_output(NativeAudioEndpoint::playback).is_ok());

    // 480 frames of pcm16 stereo; whole contiguous frames only.
    std::vector<std::byte> samples(480U * 4U, std::byte{0x55});
    CHECK(module.submit_playback(token(1U), 5U, samples) == ModuleStatus::invalid); // not contiguous
    REQUIRE(module.submit_playback(token(1U), 0U, samples) == ModuleStatus::ok);
    CHECK(module.finish_playback(token(1U), 999U) == ModuleStatus::invalid); // end must agree
    REQUIRE(module.finish_playback(token(1U), 480U) == ModuleStatus::ok);
    CHECK(module.submit_playback(token(1U), 480U, samples) == ModuleStatus::invalid); // finished

    auto draining = module.playback_progress(token(1U));
    REQUIRE(draining);
    CHECK(draining.value().phase == AudioPlaybackPhase::draining);
    CHECK(draining.value().submitted_frames == 480U);
    CHECK(draining.value().played_frames == 0U); // completed SILENCE is not played payload

    REQUIRE(backend.pump_output(NativeAudioEndpoint::playback).is_ok());
    CHECK(std::memcmp(backend.last_playback_block().data(), samples.data(), samples.size()) == 0); // bytes unchanged

    const auto played = module.playback_progress(token(1U));
    REQUIRE(played);
    CHECK(played.value().phase == AudioPlaybackPhase::played); // actual played completion
    CHECK(played.value().played_frames == 480U);

    CHECK_FALSE(module.playback_progress(token(2U))); // a stale token addresses nothing

    // Observed terminal completion retires the grant: the next producer is
    // admitted, never blocked forever by a finished operation.
    REQUIRE(module.begin_playback(token(2U)) == ModuleStatus::ok);
}

TEST_CASE("an output device error folds into the operation's status", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(playback_configuration()) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(module.begin_playback(token(1U)) == ModuleStatus::ok);
    std::vector<std::byte> samples(480U * 4U, std::byte{0x55});
    REQUIRE(module.submit_playback(token(1U), 0U, samples) == ModuleStatus::ok);

    backend.lose_device(NativeAudioEndpoint::playback);
    CHECK_FALSE(backend.pump_output(NativeAudioEndpoint::playback).is_ok()); // device error counted

    const auto faulted = module.playback_progress(token(1U));
    REQUIRE(faulted);
    CHECK(faulted.value().phase == AudioPlaybackPhase::faulted); // never accepting/draining/played
    CHECK(faulted.value().fault == ModuleStatus::failed);
}

TEST_CASE("abort quiesces output and retires the grant; drain and Release are checked", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(playback_configuration()) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(module.begin_playback(token(1U)) == ModuleStatus::ok);
    std::vector<std::byte> samples(480U * 4U, std::byte{0x33});
    REQUIRE(module.submit_playback(token(1U), 0U, samples) == ModuleStatus::ok);

    REQUIRE(module.abort_playback(token(1U)) == ModuleStatus::ok);
    const auto cancelled = module.playback_progress(token(1U));
    REQUIRE(cancelled);
    CHECK(cancelled.value().phase == AudioPlaybackPhase::cancelled); // cancellation is not EOF or played
    REQUIRE(module.begin_playback(token(2U)) == ModuleStatus::ok);   // the output is free again

    REQUIRE(module.request_stop() == ModuleStatus::ok);
    CHECK(module.begin_playback(token(3U)) == ModuleStatus::invalid); // admission closed
    CHECK(module.Release() == ModuleStatus::busy);                    // no Release before drain

    backend.reject_next_close(NativeAudioEndpoint::playback);
    CHECK(module.drain() == ModuleStatus::failed); // checked: retained
    CHECK(module.native_snapshot().cleanup_pending);
    REQUIRE(module.drain() == ModuleStatus::ok);
    CHECK(module.drain() == ModuleStatus::ok); // idempotent
}

TEST_CASE("native control surface maps the backend truthfully", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};

    std::array<modem_app::terminal::AudioDeviceDescriptor, 8U> devices{};
    const auto listed = module.enumerate(AudioDirection::capture, devices);
    REQUIRE(listed);
    CHECK(listed.value().count == 3U);

    std::array<modem_app::terminal::AudioFormat, 8U> formats{};
    const auto known = module.formats(AudioDirection::capture, device_id("1|fake-input-b"), formats);
    REQUIRE(known);
    CHECK(known.value().count == 1U);

    CHECK(module.supports(AudioDirection::capture, {device_id("0|fake-input"), canonical_format(96000U, AudioEncoding::signed_pcm, 32U, 24U, 2U)}) == ModuleStatus::ok);
    CHECK(module.supports(AudioDirection::capture, {device_id("0|fake-input"), canonical_format(44100U, AudioEncoding::ieee_float, 32U, 32U, 1U)}) == ModuleStatus::unavailable);
    CHECK(module.supports(AudioDirection::capture, {device_id("7|fake-input"), canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U)}) == ModuleStatus::unavailable);

    // Levels: capture truthfully has none; playback readback once open.
    CHECK_FALSE(module.hardware_level(AudioDirection::capture));
    REQUIRE(module.configure(playback_configuration()) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);
    const auto level = module.set_hardware_level(AudioDirection::playback, AudioLevelUnit::percent, 40.0);
    REQUIRE(level);
    CHECK(level.value().current == 40.0);
    CHECK(level.value().unit == AudioLevelUnit::percent);
    CHECK_FALSE(module.set_hardware_level(AudioDirection::playback, AudioLevelUnit::decibels, -6.0)); // unit not offered
}

TEST_CASE("a monitor on a distinct endpoint runs independently of the modem output", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(monitored_configuration("1|fake-output-b")) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    const auto snapshot = module.native_snapshot();
    CHECK(snapshot.playback_stream == 11U);
    CHECK(snapshot.monitor_stream == 12U);
    REQUIRE(snapshot.actual_monitor.has_value());

    // Both lanes admit operations at the same time: distinct endpoints,
    // distinct clocks, nothing mixed.
    REQUIRE(module.begin_playback(token(1U, 11U)) == ModuleStatus::ok);
    REQUIRE(module.begin_playback(token(2U, 12U)) == ModuleStatus::ok);

    std::vector<std::byte> modem_samples(480U * 4U, std::byte{0x11});
    std::vector<std::byte> monitor_samples(480U * 4U, std::byte{0x22});
    REQUIRE(module.submit_playback(token(1U, 11U), 0U, modem_samples) == ModuleStatus::ok);
    REQUIRE(module.submit_playback(token(2U, 12U), 0U, monitor_samples) == ModuleStatus::ok);
    REQUIRE(module.finish_playback(token(1U, 11U), 480U) == ModuleStatus::ok);
    REQUIRE(module.finish_playback(token(2U, 12U), 480U) == ModuleStatus::ok);

    REQUIRE(backend.pump_output(NativeAudioEndpoint::playback).is_ok());
    REQUIRE(backend.pump_output(NativeAudioEndpoint::monitor).is_ok());

    // Each physical stream carried ITS lane's bytes: no mixing anywhere.
    CHECK(std::memcmp(backend.last_playback_block(NativeAudioEndpoint::playback).data(), modem_samples.data(), modem_samples.size()) == 0);
    CHECK(std::memcmp(backend.last_playback_block(NativeAudioEndpoint::monitor).data(), monitor_samples.data(), monitor_samples.size()) == 0);

    CHECK(module.playback_progress(token(1U, 11U)).value().phase == AudioPlaybackPhase::played);
    CHECK(module.playback_progress(token(2U, 12U)).value().phase == AudioPlaybackPhase::played);
}

TEST_CASE("a monitor sharing the modem endpoint is exclusive, one stream, no mixing", "[standalone-terminal][standalone-st07b]")
{
    FakeAudioBackend backend{};
    NativeAudioModule module{backend};
    REQUIRE(module.configure(monitored_configuration("0|fake-output")) == ModuleStatus::ok);
    REQUIRE(module.start() == ModuleStatus::ok);

    // One underlying stream: the monitor slot never opened.
    CHECK(backend.output_open(NativeAudioEndpoint::playback));
    CHECK_FALSE(backend.output_open(NativeAudioEndpoint::monitor));
    REQUIRE(module.native_snapshot().actual_monitor.has_value()); // observed via the shared stream

    // The monitor yields busy to an active modem grant, and vice versa.
    REQUIRE(module.begin_playback(token(1U, 11U)) == ModuleStatus::ok);
    CHECK(module.begin_playback(token(2U, 12U)) == ModuleStatus::busy);
    REQUIRE(module.abort_playback(token(1U, 11U)) == ModuleStatus::ok);
    REQUIRE(module.begin_playback(token(3U, 12U)) == ModuleStatus::ok);
    CHECK(module.begin_playback(token(4U, 11U)) == ModuleStatus::busy);

    // The monitor's operation plays through the one shared physical stream.
    std::vector<std::byte> monitor_samples(480U * 4U, std::byte{0x66});
    REQUIRE(module.submit_playback(token(3U, 12U), 0U, monitor_samples) == ModuleStatus::ok);
    REQUIRE(module.finish_playback(token(3U, 12U), 480U) == ModuleStatus::ok);
    REQUIRE(backend.pump_output(NativeAudioEndpoint::playback).is_ok());
    CHECK(std::memcmp(backend.last_playback_block(NativeAudioEndpoint::playback).data(), monitor_samples.data(), monitor_samples.size()) == 0);
    CHECK(module.playback_progress(token(3U, 12U)).value().phase == AudioPlaybackPhase::played);
}

} // namespace
