/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "module_registry.hpp"

#include "identity.hpp"
#include "host_supervision.hpp"
#include "shared/audio/audio_supervision.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <limits>
#include <new>
#include <optional>
#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace modem_app::terminal
{
namespace
{

enum class RegistryOwnership : std::uint8_t
{
    free,
    owned,
    retained
};

std::atomic<RegistryOwnership> registry_owner{RegistryOwnership::free};

#if defined(_WIN32)
struct CloseLibrary
{
    using pointer = HMODULE;
    void operator()(HMODULE library) const noexcept { static_cast<void>(FreeLibrary(library)); }
};

auto open_library(const std::filesystem::path& path) noexcept
{
    return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

void copy_load_error(std::span<char> out) noexcept
{
    const auto error = GetLastError();
    static_cast<void>(std::snprintf(out.data(), out.size(), "LoadLibraryExW failed (Win32 %lu). Check the selected DLL and its packaged dependencies.", static_cast<unsigned long>(error)));
}

auto find_factory(HMODULE library) noexcept
{
    return std::bit_cast<ModuleFactory>(GetProcAddress(library, module_factory_symbol));
}
#else
struct CloseLibrary
{
    void operator()(void* library) const noexcept { static_cast<void>(dlclose(library)); }
};

auto open_library(const std::filesystem::path& path) noexcept
{
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}

void copy_load_error(std::span<char> out) noexcept
{
    const char* error = dlerror();
    static_cast<void>(std::snprintf(out.data(), out.size(), "dlopen: %s", error == nullptr ? "unknown error" : error));
}

auto find_factory(void* library) noexcept
{
    return std::bit_cast<ModuleFactory>(dlsym(library, module_factory_symbol));
}
#endif

using Library = std::unique_ptr<void, CloseLibrary>;

enum class Lifecycle : std::uint8_t
{
    loaded,
    created,
    running,
    stop_needed,
    drain_needed,
    drained
};

struct PlaybackGrant
{
    AudioPlaybackToken token{};
    std::uint64_t submitted{};
    std::uint64_t played{};
    std::optional<std::uint64_t> end{};
    bool active{};
    bool supervised_work{};
};

struct Entry
{
    std::optional<std::pair<RadioTicket, RadioRequest>> pending_radio{};
    Library library;
    ModuleFactory factory{};
    ModuleId id{};
    std::array<ModuleId, ModuleRegistry::capacity> dependencies{};
    // Only checked Release clears this owning pointer. The registry retains
    // the whole Entry if Stop, drain, or Release fails.
    Module* root{};
    RoleViews views{};
    SessionStamp session{};
    ResourceClaim claim{};
    ModuleRole role{ModuleRole::lifecycle};
    Lifecycle lifecycle{Lifecycle::loaded};
    bool configured{};
    AudioSourceStamp capture_source{};
    NativeAudioConfiguration audio_configuration{};
    std::array<PlaybackGrant, 2U> output_grants{};
    RecordingProgress recording_final{};
    LoggingSnapshot logging_final{};
    HttpClientFinal http_final{};
    station::ProviderLifecycle station_final{};
    // The registry's copy of the services a local station was created with. The
    // module is told this address and copies the pointers it uses.
    LocalStationServices local_services{};
    bool local_station{};
    bool capture_eof{};
    std::uint64_t next_capture_frame{};
    AudioSupervisionAdapter audio_supervision{};
    std::array<ModuleActivityPublication, 3U> publications{};
    std::uint64_t ingress_blocks{};
};

ModuleStatus quiesce(Entry& entry) noexcept
{
    // Each role's final word is read once, when the root first drains. A retry
    // of a Release that answered busy must not read it again: a client's last
    // completion, for one, is consumed by the first read.
    if (entry.lifecycle == Lifecycle::drained)
    {
        return ModuleStatus::ok;
    }
    if (entry.lifecycle == Lifecycle::created || entry.lifecycle == Lifecycle::running || entry.lifecycle == Lifecycle::stop_needed)
    {
        entry.lifecycle = Lifecycle::stop_needed;
        const auto status = entry.root->request_stop();
        if (status != ModuleStatus::ok)
        {
            return status;
        }
        entry.lifecycle = Lifecycle::drain_needed;
    }
    if (entry.lifecycle == Lifecycle::drain_needed)
    {
        const auto status = entry.root->drain();
        if (status != ModuleStatus::ok)
        {
            return status;
        }
    }
    if (entry.views.recording != nullptr)
    {
        entry.recording_final = entry.views.recording->progress();
    }
    if (entry.views.logging != nullptr)
    {
        entry.logging_final = entry.views.logging->snapshot();
    }
    if (entry.views.http_client != nullptr)
    {
        // The drained client's last result is kept before its root is released.
        auto completion = entry.views.http_client->poll();
        entry.http_final.completion = completion ? *completion : std::nullopt;
        entry.http_final.snapshot = entry.views.http_client->snapshot();
    }
    if (entry.views.ale_station != nullptr)
    {
        // What became of the station is read before its root is released.
        entry.station_final = entry.views.ale_station->lifecycle();
    }
    // The views stay until Release succeeds: a station's owner step must still
    // reach a root whose stop, drain or Release answered busy.
    entry.lifecycle = Lifecycle::drained;
    return ModuleStatus::ok;
}

std::size_t audio_frame_bytes(const AudioFormat& format) noexcept
{
    if (format.sample_rate_hz == 0U || format.channels == 0U || format.channels > audio_max_channels || format.valid_bits == 0U || format.valid_bits > format.container_bits)
    {
        return 0U;
    }
    if (format.encoding == AudioEncoding::ieee_float)
    {
        if ((format.container_bits != 32U && format.container_bits != 64U) || format.valid_bits != format.container_bits)
        {
            return 0U;
        }
    }
    else if ((format.encoding != AudioEncoding::signed_pcm && format.encoding != AudioEncoding::unsigned_pcm) ||
             (format.container_bits != 8U && format.container_bits != 16U && format.container_bits != 24U && format.container_bits != 32U))
    {
        return 0U;
    }
    return static_cast<std::size_t>(format.channels) * (format.container_bits / 8U);
}

bool shares_audio_output(const NativeAudioConfiguration& configuration) noexcept
{
    return configuration.playback && configuration.monitor && configuration.playback->device == configuration.monitor->device;
}

bool matches_audio_configuration(const NativeAudioConfiguration& configuration, const AudioNativeSnapshot& snapshot) noexcept
{
    return snapshot.actual_capture == configuration.capture && snapshot.actual_playback == configuration.playback &&
           snapshot.actual_monitor == configuration.monitor && snapshot.playback_stream == configuration.playback_stream &&
           snapshot.monitor_stream == configuration.monitor_stream;
}

std::optional<std::size_t> audio_output_slot(const NativeAudioConfiguration& configuration, std::uint64_t stream) noexcept
{
    if (stream != 0U && stream == configuration.playback_stream)
    {
        return 0U;
    }
    if (stream != 0U && stream == configuration.monitor_stream)
    {
        return shares_audio_output(configuration) ? 0U : 1U;
    }
    return std::nullopt;
}

// A root is created for one role and must offer exactly the views of that
// role. A lifecycle-only request cannot start a root that exposes a radio,
// and a station provider is never started as anything but a station.
bool views_match_role(ModuleRole role, const RoleViews& views) noexcept
{
    const bool native_audio_role = role == ModuleRole::native_audio;
    return (role == ModuleRole::radio) == (views.radio != nullptr) && native_audio_role == (views.native_audio != nullptr) && (!native_audio_role || views.audio_input != nullptr) &&
           (role != ModuleRole::file_audio || (views.audio != nullptr && views.audio_input != nullptr)) && (role != ModuleRole::ale_receive || views.ale_receive != nullptr) &&
           (role == ModuleRole::recording) == (views.recording != nullptr) && (role == ModuleRole::logging) == (views.logging != nullptr) &&
           (role == ModuleRole::http_client) == (views.http_client != nullptr) && (role == ModuleRole::ale_station) == (views.ale_station != nullptr) &&
           (views.station_owner == nullptr || role == ModuleRole::ale_station) && (views.remote_link == nullptr || role == ModuleRole::ale_station);
}

// Roles that take no audio or radio claim through the registry.
bool claims_nothing(ModuleRole role) noexcept
{
    return role == ModuleRole::file_audio || role == ModuleRole::logging || role == ModuleRole::http_client ||
           role == ModuleRole::ale_station;
}

// A close that asks for a role's final state must name an entry of that role
// in the caller's session.
bool final_word_mismatch(const Entry& entry, SessionStamp session, ModuleRole role, bool requested) noexcept
{
    return requested && (entry.role != role || !(entry.session == session));
}

// A running station provider detaches before its module is stopped. A local provider
// is still cleaning up its radio and audio while it reports detaching, so
// the root, its library and its dependencies all stay. Ok means the provider
// holds nothing and the module may be stopped.
ModuleStatus release_station(Entry& entry) noexcept
{
    if (entry.root == nullptr || entry.lifecycle != Lifecycle::running || entry.views.ale_station == nullptr)
    {
        return ModuleStatus::ok;
    }
    const auto detach = entry.views.ale_station->request_detach();
    const auto state = entry.views.ale_station->lifecycle();
    if (state.drained && (state.phase == station::LifecyclePhase::detached || state.phase == station::LifecyclePhase::faulted))
    {
        return ModuleStatus::ok;
    }
    return detach == station::DetachStatus::failed ? ModuleStatus::failed : ModuleStatus::busy;
}

ModuleStatus unavailable_status() noexcept
{
    return registry_owner.load() == RegistryOwnership::retained ? ModuleStatus::failed : ModuleStatus::unavailable;
}

} // namespace

struct ModuleRegistry::State
{
    std::array<std::optional<Entry>, capacity> entries{};
    ModuleDiagnostics diagnostics{};
    std::shared_ptr<HostSupervision> supervision{};
    // True while a station call, an owner step or a lifecycle call into a
    // station root runs. Nothing re-enters the registry to start, stop, load,
    // create or close, or to make another station call, until it unwinds; the
    // typed device forwards are not guarded.
    bool in_station_invocation{};

    // Enters the guard for the length of one invocation. It is not entered when
    // another invocation is already running.
    class Invocation
    {
    public:
        explicit Invocation(State* state) noexcept : mState{state}
        {
            if (state != nullptr && !state->in_station_invocation)
            {
                state->in_station_invocation = true;
                mEntered = true;
            }
        }
        ~Invocation() noexcept
        {
            if (mEntered)
            {
                mState->in_station_invocation = false;
            }
        }
        Invocation(const Invocation&) = delete;
        Invocation& operator=(const Invocation&) = delete;
        [[nodiscard]] bool entered() const noexcept { return mEntered; }

    private:
        State* mState;
        bool mEntered{};
    };

    auto locate(ModuleId id) noexcept
    {
        return std::ranges::find_if(entries, [id](const auto& item) { return item && item->id == id; });
    }

    // What a call answers when it cannot enter: busy while another invocation
    // runs, unavailable when there is no state at all.
    [[nodiscard]] static ModuleStatus refused(State* state) noexcept { return state == nullptr ? unavailable_status() : ModuleStatus::busy; }

    // The owner view of a station root that is still alive, in any phase from
    // creation to a successful Release: ordinary commands are closed outside the
    // running phase, but the cleanup of a root whose start failed or whose stop,
    // drain or Release answered busy still needs the host's ticks.
    [[nodiscard]] static ModuleResult<StationOwner*> live_station_owner(State* state, ModuleId id, SessionStamp session) noexcept
    {
        if (state == nullptr)
        {
            return std::unexpected(unavailable_status());
        }
        const auto slot = state->locate(id);
        if (slot == state->entries.end() || session.session == 0U || !((*slot)->session == session))
        {
            return std::unexpected(ModuleStatus::stale);
        }
        const auto& entry = **slot;
        if (entry.role != ModuleRole::ale_station || entry.lifecycle == Lifecycle::loaded)
        {
            return std::unexpected(entry.role != ModuleRole::ale_station ? ModuleStatus::unsupported : ModuleStatus::unavailable);
        }
        if (entry.root == nullptr || entry.views.station_owner == nullptr)
        {
            return std::unexpected(ModuleStatus::unsupported);
        }
        return entry.views.station_owner;
    }

    // The connection view of a remote station root that is still alive.
    [[nodiscard]] static ModuleResult<RemoteLink*> live_remote_link(State* state, ModuleId id, SessionStamp session) noexcept
    {
        const auto owner = live_station_owner(state, id, session);
        if (!owner)
        {
            return std::unexpected(owner.error());
        }
        const auto& entry = **state->locate(id);
        if (entry.views.remote_link == nullptr)
        {
            return std::unexpected(ModuleStatus::unsupported);
        }
        return entry.views.remote_link;
    }

    [[nodiscard]] static ModuleResult<Entry*> scoped_entry(State* state, ModuleId id, SessionStamp session, Lifecycle phase,
                                                           std::optional<ModuleRole> role, std::optional<Lifecycle> alternate = std::nullopt) noexcept
    {
        if (state == nullptr)
        {
            return std::unexpected(unavailable_status());
        }
        const auto slot = state->locate(id);
        if (slot == state->entries.end() || session.session == 0U || !((*slot)->session == session))
        {
            return std::unexpected(ModuleStatus::stale);
        }
        auto& entry = **slot;
        if (entry.lifecycle != phase && entry.lifecycle != alternate)
        {
            return std::unexpected(ModuleStatus::unavailable);
        }
        if (role && entry.role != *role)
        {
            return std::unexpected(ModuleStatus::unsupported);
        }
        return &entry;
    }

    struct ScopedPlayback
    {
        Entry& entry;
        PlaybackGrant& grant;
    };

    [[nodiscard]] static ModuleResult<ScopedPlayback> scoped_playback(State* state, ModuleId id, AudioPlaybackToken token) noexcept
    {
        const auto selected = scoped_entry(state, id, token.session, Lifecycle::running, ModuleRole::native_audio);
        if (!selected)
        {
            return std::unexpected(selected.error());
        }
        auto& entry = **selected;
        const auto slot = audio_output_slot(entry.audio_configuration, token.stream);
        if (!slot || token.request == 0U || entry.output_grants[*slot].token != token)
        {
            return std::unexpected(ModuleStatus::stale);
        }
        return ScopedPlayback{entry, entry.output_grants[*slot]};
    }

    static ModuleDiagnostic copy_diagnostic(const Entry& entry) noexcept
    {
        auto diagnostic = entry.root->diagnostic();
        diagnostic.text.back() = '\0';
        return diagnostic;
    }

    void remember_drain_diagnostic(const Entry& entry) noexcept
    {
        const auto diagnostic = copy_diagnostic(entry);
        if (diagnostic.text.front() != '\0' || diagnostic.discarded_observations)
        {
            diagnostics.last = diagnostic;
        }
    }

    ModuleStatus checked(const Entry& entry, ModuleStatus status) noexcept
    {
        if (status != ModuleStatus::ok)
        {
            diagnostics.last = copy_diagnostic(entry);
        }
        return status;
    }

    void bind_audio_supervision(Entry& entry, SessionStamp session)
    {
        if (!supervision)
        {
            return;
        }
        const std::lock_guard lock{supervision->mutex};
        auto& policy = supervision->policy;
        auto& audio = entry.audio_supervision;
        if (audio.attach(policy, entry.id.value, session, entry.id.value, supervision_now_us()) == ModuleStatus::ok)
        {
            entry.publications = {{
                {static_cast<std::uint32_t>(AudioSupervisionActivity::capture), audio.capture_identity(), policy.endpoint(audio.capture_identity())},
                {static_cast<std::uint32_t>(AudioSupervisionActivity::playback), audio.render_identity(), policy.endpoint(audio.render_identity())},
                {static_cast<std::uint32_t>(AudioSupervisionActivity::monitor), audio.monitor_identity(), policy.endpoint(audio.monitor_identity())},
            }};
        }
    }

    void expect_capture(Entry& entry, ExpectedActivityState expected)
    {
        auto& audio = entry.audio_supervision;
        if (audio.capture_identity().activity_index == 0U || !entry.audio_configuration.capture)
        {
            return;
        }
        const std::lock_guard lock{supervision->mutex};
        const auto now = supervision_now_us();
        static_cast<void>(audio.set_capture_expected(supervision->policy, expected, now));
        static_cast<void>(audio.set_ingress_expected(supervision->policy, expected, now));
    }

    void expect_output(Entry& entry, std::uint64_t stream, ExpectedActivityState expected)
    {
        auto& audio = entry.audio_supervision;
        if (audio.render_identity().activity_index == 0U || stream == 0U)
        {
            return;
        }
        const std::lock_guard lock{supervision->mutex};
        const auto now = supervision_now_us();
        if (stream == entry.audio_configuration.playback_stream)
        {
            static_cast<void>(audio.set_render_expected(supervision->policy, expected, now));
        }
        else
        {
            static_cast<void>(audio.set_monitor_expected(supervision->policy, expected, now));
        }
    }

    void expect_outputs(Entry& entry, ExpectedActivityState expected)
    {
        expect_output(entry, entry.audio_configuration.playback_stream, expected);
        expect_output(entry, entry.audio_configuration.monitor_stream, expected);
    }

    void expect_playback(Entry& entry, PlaybackGrant& grant, bool owed)
    {
        if (grant.supervised_work != owed)
        {
            expect_output(entry, grant.token.stream, owed ? ExpectedActivityState::active : ExpectedActivityState::idle);
            grant.supervised_work = owed;
        }
    }

    void retire_supervision(Entry& entry, bool quiescent)
    {
        const auto& audio = entry.audio_supervision;
        if (audio.capture_identity().activity_index == 0U)
        {
            return;
        }
        const std::lock_guard lock{supervision->mutex};
        const auto now = supervision_now_us();
        for (const auto identity : {audio.capture_identity(), audio.ingress_identity(), audio.render_identity(), audio.monitor_identity()})
        {
            static_cast<void>(supervision->policy.retire(identity, quiescent, now));
        }
        if (quiescent)
        {
            entry.audio_supervision = {};
            entry.publications = {};
        }
    }

    bool has_dependents(ModuleId id) const noexcept
    {
        return std::ranges::any_of(entries, [id](const auto& item) { return item && std::ranges::find(item->dependencies, id) != item->dependencies.end(); });
    }
};

ModuleRegistry::ModuleRegistry(std::shared_ptr<HostSupervision> supervision) noexcept
{
    auto free = RegistryOwnership::free;
    if (registry_owner.compare_exchange_strong(free, RegistryOwnership::owned))
    {
        // The fixed table is the sole allocation. It must be preservable as
        // a unit if a provider reports failed cleanup during owner destruction.
        mState.reset(new (std::nothrow) State{.supervision = std::move(supervision)});
        if (!mState)
        {
            registry_owner.store(RegistryOwnership::free);
        }
    }
}

ModuleRegistry::~ModuleRegistry() noexcept
{
    if (!mState)
    {
        return;
    }
    if (shutdown() != ModuleStatus::ok)
    {
        registry_owner.store(RegistryOwnership::retained);
        static_cast<void>(mState.release());
        return;
    }
    mState.reset();
    registry_owner.store(RegistryOwnership::free);
}

bool ModuleRegistry::restart_required() noexcept
{
    return registry_owner.load() == RegistryOwnership::retained;
}

ModuleResult<ModuleId> ModuleRegistry::load(const std::filesystem::path& path, std::span<const ModuleId> dependencies) noexcept
{
    if (!mState)
    {
        return std::unexpected(unavailable_status());
    }
    if (mState->in_station_invocation)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    mState->diagnostics = {};
    if (!path.is_absolute() || path.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos || dependencies.size() >= capacity)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    const auto empty = std::ranges::find_if(mState->entries, [](const auto& entry) { return !entry; });
    if (empty == mState->entries.end())
    {
        return std::unexpected(ModuleStatus::busy);
    }
    for (const auto dependency : dependencies)
    {
        if (mState->locate(dependency) == mState->entries.end())
        {
            return std::unexpected(ModuleStatus::stale);
        }
    }
    Library library{open_library(path)};
    if (!library)
    {
        copy_load_error(mState->diagnostics.native_load_error);
        return std::unexpected(ModuleStatus::unavailable);
    }
    const auto factory = find_factory(library.get());
    if (factory == nullptr)
    {
        return std::unexpected(ModuleStatus::incompatible);
    }
    const ModuleId id{detail::issue_identity()};
    if (id.value == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    auto& entry = empty->emplace(Entry{.library = std::move(library), .factory = factory, .id = id});
    std::ranges::copy(dependencies, entry.dependencies.begin());
    return id;
}

ModuleStatus ModuleRegistry::create(ModuleId module, SessionStamp session, ModuleRole role, Resources resources) noexcept
{
    return create_entry(module, session, role, resources, nullptr);
}

ModuleStatus ModuleRegistry::create_local_station(ModuleId module, SessionStamp session, const LocalStationServices& services) noexcept
{
    return create_entry(module, session, ModuleRole::ale_station, Resources::none, &services);
}

ModuleStatus ModuleRegistry::create_entry(ModuleId module, SessionStamp session, ModuleRole role, Resources resources, const LocalStationServices* services) noexcept
{
    if (!mState)
    {
        return unavailable_status();
    }
    if (mState->in_station_invocation)
    {
        return ModuleStatus::busy;
    }
    // A local station is refused without the host's identity and clock.
    if (services != nullptr && services->core == nullptr)
    {
        return ModuleStatus::invalid;
    }
    const auto slot = mState->locate(module);
    if (slot == mState->entries.end())
    {
        return ModuleStatus::stale;
    }
    if (session.session == 0U || session.generation == 0U)
    {
        return ModuleStatus::invalid;
    }
    auto& entry = **slot;
    if (entry.lifecycle != Lifecycle::loaded)
    {
        return ModuleStatus::busy;
    }
    const bool radio_role = role == ModuleRole::radio;
    const bool native_audio_role = role == ModuleRole::native_audio;
    const auto required = radio_role ? Resources::radio : (native_audio_role ? Resources::audio : Resources::none);
    if ((required != Resources::none && resources != Resources::none && resources != required) ||
        (claims_nothing(role) && resources != Resources::none))
    {
        return ModuleStatus::invalid;
    }
    auto claim = ResourceClaim::acquire(session, required == Resources::none ? resources : required);
    if (!claim)
    {
        return claim.error();
    }
    if (native_audio_role)
    {
        mState->bind_audio_supervision(entry, session);
    }
    const std::span<const ModuleActivityPublication> publications = entry.publications.front().publication ?
        std::span<const ModuleActivityPublication>{entry.publications} : std::span<const ModuleActivityPublication>{};
    if (services != nullptr)
    {
        entry.local_services = *services;
        entry.local_station = true;
    }
    // The module's own code runs in the factory and in the view discovery below;
    // none of it may re-enter. The guard is held to the end of this function.
    std::optional<State::Invocation> invocation;
    if (role == ModuleRole::ale_station)
    {
        invocation.emplace(mState.get());
    }
    entry.root = entry.factory(ModuleCreateContext{session, publications, services != nullptr ? &entry.local_services : nullptr});
    if (entry.root == nullptr)
    {
        entry.local_services = {};
        entry.local_station = false;
        mState->retire_supervision(entry, true);
        return ModuleStatus::failed;
    }
    entry.session = session;
    entry.claim = std::move(*claim);
    entry.role = role;
    entry.views = entry.root->roles();
    if (!views_match_role(role, entry.views) || (services != nullptr && entry.views.station_owner == nullptr))
    {
        entry.lifecycle = Lifecycle::stop_needed;
        return ModuleStatus::unsupported;
    }
    entry.lifecycle = Lifecycle::created;
    // A station provider takes its settings as commands, not at configuration.
    entry.configured = role == ModuleRole::lifecycle || role == ModuleRole::logging || role == ModuleRole::http_client ||
                       role == ModuleRole::ale_station;
    return ModuleStatus::ok;
}

ModuleStatus ModuleRegistry::configure_file(ModuleId module, SessionStamp session, std::string_view path, AudioSourceStamp source) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::created, ModuleRole::file_audio);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    if (source.session != session || source.source == 0U || source.epoch == 0U)
    {
        entry.configured = false;
        return ModuleStatus::invalid;
    }
    const auto status = entry.views.audio->configure_file(path, source);
    entry.configured = status == ModuleStatus::ok;
    if (entry.configured)
    {
        entry.capture_source = source;
    }
    return mState->checked(entry, status);
}

ModuleStatus ModuleRegistry::configure_ale(ModuleId module, SessionStamp session, const AleRxProfile& profile) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::created, ModuleRole::ale_receive);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    const auto status = entry.views.ale_receive->apply_profile(profile);
    entry.configured = status == ModuleStatus::ok;
    return mState->checked(entry, status);
}

