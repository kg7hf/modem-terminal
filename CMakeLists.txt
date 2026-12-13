# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# =============================================================================
# ModemTerminal - standalone Qt operator and loadable audio/radio/waveform
# providers, plus the retained legacy headless and Win32 applications.
# All consume an installed ModemCore package; embedded firmware is a separate
# consumer of that core. Shared adapters live in os/, platform/ and shared/;
# legacy application and native host composition live in legacy/.
# =============================================================================
cmake_minimum_required(VERSION 3.25)
project(ModemTerminal VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE "Enable the local Visual Studio Debug/Release workspace" OFF)
include(cmake/TerminalToolchain.cmake)

option(MODEM_TERMINAL_BUILD_LEGACY "Not available in the public 2G package" OFF)
option(MODEM_TERMINAL_BUILD_TESTS "Build tests for the selected terminal configuration" ON)
option(MODEM_TERMINAL_BUILD_API_FIXTURE "Enable the Win32 developer-only synthetic module API fixture" OFF)
option(MODEM_TERMINAL_DEVELOPMENT_LOGGING "Enable automatic verbose diagnostics in development builds" ON)

option(MODEM_TERMINAL_BUILD_SHELL_ONLY "Build only the empty standalone Qt shell and its lifecycle test" OFF)
option(MODEM_TERMINAL_BUILD_OPERATOR "Build the standalone Qt ALE operator" ON)
# Optional: the HTTP client provider. WinHTTP on Windows; on Linux and macOS it
# needs the libcurl development package. Off, nothing depends on libcurl.
option(MODEM_TERMINAL_BUILD_NETWORK "Build the optional HttpClient network provider" ON)

if(MODEM_TERMINAL_BUILD_LEGACY OR MODEM_TERMINAL_BUILD_API_FIXTURE)
    message(FATAL_ERROR "Legacy applications and the synthetic API fixture are not included in the public 2G package.")
endif()

if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE AND
   (NOT MODEM_TERMINAL_BUILD_OPERATOR OR MODEM_TERMINAL_BUILD_LEGACY OR MODEM_TERMINAL_BUILD_SHELL_ONLY))
    message(FATAL_ERROR "The development workspace requires the standalone operator and disables legacy/shell-only graphs.")
endif()

if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE)
    # Reject before any child-directory install can copy a Debug provider.
    install(CODE [[
        if(NOT CMAKE_INSTALL_CONFIG_NAME STREQUAL "Release")
            message(FATAL_ERROR "The development workspace installs Release only; Debug CRTs stay local.")
        endif()
    ]])
endif()

if(MODEM_TERMINAL_BUILD_SHELL_ONLY AND MODEM_TERMINAL_BUILD_OPERATOR)
    message(FATAL_ERROR "Select either the empty shell or the ALE operator in this build directory.")
endif()

if(MODEM_TERMINAL_BUILD_SHELL_ONLY)
    if(MODEM_TERMINAL_BUILD_TESTS)
        enable_testing()
    endif()
    add_subdirectory(apps/terminal)
    return()
endif()

# No core source checkout is required. CMAKE_PREFIX_PATH or ModemCore_DIR selects
# a package built with a compatible compiler, architecture, runtime and profile.
set(_modem_components Common RuntimeOptions Api M141)
if(MODEM_TERMINAL_BUILD_LEGACY)
    list(APPEND _modem_components M110A)
endif()
if(MODEM_TERMINAL_BUILD_API_FIXTURE)
    if(NOT WIN32 OR NOT MODEM_TERMINAL_BUILD_LEGACY)
        message(FATAL_ERROR "MODEM_TERMINAL_BUILD_API_FIXTURE requires the legacy Win32 UI.")
    endif()
    list(APPEND _modem_components ContractFixture)
endif()
find_package(ModemCore 0.3.0 CONFIG REQUIRED COMPONENTS ${_modem_components})
unset(_modem_components)
# Radio control (the brand-neutral Radio and Icom CI-V) is the shared radio-control-full
# library, which the modem firmware uses too. It depends only on the C++ standard library.
# CMAKE_PREFIX_PATH or RadioControl_DIR selects an installed package.
find_package(RadioControl 0.1 CONFIG REQUIRED)

