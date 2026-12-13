/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "local_station.hpp"

#include <new>

// The coordinated factory is the sole export. Creation is inert: no device is
// touched and no file is read before Start. A local station is created only with
// the host's services, and the services must carry the host core; without them
// the factory returns null. Release frees the module in this allocating provider.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U || context.local_station == nullptr || context.local_station->core == nullptr)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_modules::LocalStation{*context.local_station};
}
