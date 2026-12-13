/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "icom_radio_module.hpp"
#include "shared/radio/native_civ.hpp"

#include <new>

namespace modem_modules
{
namespace
{

// The native serial link lives in a base constructed before - and destroyed
// after - the lifecycle, because IcomCiv's destructor still issues its
// best-effort unkey through the link. The link pins the CI-V serial shape:
// control lines never asserted (RTS/DTR key PTT on this interface) and the
// protocol's short write timeout.
struct NativeLinkHolder
{
    modem_app::NativeCivSerialLink link{};
};

class NativeIcomRadioModule final : private NativeLinkHolder, public IcomRadioModule
{
public:
    NativeIcomRadioModule() noexcept : IcomRadioModule{link} {}
};

} // namespace
} // namespace modem_modules

// The coordinated v2 factory is the sole export. Load and the factory are
// inert: no device is enumerated or opened before explicit Start. Release
// frees the module in this allocating provider.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_modules::NativeIcomRadioModule{};
}
