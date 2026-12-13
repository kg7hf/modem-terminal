# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST11 Network: a loadable HttpClient provider on the coordinated module
# contract. WinHTTP on Windows (the SDK's own library, linked privately) and
# libcurl's multi interface elsewhere; nothing here parses HTTP or TLS itself.
# Nothing links its objects; consumers load the library through the versioned
# factory symbol.
find_package(Threads REQUIRED)
if(WIN32)
    set(_network_transport winhttp_transport.cpp)
    set(_network_libraries winhttp)
else()
    # The development package (for example libcurl4-openssl-dev) and the
    # system CA store are required: a missing libcurl fails the configure
    # rather than leaving the provider silently out of the package. Once it
    # has used libcurl the module pins itself resident (dlopen RTLD_NODELETE),
    # so it is stopped and released but never unloaded before process exit.
    find_package(CURL REQUIRED)
    set(_network_transport curl_transport.cpp)
    set(_network_libraries CURL::libcurl ${CMAKE_DL_LIBS})
endif()

add_library(terminal_network_module MODULE
    http_client_module.cpp
    network_provider.cpp
    ${_network_transport})
target_link_libraries(terminal_network_module PRIVATE terminal_module_contract Threads::Threads ${_network_libraries})
set_target_properties(terminal_network_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
# Installed beside the other providers. Its only native dependency is the
# system's own: WinHTTP ships with Windows, and libcurl with its CA store comes
# from the Linux or macOS system packages, never bundled from elsewhere.
install(TARGETS terminal_network_module RUNTIME DESTINATION bin LIBRARY DESTINATION bin)

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/network" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()
