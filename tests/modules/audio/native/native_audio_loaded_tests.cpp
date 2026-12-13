/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07B: the REAL fake-backend provider library loaded through the
// coordinated factory, driven only through the public module contract -
// the loaded-DLL proof that roles() exposes the producer-owned audio views.
// No physical device exists anywhere behind this library.
#include "terminal/audio.hpp"
#include "terminal/module.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <variant>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace
{

using modem_app::terminal::AudioCaptureResult;
using modem_app::terminal::AudioDeviceDescriptor;
using modem_app::terminal::AudioDeviceId;
using modem_app::terminal::AudioDirection;
using modem_app::terminal::AudioEncoding;
using modem_app::terminal::AudioEndpointSelection;
using modem_app::terminal::AudioFormat;
using modem_app::terminal::AudioPending;
using modem_app::terminal::AudioPlaybackPhase;
using modem_app::terminal::AudioPlaybackToken;
using modem_app::terminal::AudioStreamPhase;
using modem_app::terminal::Module;
using modem_app::terminal::ModuleFactory;
using modem_app::terminal::ActivityIdentity;
using modem_app::terminal::AudioSupervisionActivity;
using modem_app::terminal::ModuleActivityPublication;
using modem_app::terminal::ProgressUpdate;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::NativeAudioConfiguration;
using modem_app::terminal::SessionStamp;

#define ST07B_STRINGIZE_IMPL(name) #name
#define ST07B_STRINGIZE(name) ST07B_STRINGIZE_IMPL(name)
constexpr const char* factory_name = ST07B_STRINGIZE(MODEM_TERMINAL_MODULE_FACTORY);

#if defined(_WIN32)
struct DirectCloser
{
    using pointer = HMODULE;
    void operator()(HMODULE handle) const noexcept { static_cast<void>(FreeLibrary(handle)); }
};
auto open_direct(const std::filesystem::path& path)
{
    return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}
auto factory_symbol(HMODULE handle)
{
    return std::bit_cast<ModuleFactory>(GetProcAddress(handle, factory_name));
}
#else
struct DirectCloser
{
    void operator()(void* handle) const noexcept { static_cast<void>(dlclose(handle)); }
};
auto open_direct(const std::filesystem::path& path)
{
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}
auto factory_symbol(void* handle)
{
    return std::bit_cast<ModuleFactory>(dlsym(handle, factory_name));
}
#endif

using Library = std::unique_ptr<void, DirectCloser>;

constexpr SessionStamp test_stamp{7U, 3U};

[[nodiscard]] std::filesystem::path module_path()
{
    const auto* path = std::getenv("TERMINAL_ST07B_NATIVE_AUDIO_FAKE_MODULE");
    REQUIRE(path != nullptr);
    std::filesystem::path result{path};
    REQUIRE(result.is_absolute());
    REQUIRE(std::filesystem::is_regular_file(result));
    return result;
}

[[nodiscard]] AudioDeviceId loaded_device_id(const char* text)
{
    AudioDeviceId id{};
    std::memcpy(id.value.data(), text, std::strlen(text));
    return id;
}

TEST_CASE("the loaded fake provider exposes the Audio views and a full lifecycle", "[standalone-terminal][standalone-st07b]")
{
    const Library library{open_direct(module_path())};
    REQUIRE(library);
    const ModuleFactory factory = factory_symbol(library.get());
    REQUIRE(factory != nullptr);

    // The factory is inert and rejects a zero stamp.
    CHECK(factory({}) == nullptr);
    ProgressUpdate capture_progress;
    ProgressUpdate render_progress;
    const auto copy_progress = [](void* storage, const ProgressUpdate& update) noexcept
    {
        *static_cast<ProgressUpdate*>(storage) = update;
        return true;
    };
    const ActivityIdentity capture_activity{11U, test_stamp, 1U, 1U};
    const ActivityIdentity render_activity{11U, test_stamp, 1U, 2U};
    const std::array publications{
        ModuleActivityPublication{static_cast<std::uint32_t>(AudioSupervisionActivity::capture), capture_activity, {&capture_progress, copy_progress}},
        ModuleActivityPublication{static_cast<std::uint32_t>(AudioSupervisionActivity::playback), render_activity, {&render_progress, copy_progress}},
    };
    Module* module = factory({test_stamp, publications});
    REQUIRE(module != nullptr);

    // RoleViews carry BOTH producer-owned audio views.
    const auto roles = module->roles();
    REQUIRE(roles.audio_input != nullptr);
    REQUIRE(roles.native_audio != nullptr);
    CHECK(roles.audio == nullptr);
    CHECK(roles.ale_receive == nullptr);
    CHECK(roles.radio == nullptr);

    // Control surface through the loaded views only.
    std::array<AudioDeviceDescriptor, 8U> devices{};
    const auto listed = roles.native_audio->enumerate(AudioDirection::capture, devices);
    REQUIRE(listed);
    CHECK(listed.value().count == 3U);

    const AudioFormat capture_format{48000U,
                                     AudioEncoding::ieee_float,
                                     modem_app::terminal::AudioByteOrder::little_endian,
                                     32U,
                                     32U,
                                     modem_app::terminal::AudioBitAlignment::least_significant,
                                     1U,
                                     {modem_app::terminal::AudioChannel::mono}};
    CHECK(roles.native_audio->supports(AudioDirection::capture, {loaded_device_id("0|fake-input"), capture_format}) == ModuleStatus::ok);

    NativeAudioConfiguration configuration{};
    configuration.source = {.session = test_stamp, .source = 5U, .epoch = 0U};
    configuration.playback_stream = 11U;
    configuration.capture = AudioEndpointSelection{loaded_device_id("0|fake-input"), capture_format};
    AudioFormat playback_format = capture_format;
    playback_format.encoding = AudioEncoding::signed_pcm;
    playback_format.container_bits = 16U;
    playback_format.valid_bits = 16U;
    playback_format.channels = 2U;
    playback_format.channel_order = {modem_app::terminal::AudioChannel::front_left, modem_app::terminal::AudioChannel::front_right};
    configuration.playback = AudioEndpointSelection{loaded_device_id("0|fake-output"), playback_format};
    REQUIRE(roles.native_audio->configure(configuration) == ModuleStatus::ok);
    REQUIRE(module->start() == ModuleStatus::ok);

    const auto snapshot = roles.native_audio->native_snapshot();
    REQUIRE(snapshot.actual_capture.has_value());
    CHECK(snapshot.actual_capture->format == capture_format); // requested vs actual, exact
    REQUIRE(snapshot.actual_playback.has_value());

    // The loaded fake provider is self-pumping: each capture call delivers
    // one deterministic source block through the public AudioInput.
    std::vector<std::byte> output(4096U);
    const auto captured = roles.audio_input->capture(output);
    REQUIRE(captured);
    REQUIRE(std::holds_alternative<modem_app::terminal::AudioBlockInfo>(captured.value()));
    const auto& block = std::get<modem_app::terminal::AudioBlockInfo>(captured.value());
    CHECK(block.first_frame == 0U);
    CHECK(block.frames == 480U);
    CHECK(block.format == capture_format);
    CHECK(roles.audio_input->input_snapshot().phase == AudioStreamPhase::running);
    CHECK(capture_progress.identity == capture_activity);
    CHECK(capture_progress.position == 1U);
    CHECK(render_progress.position == 0U);

    // The playback grant admits one producer and tracks submissions.
    const AudioPlaybackToken token{.session = test_stamp, .stream = 11U, .request = 1U};
    REQUIRE(roles.native_audio->begin_playback(token) == ModuleStatus::ok);
    std::vector<std::byte> samples(64U * 4U, std::byte{0x2A});
    REQUIRE(roles.native_audio->submit_playback(token, 0U, samples) == ModuleStatus::ok);
    CHECK(render_progress.position == 0U); // accepted bytes are not completion
    REQUIRE(roles.native_audio->finish_playback(token, 64U) == ModuleStatus::ok);
    // finish pumps the loaded fake to ACTUAL completion: played progress is
    // observed payload, and the observed completion frees the grant.
    const auto progress = roles.native_audio->playback_progress(token);
    REQUIRE(progress);
    CHECK(progress.value().submitted_frames == 64U);
    CHECK(progress.value().played_frames == 64U);
    CHECK(progress.value().phase == AudioPlaybackPhase::played);
    CHECK(render_progress.identity == render_activity);
    CHECK(render_progress.position == 1U);
    const AudioPlaybackToken second_token{.session = test_stamp, .stream = 11U, .request = 2U};
    REQUIRE(roles.native_audio->begin_playback(second_token) == ModuleStatus::ok);

    // Checked retirement through the public lifecycle, then a fresh root.
    REQUIRE(module->request_stop() == ModuleStatus::ok);
    REQUIRE(module->drain() == ModuleStatus::ok);
    REQUIRE(module->Release() == ModuleStatus::ok);

    Module* second = factory({test_stamp});
    REQUIRE(second != nullptr);
    CHECK(second->roles().native_audio != nullptr);
    REQUIRE(second->request_stop() == ModuleStatus::ok);
    REQUIRE(second->drain() == ModuleStatus::ok);
    REQUIRE(second->Release() == ModuleStatus::ok);
}

} // namespace