ModuleStatus ModuleRegistry::configure_radio(ModuleId module, SessionStamp session, const RadioEndpoint& endpoint) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::created, ModuleRole::radio);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    const auto status = entry.views.radio->configure(endpoint);
    entry.configured = status == ModuleStatus::ok;
    return mState->checked(entry, status);
}

ModuleResult<AudioListResult> ModuleRegistry::enumerate_audio(ModuleId module, SessionStamp session, AudioDirection direction, std::span<AudioDeviceDescriptor> output) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::created, ModuleRole::native_audio, Lifecycle::running);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    if (output.size() > audio_max_devices)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    auto& entry = **selected;
    auto listed = entry.views.native_audio->enumerate(direction, output);
    if (!listed)
    {
        return std::unexpected(mState->checked(entry, listed.error()));
    }
    return listed->count <= output.size() ? listed : ModuleResult<AudioListResult>{std::unexpected(ModuleStatus::failed)};
}

ModuleResult<AudioListResult> ModuleRegistry::audio_formats(ModuleId module, SessionStamp session, AudioDirection direction, const AudioDeviceId& device,
                                                           std::span<AudioFormat> output) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::created, ModuleRole::native_audio, Lifecycle::running);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    if (output.size() > audio_max_formats)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    auto& entry = **selected;
    auto listed = entry.views.native_audio->formats(direction, device, output);
    if (!listed)
    {
        return std::unexpected(mState->checked(entry, listed.error()));
    }
    return listed->count <= output.size() ? listed : ModuleResult<AudioListResult>{std::unexpected(ModuleStatus::failed)};
}

