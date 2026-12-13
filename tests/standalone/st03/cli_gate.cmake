# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.25)

if(NOT IS_ABSOLUTE "${INPUT_WAV}" OR NOT EXISTS "${INPUT_WAV}")
    message(FATAL_ERROR "TERMINAL_ST03_ION2G_WAV must name the independent ION2G WAV with an absolute path.")
endif()

foreach(destination ABC WRONG)
    execute_process(
        COMMAND "${REPLAY_EXE}" "${PACKAGE_DIR}" "${INPUT_WAV}" ABC 7102000 --expect-call KG7HF "${destination}"
        RESULT_VARIABLE code
        OUTPUT_VARIABLE observations
        ERROR_VARIABLE log)
    if(destination STREQUAL "ABC")
        set(expected_result 0)
        set(expected_comparison match)
    else()
        set(expected_result 1)
        set(expected_comparison mismatch)
    endif()

    if(NOT code STREQUAL "${expected_result}"
        OR NOT observations MATCHES [["sample":899712,"source":"replay","origin":"KG7HF","destination":"ABC"]]
        OR NOT observations MATCHES [["result":"eof","samples":912000,"dropped":0]]
        OR NOT observations MATCHES "\"comparison\":\"${expected_comparison}\"")
        message(FATAL_ERROR "Independent module replay failed for expectation ${destination}\n${code}\n${log}\n${observations}")
    endif()
    if(NOT log MATCHES "Loaded terminal[.]audio[.]file from " OR NOT log MATCHES "Loaded terminal[.]waveform[.]ale from ")
        message(FATAL_ERROR "The CLI did not report both loaded providers.\n${log}")
    endif()
    message(STATUS "${log}")
endforeach()
