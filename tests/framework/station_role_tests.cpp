/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The ALE station role, reached the way the host reaches it: a loaded module
// behind ModuleRegistry. The provider is the stand-in in synthetic_station.cpp.
#include "module_registry.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;
namespace station = modem_app::station;

constexpr SessionStamp session{1U, 1U};
constexpr station::Token epoch = 3U;
constexpr station::Binding first_binding = 1U;

std::filesystem::path fixture_path()
{
    const auto* path = std::getenv("TERMINAL_ST01_MODULE");
    REQUIRE(path != nullptr);
    return std::filesystem::path{path};
}

void select_station(const char* option)
{
#if defined(_WIN32)
    REQUIRE(_putenv_s("TERMINAL_ST01_STATION", option) == 0);
#else
    REQUIRE((*option == '\0' ? unsetenv("TERMINAL_ST01_STATION") : setenv("TERMINAL_ST01_STATION", option, 1)) == 0);
#endif
}

// Tells the stand-in provider that the station is back under another session.
void select_session(const char* value)
{
#if defined(_WIN32)
    REQUIRE(_putenv_s("TERMINAL_ST01_STATION_SESSION", value) == 0);
#else
    REQUIRE((*value == '\0' ? unsetenv("TERMINAL_ST01_STATION_SESSION") : setenv("TERMINAL_ST01_STATION_SESSION", value, 1)) == 0);
#endif
}

// Loads the module and creates it with the requested role while the factory
// is told which provider to build.
ModuleStatus create(ModuleRegistry& registry, ModuleId module, const char* provider, ModuleRole role, Resources resources = Resources::none)
{
    select_station(provider);
    const auto status = registry.create(module, session, role, resources);
    select_station("");
    return status;
}

ModuleId running_station(ModuleRegistry& registry, const char* provider)
{
    const auto module = registry.load(fixture_path());
    REQUIRE(module);
    REQUIRE(create(registry, *module, provider, ModuleRole::ale_station) == ModuleStatus::ok);
    REQUIRE(registry.start(*module) == ModuleStatus::ok);
    return *module;
}

// Reads every waiting result through a small caller buffer.
std::vector<station::StationCommandResult> drain_results(ModuleRegistry& registry, ModuleId module)
{
    std::vector<station::StationCommandResult> all;
    auto buffer = std::make_unique<std::array<station::StationCommandResult, 4U>>();
    for (;;)
    {
        const auto count = registry.poll_station_results(module, session, *buffer);
        REQUIRE(count);
        REQUIRE(count->written <= buffer->size());
        all.insert(all.end(), buffer->begin(), buffer->begin() + static_cast<std::ptrdiff_t>(count->written));
        if (!count->more_pending)
        {
            return all;
        }
        REQUIRE(count->written != 0U);
    }
}

TEST_CASE("The station role is given only to a provider that offers it, and to nothing else", "[standalone-terminal][standalone-st01][remote-ale-p1]")
{
    ModuleRegistry registry;
    // A module with no station provider cannot be created as a station.
    const auto plain = registry.load(fixture_path());
    REQUIRE(plain);
    CHECK(create(registry, *plain, "", ModuleRole::ale_station) == ModuleStatus::unsupported);
    REQUIRE(registry.close(*plain) == ModuleStatus::ok);

    // A station provider is not started under another role, and the role
    // takes no audio or radio claim in the registry.
    const auto other = registry.load(fixture_path());
    REQUIRE(other);
    CHECK(create(registry, *other, "local", ModuleRole::lifecycle) == ModuleStatus::unsupported);
    REQUIRE(registry.close(*other) == ModuleStatus::ok);
    const auto claimed = registry.load(fixture_path());
    REQUIRE(claimed);
    CHECK(create(registry, *claimed, "local", ModuleRole::ale_station, Resources::audio) == ModuleStatus::invalid);
    REQUIRE(registry.close(*claimed) == ModuleStatus::ok);

    // Created but not started: identity is readable, commands are not taken.
    const auto module = registry.load(fixture_path());
    REQUIRE(module);
    REQUIRE(create(registry, *module, "remote", ModuleRole::ale_station) == ModuleStatus::ok);
    const auto info = registry.station_info(*module, session);
    REQUIRE(info);
    CHECK(info->location == station::StationLocation::remote);
    CHECK(info->boot_id != 0U);
    const auto early = registry.submit_station(*module, session, {.correlation = 1U, .operation = station::Operation::stop_ale, .binding = first_binding});
    REQUIRE_FALSE(early);
    CHECK(early.error() == ModuleStatus::unavailable);
    // Another session's stamp reaches nothing.
    CHECK(registry.station_info(*module, SessionStamp{2U, 1U}).error() == ModuleStatus::stale);
    REQUIRE(registry.close(*module) == ModuleStatus::ok);
}