ModuleStatus ModuleRegistry::supports_audio(ModuleId module, SessionStamp session, AudioDirection direction, const AudioEndpointSelection& endpoint) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::created, ModuleRole::native_audio, Lifecycle::running);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.native_audio->supports(direction, endpoint));
}

ModuleStatus ModuleRegistry::configure_native_audio(ModuleId module, SessionStamp session, const NativeAudioConfiguration& configuration) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::created, ModuleRole::native_audio);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    entry.configured = false;
    const auto source = configuration.source;
    if ((!configuration.capture && !configuration.playback && !configuration.monitor) ||
        (configuration.capture && (source.session != session || source.source == 0U || source.epoch == 0U)) ||
        (configuration.playback.has_value() != (configuration.playback_stream != 0U)) ||
        (configuration.monitor.has_value() != (configuration.monitor_stream != 0U)) ||
        (configuration.playback_stream != 0U && configuration.playback_stream == configuration.monitor_stream) ||
        (shares_audio_output(configuration) && configuration.playback->format != configuration.monitor->format))
    {
        return ModuleStatus::invalid;
    }
    const auto status = entry.views.native_audio->configure(configuration);
    entry.configured = status == ModuleStatus::ok;
    if (entry.configured)
    {
        entry.audio_configuration = configuration;
        entry.capture_source = source;
    }
    return mState->checked(entry, status);
}

