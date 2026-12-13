# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# One configured host/provider graph, with a single versioned factory.
set(TERMINAL_MODULE_FACTORY terminal_create_module_v18)
get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT MODEM_TERMINAL_DEVELOPMENT_WORKSPACE AND (_multi_config OR NOT CMAKE_BUILD_TYPE STREQUAL "Release"))
    message(FATAL_ERROR "Build the coordinated module package in a separate single-config Release directory (Ninja).")
endif()
configure_file("${PROJECT_SOURCE_DIR}/cmake/module_build.hpp.in"
    "${PROJECT_BINARY_DIR}/generated/terminal/module_build.hpp" @ONLY)
if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE)
    file(GENERATE OUTPUT "${PROJECT_BINARY_DIR}/terminal-toolchain-$<CONFIG>.txt" CONTENT
        "${CMAKE_SYSTEM_NAME};${CMAKE_CXX_COMPILER_ID};${CMAKE_CXX_COMPILER_VERSION};$<CONFIG>;$<IF:$<CONFIG:Debug>,MultiThreadedDebugDLL,MultiThreadedDLL>;iterator=$<IF:$<CONFIG:Debug>,2,0>;C++23;no-exceptions;no-rtti\nfactory=${TERMINAL_MODULE_FACTORY}$<$<CONFIG:Debug>:_msvc194435215_mdd_iterator2>\n")
else()
    file(WRITE "${PROJECT_BINARY_DIR}/terminal-toolchain.txt"
        "${CMAKE_SYSTEM_NAME};${CMAKE_CXX_COMPILER_ID};${CMAKE_CXX_COMPILER_VERSION};${CMAKE_BUILD_TYPE};${CMAKE_MSVC_RUNTIME_LIBRARY};C++23;no-exceptions;no-rtti\nfactory=${TERMINAL_MODULE_FACTORY}\n")
endif()
add_library(terminal_module_contract INTERFACE)
target_include_directories(terminal_module_contract INTERFACE
    "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}" "${PROJECT_BINARY_DIR}/generated")
target_link_libraries(terminal_module_contract INTERFACE modem_project_options ModemTerminal::StationContract)

if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE)
    target_compile_definitions(terminal_module_contract INTERFACE
        MODEM_TERMINAL_DEVELOPMENT_DEBUG=$<CONFIG:Debug>)
endif()
