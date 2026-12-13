/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_session.hpp"
#include "identity.hpp"
#include "live_audio_route.hpp"

#include <thread>
#include <utility>

namespace modem_app::terminal
{
namespace
{
std::unique_ptr<PcStationSettingsStore> make_store(const PcStationSettingsPaths& paths)
{
    if (paths.record.empty() && paths.legacy_plan.empty() && paths.legacy_station.empty())
    {
        return nullptr;
    }
    return std::make_unique<PcStationSettingsStore>(paths);
}

// The local station module, created and started, or none: a package with no
// module, or one that cannot be loaded, leaves the station unavailable.
std::optional<ModuleId> start_station_module(ModuleRegistry& registry, const std::filesystem::path& path, SessionStamp session, HostStationServices& host, bool embedded)
{
    if (path.empty())
    {
        return std::nullopt;
    }
    const auto module = registry.load(path);
    if (!module)
    {
        return std::nullopt;
    }
    // A modem's station takes no services of the PC: it uses no PC Audio or Radio.
    const auto created = embedded ? registry.create(*module, session, ModuleRole::ale_station) : registry.create_local_station(*module, session, host.services());
    if (created != ModuleStatus::ok)
    {
        static_cast<void>(registry.close(*module));
        return std::nullopt;
    }
    if (registry.start(*module) != ModuleStatus::ok)
    {
        static_cast<void>(registry.close_station(*module, session));
        return std::nullopt;
    }
    return *module;
}

} // namespace

StationSession::StationSession(ModuleRegistry& registry, RadioSession& radio, NativeAudioSession& audio, LiveAleRoute& route, StationSessionConfig config)
    : mConfig{std::move(config)}, mRegistry{registry}, mRoute{route}, mStore{make_store(mConfig.settings)},
      mSession{detail::issue_identity(), 1U}, mHost{radio, audio, route, mConfig.installation, mStore.get()},
      mRuntime{registry, start_station_module(registry, mConfig.embedded ? mConfig.remote_module : mConfig.local_module, mSession, mHost, mConfig.embedded),
          mSession, mHost, mConfig.embedded ? std::filesystem::path{} : mConfig.plan, mConfig.exchange_history, !mConfig.embedded && !mConfig.settings.record.empty()}
{
}

// Retires the station through its checked close, stepping it as the host
// does until it has stopped. False leaves it for a retained exit.
bool StationSession::retire() noexcept
{
    static_cast<void>(mRuntime.stop(StationStopCause::operator_stop));
    for (unsigned attempt = 0U; attempt < 400U; ++attempt)
    {
        // The route was retired before this point; a detach asks the station's
        // receive service to stop, and the worker says it has.
        if (mHost.receive().request_pending() && mRoute.subscription().value == 0U)
        {
            mHost.receive().acknowledge(StationReceivePhase::stopped);
        }
        const auto closed = mRuntime.close();
        if (closed == ModuleStatus::ok)
        {
            return true;
        }
        if (closed != ModuleStatus::busy)
        {
            static_cast<void>(mRuntime.stop(StationStopCause::operator_stop));
        }
        mRuntime.step();
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return false;
}

// Retires the station that is running and starts the other kind in the same
// runtime, so the Audio, Radio, logging and reporting the PC holds are untouched.
// False means the old station could not be stopped cleanly and nothing was started.
bool StationSession::switch_backend(bool to_embedded)
{
    if (!retire())
    {
        return false;
    }
    const auto module = start_station_module(mRegistry, to_embedded ? mConfig.remote_module : mConfig.local_module, mSession, mHost, to_embedded);
    return mRuntime.rebind(module, to_embedded ? std::filesystem::path{} : mConfig.plan, mConfig.exchange_history, !to_embedded && !mConfig.settings.record.empty(), to_embedded) ==
           ModuleStatus::ok;
}

} // namespace modem_app::terminal
