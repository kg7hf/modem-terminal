# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Existing shared regressions are available with legacy enabled or disabled.
add_executable(capture_timeline_tests capture_timeline_tests.cpp)

target_include_directories(capture_timeline_tests PRIVATE ${PROJECT_SOURCE_DIR})

target_link_libraries(capture_timeline_tests PRIVATE modem_project_options Catch2::Catch2WithMain)

# Preserve the retained executable paths and matching MinGW runtime after relocation.
foreach(_shared_test capture_timeline_tests)
    set_target_properties(${_shared_test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
    if(MINGW)
        get_filename_component(_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        foreach(_dll libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll)
            if(EXISTS "${_compiler_dir}/${_dll}")
                add_custom_command(TARGET ${_shared_test} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_compiler_dir}/${_dll}" "$<TARGET_FILE_DIR:${_shared_test}>"
                    VERBATIM)
            endif()
        endforeach()
    endif()
endforeach()
unset(_shared_test)
unset(_compiler_dir)
unset(_dll)

catch_discover_tests(capture_timeline_tests TEST_PREFIX "capture_timeline: ")

add_executable(terminal_serial_port_tests serial_port_discovery_tests.cpp)
target_link_libraries(terminal_serial_port_tests PRIVATE ModemTerminal::NativeSerial Catch2::Catch2WithMain)
catch_discover_tests(terminal_serial_port_tests TEST_PREFIX "serial-discovery: " ADD_TAGS_AS_LABELS)

add_executable(terminal_serial_port_probe serial_port_probe.cpp)
target_link_libraries(terminal_serial_port_probe PRIVATE ModemTerminal::NativeSerial)
