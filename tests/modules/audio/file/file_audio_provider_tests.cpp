/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "terminal/module.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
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

namespace modem_test
{
namespace
{

using modem_app::terminal::AudioBlockInfo;
using modem_app::terminal::AudioEnd;
using modem_app::terminal::AudioInput;
using modem_app::terminal::AudioSourceStamp;
using modem_app::terminal::replay_pcm16_format;
using modem_app::terminal::FileAudio;
using modem_app::terminal::Module;
using modem_app::terminal::ModuleFactory;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::SessionStamp;

// The loader resolves the same build-tagged factory name that the provider
// exports; the generated header supplies the macro through module.hpp.
#define ST03B_STRINGIZE_IMPL(name) #name
#define ST03B_STRINGIZE(name) ST03B_STRINGIZE_IMPL(name)
constexpr const char* factory_name = ST03B_STRINGIZE(MODEM_TERMINAL_MODULE_FACTORY);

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
constexpr AudioSourceStamp source_stamp{test_stamp, 9U, 1U};

std::filesystem::path module_path()
{
    const auto* path = std::getenv("TERMINAL_ST03B_FILE_AUDIO_MODULE");
    REQUIRE(path != nullptr);
    std::filesystem::path result{path};
    REQUIRE(result.is_absolute());
    REQUIRE(std::filesystem::is_regular_file(result));
    return result;
}

struct Loaded
{
    Library library;
    ModuleFactory factory{};
};

Loaded load_module()
{
    Loaded loaded{Library{open_direct(module_path())}};
    REQUIRE(loaded.library);
    loaded.factory = factory_symbol(loaded.library.get());
    REQUIRE(loaded.factory != nullptr);
    return loaded;
}

// Every created root gets checked RequestStop -> Drain -> Release.
struct Root
{
    Module* module{};
    FileAudio* audio{};
    AudioInput* input{};
};

Root create_root(const Loaded& loaded)
{
    Root root{loaded.factory({test_stamp})};
    REQUIRE(root.module != nullptr);
    const auto roles = root.module->roles();
    REQUIRE(roles.audio != nullptr);
    CHECK(roles.ale_receive == nullptr);
    REQUIRE(roles.audio_input != nullptr);
    root.audio = roles.audio;
    root.input = roles.audio_input;
    return root;
}

void close_root(const Root& root)
{
    REQUIRE(root.module->request_stop() == ModuleStatus::ok);
    REQUIRE(root.module->drain() == ModuleStatus::ok);
    REQUIRE(root.module->Release() == ModuleStatus::ok);
}

// A minimal strict ST03B WAV: RIFF + fmt (mono PCM16 at 48 kHz) + data.
std::vector<unsigned char> wav_bytes(const std::vector<std::int16_t>& samples)
{
    const auto data_bytes = static_cast<std::uint32_t>(samples.size() * 2U);
    std::vector<unsigned char> bytes(44U + samples.size() * 2U);
    const auto put16 = [&bytes](std::size_t offset, std::uint16_t value)
    {
        bytes[offset] = static_cast<unsigned char>(value & 0xFFU);
        bytes[offset + 1U] = static_cast<unsigned char>(value >> 8U);
    };
    const auto put32 = [&bytes](std::size_t offset, std::uint32_t value)
    {
        for (std::size_t index = 0U; index < 4U; ++index)
        {
            bytes[offset + index] = static_cast<unsigned char>((value >> (8U * index)) & 0xFFU);
        }
    };
    std::memcpy(bytes.data(), "RIFF", 4U);
    put32(4U, 36U + data_bytes);
    std::memcpy(bytes.data() + 8U, "WAVEfmt ", 8U);
    put32(16U, 16U);
    put16(20U, 1U);
    put16(22U, 1U);
    put32(24U, modem_app::terminal::file_audio_rate_hz);
    put32(28U, modem_app::terminal::file_audio_rate_hz * 2U);
    put16(32U, 2U);
    put16(34U, 16U);
    std::memcpy(bytes.data() + 36U, "data", 4U);
    put32(40U, data_bytes);
    for (std::size_t index = 0U; index < samples.size(); ++index)
    {
        put16(44U + index * 2U, static_cast<std::uint16_t>(samples[index]));
    }
    return bytes;
}

std::string write_file(const char* name, const std::vector<unsigned char>& bytes)
{
    const auto path = (std::filesystem::temp_directory_path() / name).string();
    std::FILE* file = std::fopen(path.c_str(), "wb");
    REQUIRE(file != nullptr);
    REQUIRE(std::fwrite(bytes.data(), 1U, bytes.size(), file) == bytes.size());
    REQUIRE(std::fclose(file) == 0);
    return path;
}

std::vector<std::int16_t> ramp_samples(std::size_t count)
{
    std::vector<std::int16_t> samples(count);
    for (std::size_t index = 0U; index < count; ++index)
    {
        samples[index] = static_cast<std::int16_t>((static_cast<int>(index) * 37) % 32768 - 16384);
    }
    return samples;
}

TEST_CASE("file audio factory is inert and validates the stamp", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto loaded = load_module();
    CHECK(loaded.factory({SessionStamp{0U, 3U}}) == nullptr);
    CHECK(loaded.factory({SessionStamp{7U, 0U}}) == nullptr);

    // A configured-but-never-started root still takes checked cleanup.
    const auto root = create_root(loaded);
    CHECK(root.module->diagnostic().text.front() == '\0');
    close_root(root);
}

TEST_CASE("file audio configure copies exact absolute UTF-8 bytes only", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto loaded = load_module();
    const auto root = create_root(loaded);

    CHECK(root.audio->configure_file({}, source_stamp) == ModuleStatus::invalid);
    const std::string oversized(modem_app::terminal::file_audio_path_max_bytes + 1U, 'a');
    CHECK(root.audio->configure_file(oversized, source_stamp) == ModuleStatus::invalid);
    CHECK(root.audio->configure_file(std::string_view{"C:/tmp/a\0b.wav", 14U}, source_stamp) == ModuleStatus::invalid);
    CHECK(root.audio->configure_file("C:/tmp/\xC0\x80.wav", source_stamp) == ModuleStatus::invalid);     // overlong
    CHECK(root.audio->configure_file("C:/tmp/\xED\xA0\x80.wav", source_stamp) == ModuleStatus::invalid); // surrogate
    CHECK(root.audio->configure_file("C:/tmp/\xFF.wav", source_stamp) == ModuleStatus::invalid);
    CHECK(root.audio->configure_file("relative name.wav", source_stamp) == ModuleStatus::invalid);

    // Legal filename characters are copied exactly: spaces and equals signs stay.
    const auto good = write_file("st03b file=audio ok.wav", wav_bytes(ramp_samples(16U)));
    REQUIRE(root.audio->configure_file(good, source_stamp) == ModuleStatus::ok);
    REQUIRE(root.module->start() == ModuleStatus::ok);
    CHECK(root.audio->configure_file(good, source_stamp) == ModuleStatus::invalid); // configure only while stopped

    close_root(root);
    REQUIRE(std::filesystem::remove(good));
}

TEST_CASE("file audio start rejects malformed WAV input explicitly", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto loaded = load_module();
    const auto samples = ramp_samples(32U);

    struct Case
    {
        const char* name;
        std::size_t offset;
        std::uint32_t value;
        std::size_t value_bytes;
    };
    const auto bad = GENERATE(Case{"corrupt RIFF magic", 0U, 0x58585858U, 4U}, // XXXX
                              Case{"float format", 20U, 3U, 2U},               //
                              Case{"stereo", 22U, 2U, 2U},                     //
                              Case{"wrong rate", 24U, 8000U, 4U},              //
                              Case{"8-bit", 34U, 8U, 2U},                      //
                              Case{"zero data", 40U, 0U, 4U},                  //
                              Case{"odd data length", 40U, 63U, 4U},           //
                              Case{"data beyond RIFF boundary", 40U, 4096U, 4U});

    auto bytes = wav_bytes(samples);
    for (std::size_t index = 0U; index < bad.value_bytes; ++index)
    {
        bytes[bad.offset + index] = static_cast<unsigned char>((bad.value >> (8U * index)) & 0xFFU);
    }
    const auto path = write_file("st03b-file-audio-malformed.wav", bytes);

    const auto root = create_root(loaded);
    REQUIRE(root.module->start() == ModuleStatus::unavailable); // blocked before configure
    REQUIRE(root.audio->configure_file(path, source_stamp) == ModuleStatus::ok);
    INFO(bad.name);
    REQUIRE(root.module->start() == ModuleStatus::invalid);
    CHECK(root.module->diagnostic().text.front() != '\0');
    close_root(root);
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("file audio start reports I/O failures as failed with diagnostics", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto loaded = load_module();

    auto truncated = wav_bytes(ramp_samples(32U));
    truncated.resize(truncated.size() - 4U); // shorter than the declared RIFF length
    const auto short_path = write_file("st03b-file-audio-truncated.wav", truncated);
    const auto missing = (std::filesystem::temp_directory_path() / "st03b-file-audio-missing.wav").string();
    static_cast<void>(std::filesystem::remove(missing));

    const auto root = create_root(loaded);
    REQUIRE(root.audio->configure_file(missing, source_stamp) == ModuleStatus::ok);
    REQUIRE(root.module->start() == ModuleStatus::failed);
    CHECK(root.module->diagnostic().text.front() != '\0');
    REQUIRE(root.audio->configure_file(short_path, source_stamp) == ModuleStatus::ok);
    REQUIRE(root.module->start() == ModuleStatus::failed);
    close_root(root);
    REQUIRE(std::filesystem::remove(short_path));
}

TEST_CASE("file audio capture preserves PCM16 bytes and sticky typed EOF", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto loaded = load_module();
    constexpr std::size_t total = 1000U;
    const auto samples = ramp_samples(total);
    const auto path = write_file("st03b-file-audio-ramp.wav", wav_bytes(samples));

    const auto root = create_root(loaded);
    REQUIRE(root.audio->configure_file(path, source_stamp) == ModuleStatus::ok);
    REQUIRE(root.module->start() == ModuleStatus::ok);

    std::array<std::byte, 960U> buffer{};
    std::uint64_t position = 0U;
    while (position < total)
    {
        const auto captured = root.input->capture(buffer);
        REQUIRE(captured.has_value());
        const auto* block = std::get_if<AudioBlockInfo>(&*captured);
        REQUIRE(block != nullptr);
        const auto expected = std::min<std::uint64_t>(buffer.size() / 2U, total - position);
        CHECK(block->source == source_stamp);
        CHECK(block->format == replay_pcm16_format);
        CHECK(block->first_frame == position);
        REQUIRE(block->frames == expected);
        for (std::size_t index = 0U; index < block->frames; ++index)
        {
            const auto sample = static_cast<std::uint16_t>(samples[position + index]);
            REQUIRE(buffer[index * 2U] == static_cast<std::byte>(sample & 0xFFU));
            REQUIRE(buffer[index * 2U + 1U] == static_cast<std::byte>(sample >> 8U));
        }
        position += block->frames;
    }
    CHECK(position == total); // 480-frame pulls end in a partial final block of 40

    // Clean EOF is an owned position and preserves caller storage.
    buffer.fill(std::byte{0x55});
    const auto eof = root.input->capture(buffer);
    REQUIRE(eof.has_value());
    const auto* end = std::get_if<AudioEnd>(&*eof);
    REQUIRE(end != nullptr);
    CHECK(end->source == source_stamp);
    CHECK(end->end_frame == total);
    const auto again = root.input->capture(buffer);
    REQUIRE(again.has_value());
    REQUIRE(std::holds_alternative<AudioEnd>(*again));
    CHECK(std::get<AudioEnd>(*again).end_frame == total);
    CHECK(buffer.front() == std::byte{0x55});
    CHECK(buffer.back() == std::byte{0x55});

    close_root(root);

    // A fresh root replays the same finite stream from frame zero.
    const auto restarted = create_root(loaded);
    REQUIRE(restarted.audio->configure_file(path, source_stamp) == ModuleStatus::ok);
    REQUIRE(restarted.module->start() == ModuleStatus::ok);
    const auto first = restarted.input->capture(buffer);
    REQUIRE(first.has_value());
    REQUIRE(std::holds_alternative<AudioBlockInfo>(*first));
    CHECK(std::get<AudioBlockInfo>(*first).first_frame == 0U);
    close_root(restarted);
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("file audio capture validation and stop ordering stay checked", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto loaded = load_module();
    const auto path = write_file("st03b-file-audio-order.wav", wav_bytes(ramp_samples(960U)));

    const auto root = create_root(loaded);
    std::array<std::byte, modem_app::terminal::audio_block_max_bytes + 2U> oversized{};
    std::array<std::byte, 960U> buffer{};

    CHECK(root.input->capture(buffer).error() == ModuleStatus::invalid); // before Start
    CHECK(root.module->drain() == ModuleStatus::invalid);                // before Stop

    REQUIRE(root.audio->configure_file(path, source_stamp) == ModuleStatus::ok);
    REQUIRE(root.module->start() == ModuleStatus::ok);
    CHECK(root.input->capture(std::span<std::byte>{}).error() == ModuleStatus::invalid);
    CHECK(root.input->capture(oversized).error() == ModuleStatus::invalid);

    REQUIRE(root.input->capture(buffer).has_value());    // mid-file
    CHECK(root.module->Release() == ModuleStatus::busy); // before drain
    REQUIRE(root.module->request_stop() == ModuleStatus::ok);
    REQUIRE(root.module->request_stop() == ModuleStatus::ok); // idempotent
    CHECK(root.input->capture(buffer).error() == ModuleStatus::invalid);
    REQUIRE(root.module->drain() == ModuleStatus::ok);
    REQUIRE(root.module->Release() == ModuleStatus::ok);
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("file audio capture fault after Start latches failed without output", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto loaded = load_module();
    constexpr std::size_t total = 60000U;
    const auto path = write_file("st03b-file-audio-cutoff.wav", wav_bytes(ramp_samples(total)));

    const auto root = create_root(loaded);
    REQUIRE(root.audio->configure_file(path, source_stamp) == ModuleStatus::ok);
    REQUIRE(root.module->start() == ModuleStatus::ok);

    std::array<std::byte, 960U> buffer{};
    REQUIRE(root.input->capture(buffer).has_value());

    // Cut the declared data short behind the open reader: well before the
    // declared EOF a capture fails, preserves the caller's storage, and
    // cannot be retried as a success.
    std::error_code cut_error{};
    std::filesystem::resize_file(path, 44U + 6000U * 2U, cut_error);
    REQUIRE_FALSE(cut_error);
    buffer.fill(std::byte{0xA5});
    auto status = ModuleStatus::ok;
    std::uint64_t delivered = 480U;
    while (status == ModuleStatus::ok && delivered < total)
    {
        const auto captured = root.input->capture(buffer);
        if (!captured.has_value())
        {
            status = captured.error();
            break;
        }
        REQUIRE(std::holds_alternative<AudioBlockInfo>(*captured));
        delivered += std::get<AudioBlockInfo>(*captured).frames;
        buffer.fill(std::byte{0xA5});
    }
    REQUIRE(status == ModuleStatus::failed);
    CHECK(delivered < total);
    CHECK(root.input->capture(buffer).error() == ModuleStatus::failed); // latched
    CHECK(buffer.front() == std::byte{0xA5});
    CHECK(buffer.back() == std::byte{0xA5});
    CHECK(root.module->diagnostic().text.front() != '\0');

    close_root(root);
    REQUIRE(std::filesystem::remove(path));
}

TEST_CASE("file audio missing library fails to load explicitly", "[standalone-terminal][standalone-st03][standalone-st03b]")
{
    const auto missing = module_path().parent_path() / "missing file audio provider";
    const Library library{open_direct(missing)};
    CHECK_FALSE(library);
}

} // namespace
} // namespace modem_test