ModuleResult<AudioNativeSnapshot> ModuleRegistry::native_audio_snapshot(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::native_audio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    const auto snapshot = entry.views.native_audio->native_snapshot();
    if (!matches_audio_configuration(entry.audio_configuration, snapshot))
    {
        entry.lifecycle = Lifecycle::stop_needed;
        return std::unexpected(ModuleStatus::failed);
    }
    return snapshot;
}

ModuleResult<AudioHardwareLevel> ModuleRegistry::hardware_audio_level(ModuleId module, SessionStamp session, AudioDirection direction) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::native_audio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    auto level = entry.views.native_audio->hardware_level(direction);
    return level ? level : ModuleResult<AudioHardwareLevel>{std::unexpected(mState->checked(entry, level.error()))};
}

ModuleResult<AudioHardwareLevel> ModuleRegistry::set_hardware_audio_level(ModuleId module, SessionStamp session, AudioDirection direction, AudioLevelSetting setting) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::native_audio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    auto level = entry.views.native_audio->set_hardware_level(direction, setting.unit, setting.value);
    return level ? level : ModuleResult<AudioHardwareLevel>{std::unexpected(mState->checked(entry, level.error()))};
}

ModuleStatus ModuleRegistry::start(ModuleId module) noexcept
{
    if (!mState)
    {
        return unavailable_status();
    }
    if (mState->in_station_invocation)
    {
        return ModuleStatus::busy;
    }
    const auto slot = mState->locate(module);
    if (slot == mState->entries.end())
    {
        return ModuleStatus::stale;
    }
    auto& entry = **slot;
    if (entry.lifecycle != Lifecycle::created)
    {
        return ModuleStatus::busy;
    }
    if (!entry.configured)
    {
        return ModuleStatus::unavailable;
    }
    for (const auto dependency : entry.dependencies)
    {
        if (dependency.value == 0U)
        {
            break;
        }
        const auto parent = mState->locate(dependency);
        if (parent == mState->entries.end() || (*parent)->lifecycle != Lifecycle::running || (*parent)->session != entry.session)
        {
            return ModuleStatus::unavailable;
        }
    }
    entry.lifecycle = Lifecycle::stop_needed;
    mState->expect_capture(entry, ExpectedActivityState::starting);
    mState->expect_outputs(entry, ExpectedActivityState::starting);
    std::optional<State::Invocation> invocation;
    if (entry.role == ModuleRole::ale_station)
    {
        invocation.emplace(mState.get());
    }
    // The guard stays until this function returns: the error path reads the
    // root's diagnostic, which is its code too.
    const auto status = entry.root->start();
    if (status != ModuleStatus::ok)
    {
        return mState->checked(entry, status);
    }
    if (entry.role == ModuleRole::native_audio &&
        !matches_audio_configuration(entry.audio_configuration, entry.views.native_audio->native_snapshot()))
    {
        return ModuleStatus::failed;
    }
    entry.lifecycle = Lifecycle::running;
    mState->expect_capture(entry, ExpectedActivityState::active);
    mState->expect_outputs(entry, ExpectedActivityState::idle);
    return ModuleStatus::ok;
}

