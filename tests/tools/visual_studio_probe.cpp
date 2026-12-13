// Copyright (C) 2026 Paul R. Decker
// SPDX-License-Identifier: GPL-3.0-or-later
#include "module_registry.hpp"

#include <array>
#include <cstdio>
#include <cwchar>
#include <filesystem>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

int wmain(int argc, wchar_t* argv[])
{
    using namespace modem_app::terminal;
    if (argc != 3)
    {
        std::fputs("Usage: terminal_workspace_probe <matching-bin> <opposite-config-bin>\n", stderr);
        return 2;
    }
    const std::filesystem::path matching{argv[1]};
    const std::filesystem::path opposite{argv[2]};
    constexpr std::array names{L"terminal_file_audio_module.dll", L"terminal_native_audio_module.dll",      L"terminal_ale_module.dll",
                               L"terminal_icom_radio_module.dll", L"terminal_recording_module.dll",         L"terminal_logging_module.dll",
                               L"terminal_network_module.dll",    L"terminal_ale_local_station_module.dll", L"terminal_ale_remote_station_module.dll"};
    ModuleRegistry registry;
    for (const auto* name : names)
    {
        const auto loaded = registry.load(matching / name);
        if (!loaded || registry.close(*loaded) != ModuleStatus::ok)
        {
            std::fwprintf(stderr, L"Matching provider failed: %ls\n", name);
            return 1;
        }
        const auto rejected = registry.load(opposite / name);
        if (rejected || rejected.error() != ModuleStatus::incompatible)
        {
            std::fwprintf(stderr, L"Wrong configuration was not rejected as incompatible: %ls\n", name);
            return 1;
        }
    }
    constexpr std::array qt_libraries{TERMINAL_WORKSPACE_QT_CORE, TERMINAL_WORKSPACE_QT_GUI, TERMINAL_WORKSPACE_QT_WIDGETS, "plugins/platforms/" TERMINAL_WORKSPACE_QT_PLATFORM};
    std::array<HMODULE, qt_libraries.size()> qt_handles{};
    std::size_t index{};
    for (const auto* name : qt_libraries)
    {
        const auto path = matching / name;
        const auto library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library == nullptr)
        {
            std::fprintf(stderr, "Qt dependency failed: %s (Win32 %lu)\n", name, static_cast<unsigned long>(GetLastError()));
            return 1;
        }
        qt_handles[index++] = library;
    }
    while (index != 0U)
    {
        static_cast<void>(FreeLibrary(qt_handles[--index]));
    }
    std::printf("PASS: %zu matching providers loaded; %zu opposite-config providers rejected; Qt DLLs/platform resolved. Factory=%s\n", names.size(), names.size(), module_factory_symbol);
    return registry.shutdown() == ModuleStatus::ok ? 0 : 1;
}