TEST_CASE("An admitted station command is copied, has its results reserved and is answered once", "[standalone-terminal][standalone-st01][remote-ale-p1]")
{
    ModuleRegistry registry;
    const auto module = running_station(registry, "local");
    const station::Scope scope{.station_epoch = epoch, .command_scope = 4U};

    // The caller's text is gone before the station looks at the command.
    {
        auto peer = std::make_unique<std::string>("W1AW");
        auto text = std::make_unique<std::string>("QSL AT 1800Z");
        const auto submitted =
            registry.submit_station(module, session, {.correlation = 1U, .operation = station::Operation::call_with_message, .binding = first_binding, .scope = scope, .peer = *peer, .text = *text});
        REQUIRE(submitted);
        REQUIRE(*submitted == station::SubmitStatus::accepted);
        peer->assign(peer->size(), '#');
        text->assign(text->size(), '#');
    }
    // Seven more fill the ordinary places; the next is refused with nothing kept.
    for (std::uint64_t correlation = 2U; correlation <= station::max_ordinary_outstanding; ++correlation)
    {
        const auto submitted = registry.submit_station(module, session, {.correlation = correlation, .operation = station::Operation::scan, .binding = first_binding, .scope = scope});
        REQUIRE(submitted);
        REQUIRE(*submitted == station::SubmitStatus::accepted);
    }
    const auto refused = registry.submit_station(module, session, {.correlation = 50U, .operation = station::Operation::scan, .binding = first_binding, .scope = scope});
    REQUIRE(refused);
    CHECK(*refused == station::SubmitStatus::busy);
    // Stop ALE is still admitted, with no scope at all.
    const auto stop = registry.submit_station(module, session, {.correlation = 60U, .operation = station::Operation::stop_ale, .binding = first_binding});
    REQUIRE(stop);
    CHECK(*stop == station::SubmitStatus::accepted);
    // A shape the role cannot carry is refused at the door.
    const auto shape = registry.submit_station(module, session, {.correlation = 61U, .operation = station::Operation::hello, .binding = first_binding});
    REQUIRE(shape);
    CHECK(*shape == station::SubmitStatus::unsupported);

    // A zero-length buffer consumes nothing.
    const auto none = registry.poll_station_results(module, session, {});
    REQUIRE(none);
    CHECK(none->written == 0U);
    CHECK(none->more_pending);

    const auto results = drain_results(registry, module);
    // Nine admitted mutations: an accepted and a terminal result each.
    REQUIRE(results.size() == 18U);
    for (const std::uint64_t correlation : {1ULL, 2ULL, 8ULL, 60ULL})
    {
        std::size_t accepted{};
        std::size_t terminal{};
        for (const auto& result : results)
        {
            if (result.correlation == correlation)
            {
                CHECK((station::is_terminal(result.outcome.phase) || terminal == 0U)); // accepted comes first
                (station::is_terminal(result.outcome.phase) ? terminal : accepted) += 1U;
            }
        }
        CHECK(accepted == 1U);
        CHECK(terminal == 1U);
    }
    for (const auto& result : results)
    {
        CHECK(result.correlation != 50U);
        CHECK(result.correlation != 61U);
        if (result.correlation == 1U && station::is_terminal(result.outcome.phase))
        {
            CHECK(result.outcome.phase == station::Phase::completed);
            CHECK(result.outcome.diagnostic.view() == "W1AW:QSL AT 1800Z");
        }
    }

    // The places are free again. A command built on an old station epoch is
    // rejected as stale with a single result and no accepted result.
    const auto stale = registry.submit_station(module, session, {.correlation = 70U, .operation = station::Operation::scan, .binding = first_binding, .scope = {.station_epoch = epoch + 1U}});
    REQUIRE(stale);
    REQUIRE(*stale == station::SubmitStatus::accepted);
    const auto after = drain_results(registry, module);
    REQUIRE(after.size() == 1U);
    CHECK(after.front().outcome.phase == station::Phase::rejected);
    CHECK(after.front().outcome.status == station::Status::stale);

    REQUIRE(registry.close_station(module, session).error() == ModuleStatus::busy);
    REQUIRE(registry.close(module) == ModuleStatus::ok);
}