ModuleResult<RadioTicket> ModuleRegistry::submit_radio(ModuleId module, SessionStamp session, const RadioRequest& request) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::radio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    if (entry.pending_radio)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    if (request.preparation_budget_ms != 0U && request.operation != RadioOperation::key)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    auto ticket = entry.views.radio->submit(request);
    if (!ticket)
    {
        return std::unexpected(mState->checked(entry, ticket.error()));
    }
    if (ticket->value == 0U)
    {
        entry.lifecycle = Lifecycle::stop_needed;
        return std::unexpected(ModuleStatus::failed);
    }
    entry.pending_radio = std::pair{*ticket, request};
    return ticket;
}

ModuleResult<std::optional<RadioCompletion>> ModuleRegistry::poll_radio_operation(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::radio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    auto completed = entry.views.radio->poll_operation();
    if (!completed)
    {
        return std::unexpected(mState->checked(entry, completed.error()));
    }
    if (!*completed)
    {
        return completed;
    }
    const auto& result = **completed;
    const bool confirms_frequency = result.operation == RadioOperation::tune_usb ||
                                    result.operation == RadioOperation::key;
    const bool valid = entry.pending_radio && result.ticket == entry.pending_radio->first &&
                       result.operation == entry.pending_radio->second.operation &&
                       (result.status != ModuleStatus::ok || !confirms_frequency ||
                        (result.confirmed && result.confirmed->frequency_hz == entry.pending_radio->second.frequency_hz));
    entry.pending_radio.reset();
    if (!valid)
    {
        entry.lifecycle = Lifecycle::stop_needed;
        return std::unexpected(ModuleStatus::failed);
    }
    mState->checked(entry, result.status);
    return completed;
}

ModuleStatus ModuleRegistry::cancel_radio_key(ModuleId module, SessionStamp session, RadioTicket ticket) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::radio);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    if (!entry.pending_radio || entry.pending_radio->first != ticket ||
        entry.pending_radio->second.operation != RadioOperation::key)
    {
        return ModuleStatus::stale;
    }
    return mState->checked(entry, entry.views.radio->cancel_key(ticket));
}

ModuleResult<RadioSnapshot> ModuleRegistry::radio_snapshot(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::radio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    const auto& entry = **selected;
    const auto snapshot = entry.views.radio->snapshot();
    mState->checked(entry, snapshot.fault);
    return snapshot;
}

