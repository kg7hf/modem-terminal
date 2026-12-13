# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(terminal_audio_fanout STATIC audio_fanout.cpp audio_tx_tap.cpp native_audio_session.cpp audio_monitor.cpp pcm16.cpp recording_session.cpp software_gain.cpp audio_recovery.cpp)
target_include_directories(terminal_audio_fanout PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(terminal_audio_fanout PUBLIC ModemTerminal::Framework)
