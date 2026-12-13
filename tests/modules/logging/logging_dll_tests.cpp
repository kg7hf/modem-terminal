/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST09B: the actual logging library, loaded through its versioned factory, with
// the production writer and a real temporary file. No registry is involved, so
// this proves the library and its lifecycle, not the host's wiring.
#include "terminal/module.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace
{

using modem_app::terminal::LogCategory;
using modem_app::terminal::LogLevel;
using modem_app::terminal::LogRecord;
using modem_app::terminal::Logging;
using modem_app::terminal::LoggingFileState;
using modem_app::terminal::Module;
using modem_app::terminal::ModuleFactory;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::SessionStamp;

constexpr auto settle_limit = std::chrono::seconds{5};

[[nodiscard]] bool eventually(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + settle_limit;
    while (!condition())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

// The library stays loaded for the whole test; it is unloaded only after every
// module it made was released.
class Library
{
public:
    explicit Library(const char* path)
    {
#if defined(_WIN32)
        mHandle = LoadLibraryA(path);
        if (mHandle != nullptr)
        {
            mFactory = reinterpret_cast<ModuleFactory>(reinterpret_cast<void*>(GetProcAddress(mHandle, modem_app::terminal::module_factory_symbol)));
        }
#else
        mHandle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (mHandle != nullptr)
        {
            mFactory = reinterpret_cast<ModuleFactory>(dlsym(mHandle, modem_app::terminal::module_factory_symbol));
        }
#endif
    }
    ~Library()
    {
#if defined(_WIN32)
        if (mHandle != nullptr)
        {
            FreeLibrary(mHandle);
        }
#else
        if (mHandle != nullptr)
        {
            dlclose(mHandle);
        }
#endif
    }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    [[nodiscard]] ModuleFactory factory() const noexcept { return mFactory; }

private:
#if defined(_WIN32)
    HMODULE mHandle{};
#else
    void* mHandle{};
#endif
    ModuleFactory mFactory{};
};

[[nodiscard]] LogRecord record(const char* text, LogCategory category, std::uint64_t session)
{
    LogRecord out{};
    out.level = LogLevel::info;
    out.category = category;
    out.session = session;
    std::snprintf(out.message.data(), out.message.size(), "%s", text);
    return out;
}

[[nodiscard]] std::string read_file(const std::filesystem::path& path)
{
    std::string text;
    std::FILE* file = std::fopen(path.string().c_str(), "rb");
    if (file == nullptr)
    {
        return text;
    }
    std::array<char, 4096U> chunk{};
    std::size_t got = 0U;
    while ((got = std::fread(chunk.data(), 1U, chunk.size(), file)) > 0U)
    {
        text.append(chunk.data(), got);
    }
    static_cast<void>(std::fclose(file));
    return text;
}

// submit() answers busy, keeping nothing, while the worker holds the lock for
// an instant; re-submitting cannot duplicate a record.
[[nodiscard]] ModuleStatus admit(Logging& logging, const LogRecord& entry)
{
    for (int attempt = 0; attempt < 1000; ++attempt)
    {
        const auto status = logging.submit(entry);
        if (status != ModuleStatus::busy)
        {
            return status;
        }
    }
    return ModuleStatus::busy;
}

void retire(Module& module)
{
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.drain() != ModuleStatus::busy; }));
    REQUIRE(module.drain() == ModuleStatus::ok);
}

TEST_CASE("The loaded logging library logs copied records to a new file and retires cleanly", "[standalone-terminal][standalone-st09b]")
{
    Library library{TERMINAL_LOGGING_MODULE};
    REQUIRE(library.factory() != nullptr);
    CHECK(library.factory()({SessionStamp{0U, 1U}}) == nullptr);

    std::error_code ignored;
    const auto folder = std::filesystem::temp_directory_path(ignored) / ("st09b-dll-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(folder, ignored);
    const auto path = folder / "station.log";
    const auto utf8 = path.string();

    {
        Module* module = library.factory()({SessionStamp{1U, 1U}});
        REQUIRE(module != nullptr);
        Logging* logging = module->roles().logging;
        REQUIRE(logging != nullptr);
        CHECK(module->roles().recording == nullptr);
        REQUIRE(module->start() == ModuleStatus::ok);
        REQUIRE(logging->set_file(utf8) == ModuleStatus::ok);
        REQUIRE(eventually([&] { return logging->snapshot().file == LoggingFileState::writing; }));

        REQUIRE(admit(*logging, record("ALE call KG7HF->ABC", LogCategory::session, 21U)) == ModuleStatus::ok);
        REQUIRE(admit(*logging, record("generic host event", LogCategory::host, 21U)) == ModuleStatus::ok);
        REQUIRE(eventually([&] { return logging->snapshot().written == 2U; }));
        std::array<LogRecord, 4U> shown{};
        REQUIRE(logging->drain_display(shown) == 2U);
        CHECK(shown[0].sequence == 1U);
        CHECK(shown[1].sequence == 2U);

        CHECK(module->Release() == ModuleStatus::busy); // never unloads a live writer
        retire(*module);
        const auto final_state = logging->snapshot();
        CHECK(final_state.file == LoggingFileState::disabled);
        CHECK(final_state.file_fault == ModuleStatus::ok);
        CHECK(final_state.accepted == 2U);
        CHECK(final_state.written == 2U);
        REQUIRE(module->Release() == ModuleStatus::ok);
    }

    const auto text = read_file(path);
    CHECK(text.find("\"seq\":1,") != std::string::npos);
    CHECK(text.find("\"session\":21") != std::string::npos);
    CHECK(text.find("ALE call KG7HF->ABC") != std::string::npos);
    CHECK(text.find("generic host event") != std::string::npos);

    {
        // The same name again: refused, and the earlier log is untouched.
        Module* module = library.factory()({SessionStamp{2U, 1U}});
        REQUIRE(module != nullptr);
        Logging* logging = module->roles().logging;
        REQUIRE(module->start() == ModuleStatus::ok);
        REQUIRE(logging->set_file(utf8) == ModuleStatus::ok);
        REQUIRE(eventually([&] { return logging->snapshot().file == LoggingFileState::failed; }));
        CHECK(logging->snapshot().file_fault == ModuleStatus::unavailable);
        REQUIRE(admit(*logging, record("display only", LogCategory::host, 22U)) == ModuleStatus::ok);
        retire(*module);
        REQUIRE(module->Release() == ModuleStatus::ok);
    }
    CHECK(read_file(path) == text);
    std::filesystem::remove_all(folder, ignored);
}

} // namespace