ModuleResult<AudioCaptureResult> ModuleRegistry::read_capture(ModuleId module, SessionStamp session, std::span<std::byte> buffer) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, std::nullopt);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    const bool file = entry.role == ModuleRole::file_audio;
    const auto* format = file ? &replay_pcm16_format :
                         (entry.role == ModuleRole::native_audio && entry.audio_configuration.capture ? &entry.audio_configuration.capture->format : nullptr);
    if (format == nullptr)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    const auto frame_bytes = audio_frame_bytes(*format);
    if (frame_bytes == 0U || buffer.empty() || buffer.size() > audio_block_max_bytes || buffer.size() % frame_bytes != 0U)
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    if (entry.capture_eof)
    {
        return AudioEnd{entry.capture_source, entry.next_capture_frame};
    }

    auto capture = entry.views.audio_input->capture(buffer);
    if (!capture)
    {
        mState->checked(entry, capture.error());
        return capture;
    }
    if (const auto* block = std::get_if<AudioBlockInfo>(&*capture);
        block != nullptr && block->source == entry.capture_source && block->format == *format &&
        block->first_frame == entry.next_capture_frame && block->frames != 0U && block->frames <= buffer.size() / frame_bytes &&
        block->frames <= std::numeric_limits<std::uint64_t>::max() - entry.next_capture_frame)
    {
        entry.next_capture_frame += block->frames;
        return capture;
    }
    if (!file && std::holds_alternative<AudioPending>(*capture))
    {
        return capture;
    }
    if (const auto* gap = std::get_if<AudioDiscontinuity>(&*capture);
        !file && gap != nullptr && gap->source.session == entry.capture_source.session && gap->source.source == entry.capture_source.source &&
        entry.capture_source.epoch != std::numeric_limits<std::uint64_t>::max() && gap->source.epoch == entry.capture_source.epoch + 1U &&
        gap->reason != AudioGapReason::subscriber_overflow)
    {
        entry.capture_source = gap->source;
        entry.next_capture_frame = gap->next_frame;
        return capture;
    }
    if (const auto* end = std::get_if<AudioEnd>(&*capture);
        file && end != nullptr && end->source == entry.capture_source && entry.next_capture_frame != 0U && end->end_frame == entry.next_capture_frame)
    {
        entry.capture_eof = true;
        return capture;
    }
    entry.lifecycle = Lifecycle::stop_needed;
    return std::unexpected(ModuleStatus::failed);
}

void ModuleRegistry::note_audio_ingress(ModuleId module, const AudioBlockInfo& block) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, block.source.session, Lifecycle::running, ModuleRole::native_audio);
    if (selected && (*selected)->capture_source == block.source && (*selected)->audio_supervision.ingress_identity().activity_index != 0U)
    {
        auto& entry = **selected;
        static_cast<void>(entry.audio_supervision.report_ingress({.position = ++entry.ingress_blocks,
            .acquired_monotonic_us = supervision_now_us(), .time_valid = true}));
    }
}

ModuleResult<AudioInputSnapshot> ModuleRegistry::input_snapshot(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, std::nullopt);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    const auto& entry = **selected;
    if (entry.role != ModuleRole::file_audio && entry.role != ModuleRole::native_audio)
    {
        return std::unexpected(ModuleStatus::unsupported);
    }
    return entry.views.audio_input->input_snapshot();
}

ModuleResult<std::optional<std::uint64_t>> ModuleRegistry::file_total_frames(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::file_audio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.audio->total_frames();
}

ModuleResult<AudioPlaybackToken> ModuleRegistry::begin_audio_playback(ModuleId module, SessionStamp session, std::uint64_t stream) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::native_audio);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    const auto slot = audio_output_slot(entry.audio_configuration, stream);
    if (!slot)
    {
        return std::unexpected(ModuleStatus::stale);
    }
    auto& grant = entry.output_grants[*slot];
    if (grant.active)
    {
        return std::unexpected(ModuleStatus::busy);
    }
    const AudioPlaybackToken token{session, stream, detail::issue_identity()};
    if (token.request == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }

    mState->expect_output(entry, token.stream, ExpectedActivityState::starting);
    const auto status = entry.views.native_audio->begin_playback(token);
    if (status != ModuleStatus::ok)
    {
        if (status == ModuleStatus::failed)
        {
            entry.lifecycle = Lifecycle::stop_needed;
            mState->expect_output(entry, token.stream, ExpectedActivityState::draining);
        }
        else
        {
            mState->expect_output(entry, token.stream, ExpectedActivityState::idle);
        }
        return std::unexpected(mState->checked(entry, status));
    }
    mState->expect_output(entry, token.stream, ExpectedActivityState::idle);
    grant = {.token = token, .active = true};
    return token;
}

ModuleStatus ModuleRegistry::submit_audio_playback(ModuleId module, AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes) noexcept
{
    const auto selected = State::scoped_playback(mState.get(), module, token);
    if (!selected)
    {
        return selected.error();
    }
    auto& [entry, grant] = *selected;
    if (!grant.active || grant.end)
    {
        return ModuleStatus::unavailable;
    }
    const auto& configuration = entry.audio_configuration;
    const auto& format = token.stream == configuration.playback_stream ? configuration.playback->format : configuration.monitor->format;
    const auto frame_bytes = audio_frame_bytes(format);
    if (frame_bytes == 0U || bytes.empty() || bytes.size() > audio_block_max_bytes || bytes.size() % frame_bytes != 0U ||
        first_frame != grant.submitted || bytes.size() / frame_bytes > std::numeric_limits<std::uint64_t>::max() - grant.submitted)
    {
        return ModuleStatus::invalid;
    }
    const auto status = entry.views.native_audio->submit_playback(token, first_frame, bytes);
    if (status == ModuleStatus::ok)
    {
        grant.submitted += bytes.size() / frame_bytes;
        mState->expect_playback(entry, grant, true);
    }
    return mState->checked(entry, status);
}

ModuleStatus ModuleRegistry::finish_audio_playback(ModuleId module, AudioPlaybackToken token, std::uint64_t end_frame) noexcept
{
    const auto selected = State::scoped_playback(mState.get(), module, token);
    if (!selected)
    {
        return selected.error();
    }
    auto& [entry, grant] = *selected;
    if (!grant.active)
    {
        return ModuleStatus::unavailable;
    }
    if (end_frame != grant.submitted)
    {
        return ModuleStatus::invalid;
    }
    if (grant.end)
    {
        return ModuleStatus::ok;
    }
    const auto status = entry.views.native_audio->finish_playback(token, end_frame);
    if (status == ModuleStatus::ok)
    {
        grant.end = end_frame;
    }
    return mState->checked(entry, status);
}

ModuleResult<AudioPlaybackProgress> ModuleRegistry::audio_playback_progress(ModuleId module, AudioPlaybackToken token) noexcept
{
    const auto selected = State::scoped_playback(mState.get(), module, token);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& [entry, grant] = *selected;
    auto progress = entry.views.native_audio->playback_progress(token);
    if (!progress)
    {
        return std::unexpected(mState->checked(entry, progress.error()));
    }
    if (progress->token != token || progress->submitted_frames != grant.submitted || progress->played_frames < grant.played || progress->played_frames > grant.submitted ||
        (progress->phase == AudioPlaybackPhase::played && (!grant.end || progress->played_frames != *grant.end)))
    {
        entry.lifecycle = Lifecycle::stop_needed;
        return std::unexpected(ModuleStatus::failed);
    }
    grant.played = progress->played_frames;
    mState->expect_playback(entry, grant, grant.played != grant.submitted);
    if (progress->phase == AudioPlaybackPhase::played)
    {
        grant.active = false;
    }
    return progress;
}

