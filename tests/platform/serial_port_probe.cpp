/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "platform/serial_port_discovery.hpp"

#include <cstdio>

// Read-only diagnostic using the same production inventory function. No port
// handle is created, and no provider or radio is loaded.
int main()
{
    const auto ports = modem_app::discover_serial_ports();
    if (!ports)
    {
        std::fprintf(stderr, "%s\n", ports.error().message);
        return 1;
    }
    for (const auto& port : ports.value())
    {
        std::printf("%s\n", port.c_str());
    }
    return 0;
}
