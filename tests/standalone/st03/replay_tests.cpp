/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "replay_session.hpp"
#include "platform/file_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <string_view>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;

std::filesystem::path input_path(const char* key)
{
    const auto* value = std::getenv(key);
    INFO(key);
    REQUIRE(value != nullptr);
    REQUIRE(*value != '\0');
    const std::filesystem::path path{value};
    REQUIRE(path.is_absolute());
    REQUIRE(std::filesystem::is_regular_file(path));
    return path;
}

ReplayPaths inputs()
{
    const auto package = std::filesystem::current_path();
    return {package / TERMINAL_FILE_AUDIO_LIBRARY, package / TERMINAL_ALE_LIBRARY, input_path("TERMINAL_ST03_WAV")};
}

AleRxProfile replay_profile()
{
    return {"ABC", "ion2g-call-48000-mono.wav", "recording", 7102000U};
}

TEST_CASE("Replay reaches EOF and restarts after Stop discards its unread observation", "[standalone-terminal][standalone-st03]")
{
    const auto paths = inputs();
    const auto profile = replay_profile();
    ModuleRegistry registry;
    ReplaySession replay{registry};
    const auto first = replay.start(paths, profile);
    REQUIRE(first);

    // The retained call is published by the decoder's EOF flush.
    // Leave that final copy unread so Stop has an ordinary replay outcome to retire.
    bool first_eof{};
    for (std::size_t attempt = 0U; attempt < 2000U; ++attempt)
    {
        const auto step = replay.step(*first);
        REQUIRE(step);
        if (*step == ReplayStep::eof)
        {
            first_eof = true;
            break;
        }
    }
    REQUIRE(first_eof);
    const auto before = replay.progress(*first);
    REQUIRE(before);
    CHECK(before->processed_frames == 912000U);
    CHECK(before->dropped_observations == 0U);
    REQUIRE(replay.stop() == ModuleStatus::ok);
    if (const auto discarded = replay.diagnostics().last.discarded_observations)
    {
        CHECK(*discarded == 1U);
    }

    const auto second = replay.start(paths, profile);
    REQUIRE(second);
    CHECK(*second != *first);
    const auto stale = replay.poll(*first);
    REQUIRE_FALSE(stale);
    CHECK(stale.error() == ModuleStatus::stale);
    const auto observer = replay.attach_audio_observer(*second);
    REQUIRE(observer);
    const auto initial = replay.step(*second);
    REQUIRE(initial);
    REQUIRE(*initial == ReplayStep::block);

    std::array<std::byte, 960U> observed_bytes{};
    const auto initial_audio = replay.take_audio_observer(*second, *observer, observed_bytes);
    REQUIRE(initial_audio);
    const auto* initial_block = std::get_if<AudioBlockInfo>(&*initial_audio);
    REQUIRE(initial_block != nullptr);
    CHECK(initial_block->source.session == *second);
    CHECK(initial_block->first_frame == 0U);
    CHECK(initial_block->frames == 480U);
    CHECK(initial_block->format == replay_pcm16_format);
    const auto metered = replay.input_snapshot(*second);
    REQUIRE(metered);
    REQUIRE(metered->meter);
    CHECK(metered->meter->source == initial_block->source);
    CHECK(metered->meter->end_frame == 480U);
    CHECK(metered->meter->rms_dbfs <= metered->meter->peak_dbfs);

    // Read an independent copy of the stored PCM for the observer byte check.
    modem_app::VectorFileSource fixture;
    REQUIRE(fixture.open_mono_wav(paths.wav, file_audio_rate_hz));
    std::array<std::byte, 960U> expected_bytes{};
    const auto expected = fixture.read_mono_wav_pcm16(expected_bytes);
    REQUIRE(expected);
    REQUIRE(expected.value() == initial_block->frames);
    CHECK(observed_bytes == expected_bytes);
    REQUIRE(fixture.close().is_ok());

    REQUIRE(replay.pause(*second, true) == ModuleStatus::ok);
    const auto paused = replay.step(*second);
    REQUIRE_FALSE(paused);
    CHECK(paused.error() == ModuleStatus::busy);
    const auto at_start = replay.progress(*second);
    REQUIRE(at_start);
    CHECK(at_start->processed_frames == file_audio_rate_hz / 100U);
    REQUIRE(replay.pause(*second, false) == ModuleStatus::ok);

    // A deliberately late observer gets its own loss marker before a later
    // block. ALE continues with the original source context and no loss.
    for (std::size_t count = 0U; count < 5U; ++count)
    {
        const auto step = replay.step(*second);
        REQUIRE(step);
        REQUIRE(*step == ReplayStep::block);
    }
    const auto loss = replay.take_audio_observer(*second, *observer, observed_bytes);
    REQUIRE(loss);
    const auto* gap = std::get_if<AudioDiscontinuity>(&*loss);
    REQUIRE(gap != nullptr);
    CHECK(gap->reason == AudioGapReason::subscriber_overflow);
    CHECK(gap->source == initial_block->source);
    REQUIRE(gap->lost_frames);
    CHECK(*gap->lost_frames > 0U);

    const auto resumed = replay.take_audio_observer(*second, *observer, observed_bytes);
    REQUIRE(resumed);
    const auto* resumed_block = std::get_if<AudioBlockInfo>(&*resumed);
    REQUIRE(resumed_block != nullptr);
    CHECK(resumed_block->first_frame == gap->next_frame);
    CHECK(resumed_block->source == gap->source);
    REQUIRE(replay.detach_audio_observer(*second, *observer) == ModuleStatus::ok);
    const auto detached = replay.take_audio_observer(*second, *observer, observed_bytes);
    REQUIRE_FALSE(detached);
    CHECK(detached.error() == ModuleStatus::stale);

    std::uint64_t calls{};
    std::optional<AleRxObservation> call;
    bool eof{};
    for (std::size_t attempt = 0U; attempt < 2000U; ++attempt)
    {
        const auto step = replay.step(*second);
        REQUIRE(step);
        for (auto observation = replay.poll(*second);; observation = replay.poll(*second))
        {
            REQUIRE(observation);
            if (!*observation)
            {
                break;
            }
            const auto& event = **observation;
            CHECK(event.session == *second);
            if (event.kind == AleRxObservationKind::call)
            {
                ++calls;
                call = event;
            }
        }
        if (*step == ReplayStep::eof)
        {
            eof = true;
            break;
        }
    }
    REQUIRE(eof);
    const auto done = replay.progress(*second);
    REQUIRE(done);
    CHECK(calls == 1U);
    CHECK(done->phase == AleRxPhase::eof);
    CHECK(done->processed_frames == 912000U);
    CHECK(done->dropped_observations == 0U);
    REQUIRE(replay.stop() == ModuleStatus::ok);

    // These values also survive provider-owned Release and library unload.
    REQUIRE(call);
    CHECK(call->sample_index == 899712U);
    CHECK(std::string_view{call->origin_address.data()} == "KG7HF");
    CHECK(std::string_view{call->destination_address.data()} == "ABC");
    CHECK(call->declared_frequency_hz == 7102000U);
    REQUIRE(call->frame);
    REQUIRE(call->frame->local_quality);
}