ModuleStatus ModuleRegistry::abort_audio_playback(ModuleId module, AudioPlaybackToken token) noexcept
{
    const auto selected = State::scoped_playback(mState.get(), module, token);
    if (!selected)
    {
        return selected.error();
    }
    auto& [entry, grant] = *selected;
    if (!grant.active)
    {
        return ModuleStatus::unavailable;
    }
    mState->expect_output(entry, token.stream, ExpectedActivityState::draining);
    const auto status = entry.views.native_audio->abort_playback(token);
    if (status == ModuleStatus::ok)
    {
        mState->expect_output(entry, token.stream, ExpectedActivityState::idle);
        grant.supervised_work = false;
        grant.active = false;
    }
    return mState->checked(entry, status);
}

ModuleStatus ModuleRegistry::finish_ale_file(ModuleId module, SessionStamp session, std::uint64_t end_frame) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.ale_receive->finish(end_frame));
}

ModuleStatus ModuleRegistry::submit_ale(ModuleId module, const AudioBlockInfo& block, std::span<const std::byte> pcm,
                                        std::uint32_t input_level) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, block.source.session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.ale_receive->submit(block, pcm, input_level));
}

ModuleStatus ModuleRegistry::gap_ale(ModuleId module, const AudioDiscontinuity& gap) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, gap.source.session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.ale_receive->gap(gap));
}

ModuleResult<std::optional<AleRxObservation>> ModuleRegistry::poll_ale_observation(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    auto& entry = **selected;
    auto observation = entry.views.ale_receive->poll();
    if (!observation)
    {
        mState->checked(entry, observation.error());
        return observation;
    }
    if (*observation && ((*observation)->session != session || ((*observation)->frame && (*observation)->frame->command_count > (*observation)->frame->commands.size())))
    {
        entry.lifecycle = Lifecycle::stop_needed;
        return std::unexpected(ModuleStatus::failed);
    }
    return observation;
}

ModuleResult<AleRxProgress> ModuleRegistry::ale_progress(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_receive->progress();
}

ModuleStatus ModuleRegistry::fence_ale_channel(ModuleId module, SessionStamp session, const AleStationRxContext& context) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.ale_receive->fence_channel(context));
}

ModuleStatus ModuleRegistry::poll_ale_protocol(ModuleId module, SessionStamp session, ::modem_app::AleProtocolObservation& observation) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.ale_receive->poll_protocol(observation));
}

ModuleResult<AleStationRxActivity> ModuleRegistry::ale_station_activity(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_receive);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_receive->station_activity();
}

ModuleStatus ModuleRegistry::configure_recording(ModuleId module, AudioSourceStamp source, std::string_view path, const AudioFormat& format) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, source.session, Lifecycle::created, ModuleRole::recording);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    entry.configured = false;
    if (source.source == 0U || source.epoch == 0U)
    {
        return ModuleStatus::invalid;
    }
    const auto status = entry.views.recording->configure(path, source, format);
    entry.configured = status == ModuleStatus::ok;
    if (entry.configured)
    {
        entry.capture_source = source;
    }
    return mState->checked(entry, status);
}

ModuleStatus ModuleRegistry::submit_recording(ModuleId module, const AudioBlockInfo& block, std::span<const std::byte> bytes) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, block.source.session, Lifecycle::running, ModuleRole::recording);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    if (block.source != entry.capture_source)
    {
        return ModuleStatus::stale;
    }
    return mState->checked(entry, entry.views.recording->submit(block, bytes));
}

ModuleResult<RecordingProgress> ModuleRegistry::recording_progress(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::recording);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.recording->progress();
}

ModuleResult<RecordingProgress> ModuleRegistry::close_recording(ModuleId module, SessionStamp session) noexcept
{
    RecordingProgress recording{};
    const auto status = close_entry(module, session, &recording, nullptr);
    return status == ModuleStatus::ok ? ModuleResult<RecordingProgress>{recording} : std::unexpected(status);
}

ModuleStatus ModuleRegistry::set_logging_filter(ModuleId module, SessionStamp session, LogLevel level,
                                                 LogCategory category) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::logging);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.logging->set_filter(level, category));
}

ModuleStatus ModuleRegistry::submit_log(ModuleId module, SessionStamp session, const LogRecord& record) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::logging);
    if (!selected)
    {
        return selected.error();
    }
    return (*selected)->views.logging->submit(record);
}

ModuleResult<std::size_t> ModuleRegistry::drain_log_display(ModuleId module, SessionStamp session,
                                                            std::span<LogRecord> out) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::logging, Lifecycle::drain_needed);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    const auto count = (*selected)->views.logging->drain_display(out);
    return count <= out.size() ? ModuleResult<std::size_t>{count} : std::unexpected(ModuleStatus::failed);
}

ModuleStatus ModuleRegistry::set_logging_file(ModuleId module, SessionStamp session, std::string_view path) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::logging);
    if (!selected)
    {
        return selected.error();
    }
    auto& entry = **selected;
    return mState->checked(entry, entry.views.logging->set_file(path));
}

ModuleResult<LoggingSnapshot> ModuleRegistry::logging_snapshot(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::logging, Lifecycle::drain_needed);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.logging->snapshot();
}

ModuleResult<LoggingSnapshot> ModuleRegistry::close_logging(ModuleId module, SessionStamp session) noexcept
{
    LoggingSnapshot logging{};
    const auto status = close_entry(module, session, nullptr, &logging);
    return status == ModuleStatus::ok ? ModuleResult<LoggingSnapshot>{logging} : std::unexpected(status);
}

ModuleResult<HttpTicket> ModuleRegistry::submit_http(ModuleId module, SessionStamp session, const HttpPostRequest& request) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::http_client);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.http_client->submit(request);
}

ModuleResult<std::optional<HttpCompletion>> ModuleRegistry::poll_http(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::http_client, Lifecycle::drain_needed);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.http_client->poll();
}

ModuleStatus ModuleRegistry::cancel_http(ModuleId module, SessionStamp session, HttpTicket ticket) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::http_client);
    if (!selected)
    {
        return selected.error();
    }
    return (*selected)->views.http_client->cancel(ticket);
}

ModuleResult<HttpClientSnapshot> ModuleRegistry::http_snapshot(ModuleId module, SessionStamp session) noexcept
{
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::http_client, Lifecycle::drain_needed);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.http_client->snapshot();
}

ModuleResult<HttpClientFinal> ModuleRegistry::close_http(ModuleId module, SessionStamp session) noexcept
{
    HttpClientFinal http{};
    const auto status = close_entry(module, session, nullptr, nullptr, &http);
    return status == ModuleStatus::ok ? ModuleResult<HttpClientFinal>{http} : std::unexpected(status);
}

ModuleResult<station::ProviderInfo> ModuleRegistry::station_info(ModuleId module, SessionStamp session) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_station, Lifecycle::created);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_station->info();
}

ModuleResult<station::SubmitStatus> ModuleRegistry::submit_station(ModuleId module, SessionStamp session,
                                                                   const station::StationRequestView& request) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_station);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_station->submit(request);
}