TEST_CASE("A station snapshot is copied only when it differs, and events are read without being consumed", "[standalone-terminal][standalone-st01][remote-ale-p1]")
{
    ModuleRegistry registry;
    const auto module = running_station(registry, "remote");

    auto snapshot = std::make_unique<station::Snapshot>();
    const auto first = registry.copy_station_snapshot(module, session, 0U, *snapshot);
    REQUIRE(first);
    REQUIRE(first->status == station::SnapshotStatus::current);
    CHECK(snapshot->revision == first->revision);
    CHECK(snapshot->scope.station_epoch == epoch);
    // Unchanged leaves the caller's storage alone.
    REQUIRE(snapshot->diagnostic.assign("caller's own"));
    const auto same = registry.copy_station_snapshot(module, session, first->revision, *snapshot);
    REQUIRE(same);
    CHECK(same->status == station::SnapshotStatus::unchanged);
    CHECK(snapshot->diagnostic.view() == "caller's own");
    // A revision the station never issued is stale, and the true state is copied.
    const auto ahead = registry.copy_station_snapshot(module, session, first->revision + 5U, *snapshot);
    REQUIRE(ahead);
    CHECK(ahead->status == station::SnapshotStatus::stale);
    CHECK(snapshot->diagnostic.empty());

    // Six applied settings records publish six events; the station keeps four.
    auto candidate = std::make_unique<station::Settings>();
    REQUIRE(candidate->own.assign("KG7HF"));
    for (std::uint64_t correlation = 1U; correlation <= 6U; ++correlation)
    {
        const auto submitted = registry.submit_station(
            module, session, {.correlation = correlation, .operation = station::Operation::apply_settings, .binding = first_binding, .scope = {.station_epoch = epoch}, .candidate = candidate.get()});
        REQUIRE(submitted);
        REQUIRE(*submitted == station::SubmitStatus::accepted);
    }
    REQUIRE(candidate->own.assign("#####"));
    REQUIRE(drain_results(registry, module).size() == 12U);

    // The settings the station holds are the ones submitted, read back as a result body.
    REQUIRE(*registry.submit_station(module, session, {.correlation = 7U, .operation = station::Operation::read_settings, .binding = first_binding}) == station::SubmitStatus::accepted);
    const auto read = drain_results(registry, module);
    REQUIRE(read.size() == 1U);
    REQUIRE(read.front().settings.has_value());
    CHECK(read.front().settings->revision == 6U);
    CHECK(read.front().settings->settings.own.view() == "KG7HF");

    auto events = std::make_unique<std::array<station::StationEvent, 8U>>();
    // A fresh cursor starts at the oldest retained event and reports no loss.
    const auto oldest = registry.read_station_events(module, session, {}, *events);
    REQUIRE(oldest);
    REQUIRE(oldest->status == station::EventBatchStatus::ok);
    REQUIRE(oldest->written == station::max_events_per_read);
    CHECK(oldest->lost_before_first == 0U);
    CHECK(oldest->more_pending);
    CHECK(events->front().meta.sequence == 3U);
    CHECK(std::get_if<station::ConfigChange>(&events->front().body) != nullptr);
    // Reading again from the same cursor returns the same events.
    const auto again = registry.read_station_events(module, session, {}, *events);
    REQUIRE(again);
    CHECK(again->written == oldest->written);
    CHECK(events->front().meta.sequence == 3U);
    // A reader that fell behind is told how many events it missed.
    auto behind = oldest->next_cursor;
    behind.next_sequence = 1U;
    const auto late = registry.read_station_events(module, session, behind, *events);
    REQUIRE(late);
    CHECK(late->lost_before_first == 2U);
    CHECK(events->front().meta.sequence == 3U);
    // The tail, then nothing more.
    const auto tail = registry.read_station_events(module, session, oldest->next_cursor, *events);
    REQUIRE(tail);
    CHECK(tail->written == 1U);
    CHECK_FALSE(tail->more_pending);
    CHECK(tail->next_cursor.next_sequence == 7U);
    // A cursor from another boot is not continued.
    auto other_boot = oldest->next_cursor;
    other_boot.boot += 1U;
    const auto reset = registry.read_station_events(module, session, other_boot, *events);
    REQUIRE(reset);
    CHECK(reset->status == station::EventBatchStatus::reset_required);
    CHECK(reset->written == 0U);

    REQUIRE(registry.close(module) == ModuleStatus::ok);
}