TEST_CASE("Replay startup rejects invalid inputs and leaves checked cleanup available", "[standalone-terminal][standalone-st03]")
{
    auto paths = inputs();
    auto profile = replay_profile();
    ModuleRegistry registry;
    ReplaySession replay{registry};
    const auto valid_wav = paths.wav;

#ifdef _WIN32
    paths.wav = valid_wav.parent_path() / std::wstring(1U, static_cast<wchar_t>(0xd800U));
    const auto invalid_native = replay.start(paths, profile);
    REQUIRE_FALSE(invalid_native);
    CHECK(invalid_native.error() == ModuleStatus::invalid);
    CHECK(replay.stage() == "validate WAV path");
    REQUIRE(replay.stop() == ModuleStatus::ok);
#endif

    paths.wav = paths.audio_module;
    auto result = replay.start(paths, profile);
    REQUIRE_FALSE(result);
    CHECK(result.error() == ModuleStatus::invalid);
    CHECK(replay.stage() == "open WAV input");
    REQUIRE(replay.stop() == ModuleStatus::ok);

    paths.wav = valid_wav.parent_path() / "missing ST03 WAV";
    result = replay.start(paths, profile);
    REQUIRE_FALSE(result);
    CHECK(result.error() == ModuleStatus::failed);
    CHECK(replay.stage() == "open WAV input");
    REQUIRE(replay.stop() == ModuleStatus::ok);

    paths.wav = valid_wav;
    paths.ale_module = paths.ale_module.parent_path() / "missing ST03 ALE provider";
    result = replay.start(paths, profile);
    REQUIRE_FALSE(result);
    CHECK(result.error() == ModuleStatus::unavailable);
    CHECK(replay.stage() == "load ALE provider");
    REQUIRE(replay.stop() == ModuleStatus::ok);

    // The file input also reaches its real EOF without loading an ALE module
    // or attaching any subscriber. The deliberately missing ALE path remains.
    const auto file_only = replay.start(paths, std::nullopt);
    REQUIRE(file_only);
    CHECK(replay.ale_audio_subscription().value == 0U);
    const auto before_route = replay.step(*file_only);
    REQUIRE(before_route);
    REQUIRE(*before_route == ReplayStep::block);
    auto original_input = replay.input_snapshot(*file_only);
    REQUIRE(original_input);
    CHECK(original_input->next_frame == 480U);
    const auto route_module = inputs().ale_module;
    REQUIRE(replay.route_ale(*file_only, route_module, profile) == ModuleStatus::ok);
    const auto next = replay.step(*file_only);
    REQUIRE(next);
    REQUIRE(*next == ReplayStep::block);
    const auto routed = replay.progress(*file_only);
    REQUIRE(routed);
    CHECK(routed->processed_frames == 480U);
    const auto same_input = replay.input_snapshot(*file_only);
    REQUIRE(same_input);
    CHECK(same_input->source == original_input->source);
    CHECK(same_input->next_frame == 960U);
    REQUIRE(replay.route_ale(*file_only, route_module, std::nullopt) == ModuleStatus::ok);
    CHECK(replay.ale_audio_subscription().value == 0U);
    bool file_eof{};
    for (std::size_t attempt = 0U; attempt < 2000U; ++attempt)
    {
        const auto step = replay.step(*file_only);
        REQUIRE(step);
        if (*step == ReplayStep::eof)
        {
            file_eof = true;
            break;
        }
    }
    REQUIRE(file_eof);
    const auto input = replay.input_snapshot(*file_only);
    REQUIRE(input);
    CHECK(input->phase == AudioStreamPhase::eof);
    CHECK(input->next_frame == 912000U);
    REQUIRE(replay.stop() == ModuleStatus::ok);
}
} // namespace
} // namespace modem_test
