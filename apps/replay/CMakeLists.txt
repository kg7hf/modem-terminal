# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(modem_terminal_replay main.cpp)
target_link_libraries(modem_terminal_replay PRIVATE terminal_replay_session)
target_compile_definitions(modem_terminal_replay PRIVATE
    TERMINAL_FILE_AUDIO_LIBRARY="$<TARGET_FILE_NAME:terminal_file_audio_module>"
    TERMINAL_ALE_LIBRARY="$<TARGET_FILE_NAME:terminal_ale_module>")
add_dependencies(modem_terminal_replay terminal_file_audio_module terminal_ale_module)

foreach(target modem_terminal_replay terminal_file_audio_module terminal_ale_module)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package"
        LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")
endforeach()


if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        message(FATAL_ERROR "The coordinated MSVC package requires the matching shared release runtime.")
    endif()
    if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE)
        # The workspace supplies the configuration-specific CRT and Qt files.
        add_custom_target(terminal_st03_runtime)
    else()
        add_custom_target(terminal_st03_runtime
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:modem_terminal_replay>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} "$<TARGET_FILE_DIR:modem_terminal_replay>"
            VERBATIM)
    endif()
    add_dependencies(terminal_file_audio_module terminal_st03_runtime)
    add_dependencies(terminal_ale_module terminal_st03_runtime)
endif()

# Produce the host and its loadable modules from this one configured graph.
install(TARGETS modem_terminal_replay terminal_file_audio_module terminal_ale_module
    RUNTIME DESTINATION bin LIBRARY DESTINATION bin)
if(MSVC)
    install(FILES ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} DESTINATION bin)
endif()
if(MODEM_TERMINAL_DEVELOPMENT_WORKSPACE)
    install(FILES "${PROJECT_BINARY_DIR}/terminal-toolchain-$<CONFIG>.txt" DESTINATION . RENAME terminal-toolchain.txt)
else()
    install(FILES "${PROJECT_BINARY_DIR}/terminal-toolchain.txt" DESTINATION .)
endif()