TEST_CASE("A command prepared before the station came back is refused, and recovered history is not live traffic", "[standalone-terminal][standalone-st01][remote-ale-p1]")
{
    ModuleRegistry registry;
    const auto module = running_station(registry, "remote");
    auto snapshot = std::make_unique<station::Snapshot>();
    auto candidate = std::make_unique<station::Settings>();
    auto events = std::make_unique<std::array<station::StationEvent, 4U>>();

    // One applied record while attached: one event, delivered live.
    REQUIRE(*registry.submit_station(module, session,
                                     {.correlation = 1U, .operation = station::Operation::apply_settings, .binding = first_binding, .scope = {.station_epoch = epoch}, .candidate = candidate.get()}) ==
            station::SubmitStatus::accepted);
    REQUIRE(drain_results(registry, module).size() == 2U);
    const auto before = registry.copy_station_snapshot(module, session, 0U, *snapshot);
    REQUIRE(before);
    REQUIRE(before->binding == first_binding);
    REQUIRE(snapshot->binding == first_binding);
    const auto scope = snapshot->scope;

    // The operator's next action is admitted but not yet handed to the station.
    REQUIRE(*registry.submit_station(module, session, {.correlation = 2U, .operation = station::Operation::scan, .binding = snapshot->binding, .scope = scope}) == station::SubmitStatus::accepted);

    // The station comes back under a new session.
    select_session("7");
    // The revision held from before is not mistaken for the new state.
    const auto after = registry.copy_station_snapshot(module, session, before->revision, *snapshot);
    REQUIRE(after);
    CHECK(after->status == station::SnapshotStatus::current);
    CHECK(after->revision > before->revision);
    CHECK(after->binding != first_binding);
    CHECK(snapshot->binding == after->binding);

    // An action built on the old snapshot is refused at the door: nothing kept.
    const auto old = registry.submit_station(module, session, {.correlation = 3U, .operation = station::Operation::call, .binding = first_binding, .scope = scope, .peer = "W1AW"});
    REQUIRE(old);
    CHECK(*old == station::SubmitStatus::stale);
    // The one admitted earlier never reaches the new session. The provider
    // itself answers it, once, as stale.
    const auto ended = drain_results(registry, module);
    REQUIRE(ended.size() == 1U);
    CHECK(ended.front().correlation == 2U);
    CHECK(ended.front().outcome.phase == station::Phase::rejected);
    CHECK(ended.front().outcome.status == station::Status::stale);
    CHECK(ended.front().origin == station::ResultOrigin::provider);
    CHECK(ended.front().binding == first_binding);

    // The same action, rebuilt from the new snapshot, is taken by the station.
    REQUIRE(*registry.submit_station(module, session,
                                     {.correlation = 4U, .operation = station::Operation::apply_settings, .binding = snapshot->binding, .scope = snapshot->scope, .candidate = candidate.get()}) ==
            station::SubmitStatus::accepted);
    const auto taken = drain_results(registry, module);
    REQUIRE(taken.size() == 2U);
    CHECK(taken.back().outcome.phase == station::Phase::completed);
    CHECK(taken.back().origin == station::ResultOrigin::station);
    CHECK(taken.back().binding == after->binding);

    // Events: one live before, two that happened while away, one live after.
    // What was recovered stays recovered on every read, for every reader.
    for (int reading = 0; reading < 2; ++reading)
    {
        const auto first = registry.read_station_events(module, session, {}, *events);
        REQUIRE(first);
        REQUIRE(first->written == station::max_events_per_read);
        CHECK((*events)[0].meta.sequence == 1U);
        CHECK((*events)[0].delivery == station::EventDelivery::live);
        CHECK((*events)[1].delivery == station::EventDelivery::recovered);
        CHECK((*events)[2].delivery == station::EventDelivery::recovered);
        const auto rest = registry.read_station_events(module, session, first->next_cursor, *events);
        REQUIRE(rest);
        REQUIRE(rest->written == 1U);
        CHECK((*events)[0].meta.sequence == 4U);
        CHECK((*events)[0].delivery == station::EventDelivery::live);
    }
    // An event nobody classified is not reportable.
    CHECK(station::StationEvent{}.delivery == station::EventDelivery::recovered);

    REQUIRE(registry.close(module) == ModuleStatus::ok);
    select_session("");
}

