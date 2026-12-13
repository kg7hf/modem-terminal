/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "terminal/module.hpp"

// Export only the previous symbol. Its role table has no ALE station role,
// so the two sides disagree about the layout of RoleViews.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* terminal_create_module_v12(const modem_app::terminal::ModuleCreateContext&) noexcept
{
    return nullptr;
}
