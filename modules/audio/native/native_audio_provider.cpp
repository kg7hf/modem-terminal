/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "native_audio_module.hpp"

#include <memory>
#include <new>

namespace modem_modules
{
namespace
{

// The platform composition owns its backend for exactly the module's
// lifetime; the lifecycle class only borrows it. Members are destroyed
// before the base, and the base destructor never touches the backend.
class PlatformNativeAudioModule final : public NativeAudioModule
{
public:
    PlatformNativeAudioModule(NativeAudioBackend* owned,
                              std::span<const modem_app::terminal::ModuleActivityPublication> supervision) noexcept
        : NativeAudioModule{*owned, supervision}, mOwned{owned} {}

private:
    std::unique_ptr<NativeAudioBackend> mOwned;
};

} // namespace
} // namespace modem_modules

// The coordinated factory is the sole export. Load and the factory are inert:
// no device is enumerated or opened before explicit Start. Release frees the
// module in this allocating provider.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }

    modem_modules::NativeAudioBackend* backend = modem_modules::create_platform_audio_backend();

    if (backend == nullptr)
    {
        return nullptr;
    }

    auto* module = new (std::nothrow) modem_modules::PlatformNativeAudioModule{backend, context.supervision};

    if (module == nullptr)
    {
        delete backend;
        return nullptr;
    }

    return module;
}