TEST_CASE("A local station is kept until it has stopped; a remote station is released and may continue", "[standalone-terminal][standalone-st01][remote-ale-p1]")
{
    ModuleRegistry registry;
    const auto local = running_station(registry, "local");
    REQUIRE(*registry.submit_station(local, session, {.correlation = 1U, .operation = station::Operation::stop_ale, .binding = first_binding}) == station::SubmitStatus::accepted);

    // The first close begins the checked stop and keeps the whole provider.
    const auto pending = registry.close_station(local, session);
    REQUIRE_FALSE(pending);
    CHECK(pending.error() == ModuleStatus::busy);
    const auto during = registry.station_lifecycle(local, session);
    REQUIRE(during);
    CHECK(during->phase == station::LifecyclePhase::detaching);
    CHECK_FALSE(during->drained);
    // While it detaches, new commands are refused and earlier results stay readable.
    const auto refused = registry.submit_station(local, session, {.correlation = 2U, .operation = station::Operation::stop_ale, .binding = first_binding});
    REQUIRE(refused);
    CHECK(*refused == station::SubmitStatus::unavailable);
    CHECK(drain_results(registry, local).size() == 2U);

    const auto closed = registry.close_station(local, session);
    REQUIRE(closed);
    CHECK(closed->phase == station::LifecyclePhase::detached);
    CHECK(closed->drained);
    CHECK(closed->disposition == station::StationDisposition::stopped);
    CHECK(registry.station_lifecycle(local, session).error() == ModuleStatus::stale);

    // A remote provider gives up control at once and says the station goes on.
    const auto remote = running_station(registry, "remote");
    const auto released = registry.close_station(remote, session);
    REQUIRE(released);
    CHECK(released->phase == station::LifecyclePhase::detached);
    CHECK(released->disposition == station::StationDisposition::continuing);

    // Closing with the wrong kind of close leaves a station in place.
    const auto kept = running_station(registry, "remote");
    CHECK(registry.close_http(kept, session).error() == ModuleStatus::stale);
    REQUIRE(registry.shutdown() == ModuleStatus::ok);
}

// What the host lends a local station, as plain test objects. The radio service
// can run a hook inside every call, which is how a test tries to re-enter the
// registry from inside a station step.
class TestCore final : public StationHostCore
{
public:
    [[nodiscard]] std::uint64_t issue_identity() noexcept override { return ++issued; }
    [[nodiscard]] std::array<std::uint8_t, 16U> installation_id() const noexcept override { return {0x1DU, 0x57U, 0xA7U, 0x10U, 0x4EU}; }
    [[nodiscard]] std::uint64_t issue_boot_identity() noexcept override { return ++boots; }
    [[nodiscard]] std::chrono::steady_clock::time_point monotonic_now() const noexcept override { return std::chrono::steady_clock::time_point{}; }
    std::uint64_t issued{};
    std::uint64_t boots{0xB007U};
};

