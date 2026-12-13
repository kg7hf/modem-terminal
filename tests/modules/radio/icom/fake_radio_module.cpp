/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fake_civ_link.hpp"
#include "icom_radio_module.hpp"

#include <new>

namespace modem_modules
{
namespace
{

// The scripted link lives in a base constructed before - and destroyed after -
// the lifecycle, exactly as the native composition orders the real port.
struct FakeLinkHolder
{
    FakeCivScriptedLink link{};
};

class FakeIcomRadioModule final : private FakeLinkHolder, public IcomRadioModule
{
public:
    FakeIcomRadioModule() noexcept : IcomRadioModule{link} {}
};

} // namespace
} // namespace modem_modules

// Test-only provider: the same lifecycle code as the native library over the
// agreed deterministic fake endpoints ("fake-civ", "fake-civ-partial"). The
// coordinated v2 factory is the sole export and stays inert; no physical
// device is ever enumerated or opened.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_modules::FakeIcomRadioModule{};
}