ModuleResult<station::ResultCount> ModuleRegistry::poll_station_results(ModuleId module, SessionStamp session,
                                                                        std::span<station::StationCommandResult> results) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_station);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_station->poll_results(results);
}

ModuleResult<station::SnapshotCopy> ModuleRegistry::copy_station_snapshot(ModuleId module, SessionStamp session, station::Revision after,
                                                                          station::Snapshot& snapshot) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_station);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_station->copy_snapshot(after, snapshot);
}

ModuleResult<station::EventBatch> ModuleRegistry::read_station_events(ModuleId module, SessionStamp session, station::EventCursor cursor,
                                                                      std::span<station::StationEvent> events) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_station);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_station->read_events(cursor, events);
}

ModuleResult<station::DetachStatus> ModuleRegistry::request_station_detach(ModuleId module, SessionStamp session) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_station);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_station->request_detach();
}

ModuleResult<station::ProviderLifecycle> ModuleRegistry::station_lifecycle(ModuleId module, SessionStamp session) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto selected = State::scoped_entry(mState.get(), module, session, Lifecycle::running, ModuleRole::ale_station, Lifecycle::created);
    if (!selected)
    {
        return std::unexpected(selected.error());
    }
    return (*selected)->views.ale_station->lifecycle();
}

ModuleStatus ModuleRegistry::step_station(ModuleId module, SessionStamp session) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return State::refused(mState.get());
    }
    const auto owner = State::live_station_owner(mState.get(), module, session);
    if (!owner)
    {
        return owner.error();
    }
    (*owner)->step();
    return ModuleStatus::ok;
}

ModuleStatus ModuleRegistry::stop_station(ModuleId module, SessionStamp session, StationStopCause cause) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return State::refused(mState.get());
    }
    const auto owner = State::live_station_owner(mState.get(), module, session);
    if (!owner)
    {
        return owner.error();
    }
    return (*owner)->stop(cause);
}

ModuleStatus ModuleRegistry::connect_remote(ModuleId module, SessionStamp session, std::string_view port) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return State::refused(mState.get());
    }
    const auto link = State::live_remote_link(mState.get(), module, session);
    if (!link)
    {
        return link.error();
    }
    return (*link)->connect(port);
}

ModuleStatus ModuleRegistry::disconnect_remote(ModuleId module, SessionStamp session) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return State::refused(mState.get());
    }
    const auto link = State::live_remote_link(mState.get(), module, session);
    if (!link)
    {
        return link.error();
    }
    (*link)->disconnect();
    return ModuleStatus::ok;
}

ModuleResult<RemoteLinkStatus> ModuleRegistry::remote_status(ModuleId module, SessionStamp session) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto link = State::live_remote_link(mState.get(), module, session);
    if (!link)
    {
        return std::unexpected(link.error());
    }
    return (*link)->status();
}

ModuleResult<bool> ModuleRegistry::station_idle(ModuleId module, SessionStamp session) noexcept
{
    State::Invocation call{mState.get()};
    if (!call.entered())
    {
        return std::unexpected(State::refused(mState.get()));
    }
    const auto owner = State::live_station_owner(mState.get(), module, session);
    if (!owner)
    {
        return std::unexpected(owner.error());
    }
    return (*owner)->idle();
}

ModuleResult<station::ProviderLifecycle> ModuleRegistry::close_station(ModuleId module, SessionStamp session) noexcept
{
    station::ProviderLifecycle last{};
    const auto status = close_entry(module, session, nullptr, nullptr, nullptr, &last);
    return status == ModuleStatus::ok ? ModuleResult<station::ProviderLifecycle>{last} : std::unexpected(status);
}

ModuleStatus ModuleRegistry::close(ModuleId module) noexcept
{
    return close_entry(module, {}, nullptr, nullptr);
}

ModuleStatus ModuleRegistry::close_entry(ModuleId module, SessionStamp session, RecordingProgress* recording, LoggingSnapshot* logging,
                                         HttpClientFinal* http, station::ProviderLifecycle* station) noexcept
{
    if (!mState)
    {
        return unavailable_status();
    }
    if (mState->in_station_invocation)
    {
        return ModuleStatus::busy;
    }
    const auto slot = mState->locate(module);
    if (slot == mState->entries.end())
    {
        return ModuleStatus::stale;
    }
    if (mState->has_dependents(module))
    {
        return ModuleStatus::busy;
    }
    auto& entry = **slot;
    // The detach, stop, drain and Release of a station root run its own code.
    std::optional<State::Invocation> invocation;
    if (entry.role == ModuleRole::ale_station)
    {
        invocation.emplace(mState.get());
    }
    if ((entry.root != nullptr && final_word_mismatch(entry, session, ModuleRole::recording, recording != nullptr)) ||
        final_word_mismatch(entry, session, ModuleRole::logging, logging != nullptr) ||
        final_word_mismatch(entry, session, ModuleRole::http_client, http != nullptr) ||
        final_word_mismatch(entry, session, ModuleRole::ale_station, station != nullptr))
    {
        return ModuleStatus::stale;
    }
    if (const auto released = release_station(entry); released != ModuleStatus::ok)
    {
        return mState->checked(entry, released);
    }
    if (entry.root != nullptr)
    {
        mState->expect_capture(entry, ExpectedActivityState::draining);
        mState->expect_outputs(entry, ExpectedActivityState::draining);
        if (const auto stopped = quiesce(entry); stopped != ModuleStatus::ok)
        {
            mState->retire_supervision(entry, false);
            return mState->checked(entry, stopped);
        }
        mState->remember_drain_diagnostic(entry);
        const auto released = entry.root->Release();
        if (released != ModuleStatus::ok)
        {
            mState->retire_supervision(entry, false);
            return mState->checked(entry, released);
        }
        entry.root = nullptr;
        entry.views = {};
    }
    mState->retire_supervision(entry, true);
    if (recording != nullptr)
    {
        *recording = entry.recording_final;
    }
    if (logging != nullptr)
    {
        *logging = entry.logging_final;
    }
    if (http != nullptr)
    {
        *http = entry.http_final;
    }
    if (station != nullptr)
    {
        *station = entry.station_final;
    }
    slot->reset();
    return ModuleStatus::ok;
}

ModuleStatus ModuleRegistry::shutdown() noexcept
{
    if (!mState)
    {
        return unavailable_status();
    }
    for (;;)
    {
        ModuleId latest{};
        for (const auto& entry : mState->entries)
        {
            if (entry && entry->id.value > latest.value)
            {
                latest = entry->id;
            }
        }
        if (latest.value == 0U)
        {
            return ModuleStatus::ok;
        }
        const auto status = close(latest);
        if (status != ModuleStatus::ok)
        {
            return status;
        }
    }
}

ModuleDiagnostics ModuleRegistry::diagnostics() const noexcept
{
    return mState ? mState->diagnostics : ModuleDiagnostics{};
}

} // namespace modem_app::terminal