class TestRadio final : public StationRadioService
{
public:
    [[nodiscard]] StationRadioState state() const noexcept override
    {
        ++calls;
        if (hook)
        {
            hook();
        }
        return {};
    }
    [[nodiscard]] ModuleResult<RadioTicket> submit(const RadioRequest&) noexcept override { return std::unexpected(ModuleStatus::unavailable); }
    [[nodiscard]] ModuleResult<std::optional<RadioCompletion>> poll_operation() noexcept override { return std::optional<RadioCompletion>{}; }
    [[nodiscard]] ModuleStatus cancel_key(RadioTicket) noexcept override { return ModuleStatus::unavailable; }

    mutable std::size_t calls{};
    std::function<void()> hook{};
};

struct HostBundle
{
    TestCore core;
    TestRadio radio;
    LocalStationServices services{.radio = &radio, .core = &core};
};

ModuleStatus create_local(ModuleRegistry& registry, ModuleId module, const LocalStationServices& services, const char* provider = "local-host")
{
    select_station(provider);
    const auto status = registry.create_local_station(module, session, services);
    select_station("");
    return status;
}

TEST_CASE("A local station is created with the host's services, stepped every tick and retired when its stop has finished", "[standalone-terminal][standalone-st01][remote-ale-p2]")
{
    ModuleRegistry registry;
    HostBundle host;
    const auto module = registry.load(fixture_path());
    REQUIRE(module);
    REQUIRE(create_local(registry, *module, host.services) == ModuleStatus::ok);
    REQUIRE(registry.start(*module) == ModuleStatus::ok);

    // The module took the services: each step reads the host's identity and radio.
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    CHECK(host.core.issued == 2U);
    CHECK(host.radio.calls == 2U);
    CHECK(registry.step_station(*module, SessionStamp{2U, 1U}) == ModuleStatus::stale);

    // An admitted command makes the station busy until a step has done its work.
    CHECK(registry.station_idle(*module, session).value_or(false));
    const auto submitted = registry.submit_station(*module, session, {.correlation = 1U, .operation = station::Operation::stop_ale, .binding = first_binding});
    REQUIRE(submitted);
    REQUIRE(*submitted == station::SubmitStatus::accepted);
    CHECK_FALSE(registry.station_idle(*module, session).value_or(true));
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    // The command has run, but its results are unread: the station is still busy.
    CHECK_FALSE(registry.station_idle(*module, session).value_or(true));
    CHECK(drain_results(registry, *module).size() == 2U);
    CHECK(registry.station_idle(*module, session).value_or(false));

    // The close begins the stop and keeps the whole entry. The host keeps
    // stepping while it answers busy; the module finishes on those steps.
    const auto first = registry.close_station(*module, session);
    REQUIRE_FALSE(first);
    CHECK(first.error() == ModuleStatus::busy);
    CHECK_FALSE(registry.station_idle(*module, session).value_or(true));
    const auto still = registry.close_station(*module, session);
    REQUIRE_FALSE(still);
    CHECK(still.error() == ModuleStatus::busy);
    const auto steps_before = host.core.issued;
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    CHECK(host.core.issued == steps_before + 2U);
    const auto closed = registry.close_station(*module, session);
    REQUIRE(closed);
    CHECK(closed->drained);
    CHECK(closed->disposition == station::StationDisposition::stopped);
    CHECK(registry.step_station(*module, session) == ModuleStatus::stale);
    REQUIRE(registry.shutdown() == ModuleStatus::ok);
}

