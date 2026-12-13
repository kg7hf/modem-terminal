/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "station_host_services.hpp"
#include "station_runtime.hpp"
#include "station_settings_store.hpp"

namespace modem_app::terminal
{
struct StationSessionConfig
{
    std::filesystem::path local_module;
    std::filesystem::path remote_module;
    std::filesystem::path installation;
    std::filesystem::path plan;
    std::filesystem::path exchange_history;
    PcStationSettingsPaths settings;
    bool embedded{};
};

// Worker-owned station coordination. Owns the settings store, host adapters and
// runtime in dependency order. The registry, Radio, Audio and receive route are
// borrowed and must outlive this object. No thread, queue or polling is added.
// Runtime owns command/result/event translation for either provider. Its address
// stays stable when the provider changes, so the worker can retain a reference.
// Before destruction, retire() must succeed. On failure retain the entire worker
// and its dependencies, as OperatorController does; never destroy borrowed state.
class StationSession final
{
public:
    StationSession(ModuleRegistry& registry, RadioSession& radio, NativeAudioSession& audio, LiveAleRoute& route, StationSessionConfig config);
    StationSession(const StationSession&) = delete;
    StationSession& operator=(const StationSession&) = delete;

    [[nodiscard]] StationRuntime& runtime() noexcept { return mRuntime; }
    [[nodiscard]] PcStationReceive& receive() noexcept { return mHost.receive(); }
    [[nodiscard]] PcStationSettingsStore* store() noexcept { return mStore.get(); }
    // Existing bounded checked-close loop. False requires retention of dependencies.
    [[nodiscard]] bool retire() noexcept;
    // Caller has admitted an idle backend change. Retires old provider before
    // creating the other. Does not move PC services or change UI preferences.
    [[nodiscard]] bool switch_backend(bool to_embedded);

private:
    StationSessionConfig mConfig;
    ModuleRegistry& mRegistry;
    LiveAleRoute& mRoute;
    std::unique_ptr<PcStationSettingsStore> mStore;
    const SessionStamp mSession;
    HostStationServices mHost;
    StationRuntime mRuntime;
};
} // namespace modem_app::terminal
