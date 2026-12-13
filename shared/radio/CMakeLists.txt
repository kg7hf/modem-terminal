# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

find_package(Threads REQUIRED)

# The CI-V protocol owner is the shared radio-control-full library (RadioControl::RadioControl);
# this target is the terminal's name for it, plus the bridge between the library's Status and
# modem-core's (radio_status.hpp). It links no native serial, Legacy or HostApp code: the serial
# transport arrives through the injected radio_control::SerialLink seam. The library sits in
# provider modules (shared objects), so the package must be built position independent.
add_library(modem_radio_civ INTERFACE)
target_include_directories(modem_radio_civ INTERFACE ${PROJECT_SOURCE_DIR})
target_link_libraries(modem_radio_civ INTERFACE Modem::Common RadioControl::RadioControl Threads::Threads)
add_library(ModemTerminal::RadioCiv ALIAS modem_radio_civ)

# Native composition: NativeCivSerialLink binds the CI-V serial shape over the
# OS port, and NativeIcomCiv gives native consumers default construction. The
# standalone graph omits the native serial target, and with it this interface.
if(TARGET ModemTerminal::NativeSerial)
    add_library(modem_radio_native INTERFACE)
    target_link_libraries(modem_radio_native INTERFACE ModemTerminal::RadioCiv ModemTerminal::NativeSerial)
    add_library(ModemTerminal::RadioNative ALIAS modem_radio_native)
endif()