TEST_CASE("The host stops a local station for a stated cause, for as long as the owner step is valid", "[standalone-terminal][standalone-st01][remote-ale-p2]")
{
    ModuleRegistry registry;
    HostBundle host;
    const auto module = registry.load(fixture_path());
    REQUIRE(module);
    REQUIRE(create_local(registry, *module, host.services) == ModuleStatus::ok);
    REQUIRE(registry.start(*module) == ModuleStatus::ok);
    const auto diagnostic = [&]
    {
        station::Snapshot snapshot{};
        REQUIRE(registry.copy_station_snapshot(*module, session, 0U, snapshot));
        return std::string{snapshot.diagnostic.view()};
    };
    CHECK(registry.stop_station(*module, session, StationStopCause::operator_stop) == ModuleStatus::ok);
    CHECK(diagnostic() == "stopped by the operator");
    CHECK(registry.stop_station(*module, session, StationStopCause::host_fault) == ModuleStatus::ok);
    CHECK(diagnostic() == "stopped for a host fault");
    // Another session's station is not this one; a closed one cannot be stopped.
    CHECK(registry.stop_station(*module, SessionStamp{2U, 1U}, StationStopCause::host_fault) == ModuleStatus::stale);
    REQUIRE(registry.close_station(*module, session).error() == ModuleStatus::busy);
    CHECK(registry.stop_station(*module, session, StationStopCause::host_fault) == ModuleStatus::ok);
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    REQUIRE(registry.close_station(*module, session));
    CHECK(registry.stop_station(*module, session, StationStopCause::host_fault) == ModuleStatus::stale);
    REQUIRE(registry.shutdown() == ModuleStatus::ok);
}

TEST_CASE("A local station is refused without the host's core, and an ordinary create cannot start one", "[standalone-terminal][standalone-st01][remote-ale-p2]")
{
    ModuleRegistry registry;
    HostBundle host;
    const auto module = registry.load(fixture_path());
    REQUIRE(module);
    LocalStationServices no_core{.radio = &host.radio};
    CHECK(create_local(registry, *module, no_core) == ModuleStatus::invalid);
    // The module was left as loaded, so a correct create still works.
    CHECK(create(registry, *module, "local-host", ModuleRole::ale_station) == ModuleStatus::failed);
    // A station the host does not drive has no owner step.
    REQUIRE(create_local(registry, *module, host.services, "local") == ModuleStatus::unsupported);
    REQUIRE(registry.close(*module) == ModuleStatus::ok);

    const auto remote = registry.load(fixture_path());
    REQUIRE(remote);
    REQUIRE(create(registry, *remote, "remote", ModuleRole::ale_station) == ModuleStatus::ok);
    REQUIRE(registry.start(*remote) == ModuleStatus::ok);
    // A remote station is not stepped by the host.
    CHECK(registry.step_station(*remote, session) == ModuleStatus::unsupported);
    CHECK(registry.station_idle(*remote, session).error() == ModuleStatus::unsupported);
    REQUIRE(registry.shutdown() == ModuleStatus::ok);
}

TEST_CASE("Nothing re-enters the registry from inside a station step; device forwards stay allowed", "[standalone-terminal][standalone-st01][remote-ale-p2]")
{
    ModuleRegistry registry;
    HostBundle host;
    const auto module = registry.load(fixture_path());
    REQUIRE(module);
    REQUIRE(create_local(registry, *module, host.services) == ModuleStatus::ok);
    REQUIRE(registry.start(*module) == ModuleStatus::ok);
    const auto spare = registry.load(fixture_path());
    REQUIRE(spare);

    struct Attempts
    {
        std::vector<ModuleStatus> refused;
        bool diagnostics_readable{};
    } attempts;
    host.radio.hook = [&]
    {
        const station::StationRequestView request{.correlation = 9U, .operation = station::Operation::stop_ale, .binding = first_binding};
        std::array<station::StationCommandResult, 1U> results{};
        station::Snapshot snapshot{};
        attempts.refused = {
            registry.step_station(*module, session),
            registry.station_info(*module, session).error_or(ModuleStatus::ok),
            registry.submit_station(*module, session, request).error_or(ModuleStatus::ok),
            registry.poll_station_results(*module, session, results).error_or(ModuleStatus::ok),
            registry.copy_station_snapshot(*module, session, 0U, snapshot).error_or(ModuleStatus::ok),
            registry.request_station_detach(*module, session).error_or(ModuleStatus::ok),
            registry.station_idle(*module, session).error_or(ModuleStatus::ok),
            registry.stop_station(*module, session, StationStopCause::host_fault),
            registry.load(fixture_path()).error_or(ModuleStatus::ok),
            create(registry, *spare, "", ModuleRole::lifecycle),
            registry.start(*spare),
            registry.close(*spare),
            registry.close_station(*module, session).error_or(ModuleStatus::ok),
            registry.shutdown(),
        };
        // Ordinary state reads are not station calls and are not refused.
        attempts.diagnostics_readable = registry.diagnostics().native_load_error.size() != 0U;
    };

    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    REQUIRE(attempts.refused.size() == 14U);
    for (const auto status : attempts.refused)
    {
        CHECK(status == ModuleStatus::busy);
    }
    CHECK(attempts.diagnostics_readable);

    // Once the step has returned the same calls work.
    host.radio.hook = nullptr;
    CHECK(registry.station_info(*module, session));
    CHECK(create(registry, *spare, "", ModuleRole::lifecycle) == ModuleStatus::ok);
    CHECK(registry.start(*spare) == ModuleStatus::ok);
    REQUIRE(registry.close(*spare) == ModuleStatus::ok);
    REQUIRE(registry.close_station(*module, session).error() == ModuleStatus::busy);
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    CHECK(registry.step_station(*module, session) == ModuleStatus::ok);
    REQUIRE(registry.shutdown() == ModuleStatus::ok);
}

