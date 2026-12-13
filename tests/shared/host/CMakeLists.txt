# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Existing shared regressions are available with legacy enabled or disabled.
add_executable(host_session_tests host_session_tests.cpp)

target_link_libraries(host_session_tests PRIVATE ModemTerminal::HostSession Catch2::Catch2WithMain)

# Preserve the retained executable paths and matching MinGW runtime after relocation.
foreach(_shared_test host_session_tests)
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

catch_discover_tests(host_session_tests TEST_PREFIX "host_session: ")
