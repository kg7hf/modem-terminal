/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_module.hpp"

#include <new>

namespace modem_modules
{
namespace
{

// The production file seam lives in a base constructed before - and destroyed
// after - the lifecycle, so the module can still close it during retirement.
struct CrtIoHolder
{
    CrtRecordingIo io{};
};

class CrtRecordingModule final : private CrtIoHolder, public RecordingModule
{
public:
    CrtRecordingModule() noexcept : RecordingModule{io} {}
};

} // namespace
} // namespace modem_modules

// The coordinated factory is the sole export. Load and the factory are inert:
// no file exists before explicit Start. Release frees the module in this
// allocating provider.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_modules::CrtRecordingModule{};
}
