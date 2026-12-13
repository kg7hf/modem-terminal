# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# One compiler and shared C++ runtime per delivered host/provider package.
# Requalify these version pins together; do not mix independently built modules.
if(WIN32)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR
       NOT CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "19.44.35215.0")
        message(FATAL_ERROR "Windows terminal requires MSVC 19.44.35215 (Qt 6.8.3 msvc2022_64). Rebuild core and all providers with this toolchain.")
    endif()
    if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE)
        if(NOT CMAKE_GENERATOR STREQUAL "Visual Studio 17 2022" OR
           NOT CMAKE_CONFIGURATION_TYPES STREQUAL "Debug;Release")
            message(FATAL_ERROR "Use tools/configure_visual_studio.ps1 for the Debug/Release workspace.")
        endif()
        set(_terminal_runtime "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    else()
        set(_terminal_runtime MultiThreadedDLL)
    endif()
    if(DEFINED CMAKE_MSVC_RUNTIME_LIBRARY AND NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL _terminal_runtime)
        message(FATAL_ERROR "The selected terminal configuration requires CMAKE_MSVC_RUNTIME_LIBRARY=${_terminal_runtime}.")
    endif()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "${_terminal_runtime}")
    # The core runtime interface and shell options both disable exceptions.
    string(REGEX REPLACE "(^| )/EHsc( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR
       NOT CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "14.2.0")
        message(FATAL_ERROR "Linux terminal requires GCC 14.2.0 and its shared libstdc++ runtime. Build core and all providers with g++-14.")
    endif()
else()
    message(STATUS "Native ${CMAKE_SYSTEM_NAME} terminal toolchain is not yet qualified for distribution.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The qualified terminal packages use a 64-bit host and providers.")
endif()

if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE AND NOT WIN32)
    message(FATAL_ERROR "The Visual Studio development workspace requires Windows.")
endif()