TEST_CASE("The host's ticks reach a local station whose start failed and one whose stop, drain and Release answer busy", "[standalone-terminal][standalone-st01][remote-ale-p2]")
{
    ModuleRegistry registry;
    HostBundle host;

    // A start that fails leaves a root that must be retired. Its owner step stays
    // reachable, and ordinary commands stay closed.
    const auto failing = registry.load(fixture_path());
    REQUIRE(failing);
    REQUIRE(create_local(registry, *failing, host.services, "local-host-start-fails") == ModuleStatus::ok);
    CHECK(registry.start(*failing) == ModuleStatus::failed);
    const auto before = host.core.issued;
    CHECK(registry.step_station(*failing, session) == ModuleStatus::ok);
    CHECK(host.core.issued == before + 1U);
    const auto closed_command = registry.submit_station(*failing, session, {.correlation = 1U, .operation = station::Operation::stop_ale, .binding = first_binding});
    REQUIRE_FALSE(closed_command);
    CHECK(closed_command.error() == ModuleStatus::unavailable);
    REQUIRE(registry.close(*failing) == ModuleStatus::ok);

    // A root whose stop, drain and Release each need the host's ticks keeps its
    // owner step through every one of those answers.
    const auto slow = registry.load(fixture_path());
    REQUIRE(slow);
    REQUIRE(create_local(registry, *slow, host.services, "local-host-slow") == ModuleStatus::ok);
    REQUIRE(registry.start(*slow) == ModuleStatus::ok);
    REQUIRE(registry.close_station(*slow, session).error() == ModuleStatus::busy);
    CHECK(registry.step_station(*slow, session) == ModuleStatus::ok);
    CHECK(registry.step_station(*slow, session) == ModuleStatus::ok);
    // The detach has finished; the module's stop answers busy, then its drain, then its
    // Release. Each answer is kept and each is cleared by the host's next step.
    for (int answer = 0; answer < 3; ++answer)
    {
        REQUIRE(registry.close_station(*slow, session).error() == ModuleStatus::busy);
        const auto before_step = host.core.issued;
        CHECK(registry.step_station(*slow, session) == ModuleStatus::ok);
        CHECK(host.core.issued == before_step + 1U);
    }
    CHECK(registry.submit_station(*slow, session, {.correlation = 2U, .operation = station::Operation::stop_ale, .binding = first_binding}).error() == ModuleStatus::unavailable);
    const auto final_state = registry.close_station(*slow, session);
    REQUIRE(final_state);
    CHECK(final_state->drained);
    CHECK(registry.step_station(*slow, session) == ModuleStatus::stale);
    REQUIRE(registry.shutdown() == ModuleStatus::ok);
}

} // namespace
} // namespace modem_test
