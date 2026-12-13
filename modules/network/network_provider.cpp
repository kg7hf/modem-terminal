/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "http_client_module.hpp"

#if defined(_WIN32)
#include "winhttp_transport.hpp"
#else
#include "curl_transport.hpp"
#endif

#include <new>

namespace modem_modules
{
namespace
{

#if defined(_WIN32)
using PlatformTransport = WinHttpTransport;
#else
using PlatformTransport = CurlTransport;
#endif

// The transport lives in a base constructed before, and destroyed after, the
// module, so the worker can still use it while the module retires.
struct TransportHolder
{
    PlatformTransport transport{};
};

class NetworkModule final : private TransportHolder, public HttpClientModule
{
public:
    NetworkModule() noexcept : HttpClientModule{transport} {}
};

} // namespace
} // namespace modem_modules

// The coordinated factory is the sole export. Load and the factory are inert:
// no thread runs and nothing connects before Start and an explicit submit.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_modules::NetworkModule{};
}