# Terminal-owned warning policy. The core exports only its public runtime and
# header-layout requirements, not the core project's private options target.
add_library(modem_project_options INTERFACE)
target_link_libraries(modem_project_options INTERFACE Modem::RuntimeOptions)
if(MSVC)
    target_compile_options(modem_project_options INTERFACE /W4 /WX /permissive-)
else()
    target_compile_options(modem_project_options INTERFACE
        -Wall -Wextra -Wpedantic -Werror -Wdouble-promotion -Wno-error=double-promotion)
endif()

# Coverage build, as the core's. Off by default; a local audit turns it on with
# -DMODEM_COVERAGE=ON (GCC or Clang). The gcov instrumentation rides on the project
# options, so only the terminal's own targets are instrumented, never the core package.
# Use a Debug build directory of its own: -O0 keeps every line attributable, and the
# .gcda files land beside the objects. Read them with gcov (ships with GCC) or gcovr.
option(MODEM_COVERAGE "Instrument the project's own targets for gcov coverage" OFF)
if(MODEM_COVERAGE)
    if(MSVC)
        message(WARNING "MODEM_COVERAGE=ON is for GCC and Clang; MSVC builds are not instrumented")
    else()
        target_compile_options(modem_project_options INTERFACE --coverage -O0 -g)
        target_link_options(modem_project_options INTERFACE --coverage)
        message(STATUS "gcov coverage instrumentation ON for the project's own targets")
    endif()
endif()

include(shared/station/ale_contract.cmake)
# The portable ALE station engine: the same source portable/ builds.
set(MODEM_STATION_OPTIONS_TARGET modem_project_options)
include(shared/station/station_engine.cmake)
# These portable archives feed desktop shared providers; firmware chooses its own PIC policy.
set_target_properties(modem_station_engine modem_ale_station_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
include(cmake/TerminalModuleContract.cmake)
add_subdirectory(framework)
if(MODEM_TERMINAL_BUILD_TESTS)
    enable_testing()
    include(tests/cmake/TerminalTesting.cmake)
    add_subdirectory(tests/framework)
endif()

if(MODEM_TERMINAL_BUILD_LEGACY)
    add_subdirectory(legacy/os)
endif()
add_subdirectory(platform)
if(MODEM_TERMINAL_BUILD_LEGACY)
    add_subdirectory(legacy/platform)
endif()
add_subdirectory(shared/radio)
add_subdirectory(shared/host)
add_subdirectory(shared/logging)
add_subdirectory(shared/audio)
add_subdirectory(shared/ale)
add_subdirectory(shared/station)
add_subdirectory(shared/remote_modem)
add_subdirectory(shared/reporting)
set(TERMINAL_ST03_ION2G_WAV "" CACHE FILEPATH "Required independent ION2G WAV for ST03 replay tests")
add_subdirectory(modules/audio/file)
add_subdirectory(modules/audio/native)
add_subdirectory(modules/waveform/ale)
add_subdirectory(modules/radio/icom)
add_subdirectory(modules/recording)
add_subdirectory(modules/station/ale_local)
add_subdirectory(modules/station/ale_remote)
add_subdirectory(modules/logging)
if(MODEM_TERMINAL_BUILD_NETWORK)
    add_subdirectory(modules/network)
endif()
add_subdirectory(shared/replay)
add_subdirectory(apps/replay)
if(MSVC)
    add_dependencies(terminal_native_audio_module terminal_st03_runtime)
endif()
add_subdirectory(apps/terminal)
if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory(tests/platform)
    add_subdirectory(tests/shared/host)
    add_subdirectory(tests/shared/ale)
    add_subdirectory(tests/shared/station)
    add_subdirectory(tests/shared/remote_modem)
    add_subdirectory(tests/shared/logging)
    add_subdirectory(tests/shared/reporting)
    add_subdirectory(tests/standalone/st03)
    add_subdirectory(tests/standalone/st06b)
    add_subdirectory(tests/standalone/st07b)
endif()
if(MODEM_TERMINAL_BUILD_LEGACY)
    # Preserve build/app for existing launchers and the shared MinGW runtime.
    add_subdirectory(legacy/app app)
    if(MODEM_TERMINAL_BUILD_TESTS)
        add_subdirectory(legacy/tests tests)
    endif()
endif()

include(cmake/TerminalDevelopmentWorkspace.cmake)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PublicNotices.cmake")
