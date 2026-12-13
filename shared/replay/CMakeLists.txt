# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(terminal_replay_session STATIC replay_session.cpp)
target_include_directories(terminal_replay_session PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(terminal_replay_session PUBLIC ModemTerminal::Framework terminal_audio_fanout)
