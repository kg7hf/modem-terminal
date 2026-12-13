/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The local ALE station module, loaded as a real module and reached only through
// ModuleRegistry: the seven station calls and the owner step, with the host's
// Radio, Audio, receive route and settings store replaced by test objects. No
// radio, sound card, file or thread is involved.
#include "framework/module_registry.hpp"
#include "modules/station/ale_local/reception_events.hpp"
#include "shared/station/link_events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;
namespace station = modem_app::station;

constexpr SessionStamp session{1U, 1U};
constexpr std::uint64_t channel_hz = 7'102'000U;

// --- The host's services, as test objects -----------------------------------------

class TestCore final : public StationHostCore
{
public:
    [[nodiscard]] std::uint64_t issue_identity() noexcept override { return ++issued; }
    [[nodiscard]] std::array<std::uint8_t, 16U> installation_id() const noexcept override { return {0x1DU, 0x57U, 0xA7U, 0x10U, 0x4EU}; }
    [[nodiscard]] std::uint64_t issue_boot_identity() noexcept override { return ++boots; }
    [[nodiscard]] std::chrono::steady_clock::time_point monotonic_now() const noexcept override { return time; }
    std::uint64_t issued{100U};
    std::uint64_t boots{0xB007U};
    std::chrono::steady_clock::time_point time{std::chrono::steady_clock::time_point{} + std::chrono::seconds{100}};
};

// A radio that finishes each operation on the next poll and applies its effect.
class TestRadio final : public StationRadioService
{
public:
    [[nodiscard]] StationRadioState state() const noexcept override
    {
        StationRadioState out{};
        out.phase = phase;
        out.confirmed_hz = confirmed;
        out.in_flight = pending.has_value();
        out.split_scan = true;
        return out;
    }
    [[nodiscard]] ModuleResult<RadioTicket> submit(const RadioRequest& request) noexcept override
    {
        if (pending)
        {
            return std::unexpected(ModuleStatus::busy);
        }
        pending = request;
        requests.push_back(request.operation);
        return RadioTicket{++tickets};
    }
    [[nodiscard]] ModuleResult<std::optional<RadioCompletion>> poll_operation() noexcept override
    {
        if (!pending)
        {
            return std::optional<RadioCompletion>{};
        }
        const auto request = *pending;
        pending.reset();
        RadioCompletion done{.ticket = RadioTicket{tickets}, .operation = request.operation, .status = ModuleStatus::ok};
        switch (request.operation)
        {
        case RadioOperation::tune_usb:
            confirmed = request.frequency_hz;
            phase = StationRadioPhase::receive_confirmed;
            done.confirmed = ConfirmedTune{request.frequency_hz};
            break;
        case RadioOperation::key:
            phase = StationRadioPhase::transmit_confirmed;
            break;
        case RadioOperation::unkey:
            if (fail_unkey)
            {
                done.status = ModuleStatus::failed;
            }
            else
            {
                phase = StationRadioPhase::receive_confirmed;
            }
            break;
        default:
            break;
        }
        return std::optional<RadioCompletion>{done};
    }
    [[nodiscard]] ModuleStatus cancel_key(RadioTicket) noexcept override { return ModuleStatus::ok; }

    StationRadioPhase phase{StationRadioPhase::receive_confirmed};
    std::optional<std::uint64_t> confirmed{7'000'000U};
    std::optional<RadioRequest> pending{};
    bool fail_unkey{};
    std::uint64_t tickets{};
    std::vector<RadioOperation> requests;
};

class TestAudio final : public StationAudioService
{
public:
    TestAudio()
    {
        native.playback_stream = 1U;
        native.actual_playback = AudioEndpointSelection{.format = replay_pcm16_format};
        input_state.phase = AudioStreamPhase::running;
        input_state.actual_format = replay_pcm16_format;
        input_state.source = {.session = session, .source = 1U, .epoch = 1U};
    }
    [[nodiscard]] const AudioNativeSnapshot& endpoints() const noexcept override { return native; }
    [[nodiscard]] const AudioInputSnapshot& input() const noexcept override { return input_state; }
    [[nodiscard]] ModuleResult<AudioPlaybackToken> begin_playback(std::uint64_t stream) noexcept override
    {
        began = true;
        return AudioPlaybackToken{session, stream, ++requests};
    }
    [[nodiscard]] ModuleStatus submit_playback(AudioPlaybackToken, std::uint64_t, std::span<const std::byte> bytes) noexcept override
    {
        submitted_bytes += bytes.size();
        return ModuleStatus::ok;
    }
    [[nodiscard]] ModuleStatus finish_playback(AudioPlaybackToken, std::uint64_t) noexcept override
    {
        finished = true;
        return ModuleStatus::ok;
    }
    [[nodiscard]] ModuleResult<AudioPlaybackProgress> playback_progress(AudioPlaybackToken token) const noexcept override
    {
        return AudioPlaybackProgress{.token = token, .phase = complete && finished ? AudioPlaybackPhase::played : AudioPlaybackPhase::accepting};
    }
    [[nodiscard]] ModuleStatus abort_playback(AudioPlaybackToken) noexcept override
    {
        aborted = true;
        return ModuleStatus::ok;
    }

    AudioNativeSnapshot native{};
    AudioInputSnapshot input_state{};
    std::uint64_t requests{};
    bool complete{}; // Once the host has finished the output, it reports everything played.
    bool finished{};
    std::size_t submitted_bytes{};
    bool began{};
    bool aborted{};
};

class TestReceive final : public StationReceiveService
{
public:
    [[nodiscard]] ModuleStatus suspend() noexcept override
    {
        fenced = true;
        return ModuleStatus::ok;
    }
    [[nodiscard]] ModuleStatus admit(const AleStationRxContext&) noexcept override
    {
        if (fail_admit)
        {
            return ModuleStatus::failed;
        }
        fenced = false;
        return ModuleStatus::ok;
    }
    void request_enable(bool enabled) noexcept override
    {
        state.requested = enabled;
        if (delayed)
        {
            // The host has not acted yet: the state is the one before the request.
            state.settled = false;
            state.fault = {};
            state.phase = state.phase == StationReceivePhase::faulted ? StationReceivePhase::stopped : state.phase;
            return;
        }
        state.settled = true;
        if (fail_enable && enabled)
        {
            state.phase = StationReceivePhase::faulted;
            std::ranges::copy(std::string_view{"No audio input"}, state.fault.begin());
            return;
        }
        state.phase = enabled ? StationReceivePhase::receiving : StationReceivePhase::stopped;
        state.fault = {};
    }
    void revoke_request() noexcept override
    {
        if (!state.settled)
        {
            state.requested = state.phase == StationReceivePhase::receiving;
            state.settled = true;
            state.fault = {};
        }
        ++revoked;
    }
    [[nodiscard]] StationReceiveState enable_state() const noexcept override { return state; }
    [[nodiscard]] ModuleStatus poll_protocol(modem_app::AleProtocolObservation&) noexcept override { return ModuleStatus::empty; }
    [[nodiscard]] ModuleStatus poll_observation(modem_app::terminal::AleRxObservation& observation) noexcept override
    {
        if (heard.empty())
        {
            return ModuleStatus::empty;
        }
        observation = heard.front();
        heard.erase(heard.begin());
        return ModuleStatus::ok;
    }
    [[nodiscard]] ModuleResult<AleStationRxActivity> activity() const noexcept override { return std::unexpected(ModuleStatus::unavailable); }
    [[nodiscard]] std::uint64_t source_gaps() const noexcept override { return 0U; }
    [[nodiscard]] bool suspended() const noexcept override { return fenced; }
    [[nodiscard]] bool subscription_live() const noexcept override { return true; }

    bool fenced{};
    bool fail_admit{};
    bool fail_enable{};
    int revoked{};
    bool delayed{}; // The host acts on a request only when the test says so.
    std::vector<modem_app::terminal::AleRxObservation> heard;

    // What the host's worker reports once it has acted on the latest request.
    void host_acts(StationReceivePhase phase, std::string_view fault = {})
    {
        state.settled = true;
        state.phase = phase;
        state.fault = {};
        std::ranges::copy(fault, state.fault.begin());
    }
    StationReceiveState state{.requested = true, .settled = true, .phase = StationReceivePhase::receiving};
};

// A settings store whose jobs finish when the test says so.
class TestStore final : public StationSettingsStore
{
public:
    [[nodiscard]] ModuleStatus request_load() noexcept override
    {
        if (job)
        {
            return ModuleStatus::busy;
        }
        job = StationSettingsJob{.kind = StationSettingsJob::Kind::load, .status = ModuleStatus::ok, .record = saved};
        finished = !hold_load; // A load finishes at once unless the test holds it.
        return ModuleStatus::ok;
    }
    [[nodiscard]] ModuleStatus request_commit(const station::SettingsRecord& record) noexcept override
    {
        if (job)
        {
            return ModuleStatus::busy;
        }
        commits.push_back(record);
        job = StationSettingsJob{.kind = StationSettingsJob::Kind::commit, .status = fail_commits ? ModuleStatus::failed : ModuleStatus::ok, .record = record};
        finished = false;
        return ModuleStatus::ok;
    }
    [[nodiscard]] ModuleResult<std::optional<StationSettingsJob>> poll() noexcept override
    {
        if (!job || !finished)
        {
            return std::optional<StationSettingsJob>{};
        }
        auto done = std::exchange(job, std::nullopt);
        return done;
    }

    std::optional<station::SettingsRecord> saved{};
    std::vector<station::SettingsRecord> commits;
    std::optional<StationSettingsJob> job{};
    bool finished{};
    bool hold_load{};
    bool fail_commits{};
};

struct Host
{
    TestCore core;
    TestRadio radio;
    TestAudio audio;
    TestReceive receive;
    TestStore store;
    LocalStationServices services{.radio = &radio, .audio = &audio, .receive = &receive, .core = &core, .store = &store};
};

std::filesystem::path module_path()
{
    return std::filesystem::path{TERMINAL_ALE_LOCAL_LIBRARY};
}

station::Settings one_channel_record()
{
    station::Settings settings{};
    REQUIRE(settings.profile_id.assign("local"));
    REQUIRE(settings.profile_name.assign("Local station"));
    REQUIRE(settings.own.assign("KG7HF"));
    station::Channel channel{};
    REQUIRE(channel.id.assign("ch1"));
    REQUIRE(channel.name.assign("Fixture"));
    channel.frequency_hz = channel_hz;
    channel.tx_allowed = true;
    REQUIRE(settings.channels.push_back(channel));
    station::Group group{};
    REQUIRE(group.id.assign("scan"));
    REQUIRE(group.name.assign("Station scan"));
    REQUIRE(group.channel_indices.push_back(0U));
    group.dwell_ms = 30'000U;
    group.tx_allowed = true;
    group.sounding_allowed = true;
    REQUIRE(settings.groups.push_back(group));
    settings.selected_group = 0U;
    settings.sounding_seconds = 30U;
    settings.call_scan_seconds = 30U;
    settings.tx_preference = true;
    settings.auto_answer = true;
    return settings;
}

// The host's side of one loaded local station.
class Desk
{
public:
    explicit Desk(Host& host) : mHost{host}
    {
        const auto module = mRegistry.load(module_path());
        REQUIRE(module);
        mModule = *module;
        REQUIRE(mRegistry.create_local_station(mModule, session, host.services) == ModuleStatus::ok);
        REQUIRE(mRegistry.start(mModule) == ModuleStatus::ok);
    }
    ~Desk()
    {
        // Retire the station the way the host does: close and step until it is gone.
        for (int attempt = 0; attempt < 40; ++attempt)
        {
            const auto closed = mRegistry.close_station(mModule, session);
            if (closed || closed.error() != ModuleStatus::busy)
            {
                break;
            }
            pump(1);
        }
    }

    // The clock time one step stands for. A step plays about 21 ms of audio, so a
    // test that plays a whole sounding sets this below that.
    void step_time(std::chrono::milliseconds time) noexcept { mStepTime = time; }

    // Steps the station, advancing the host's clock by one step time each time.
    void pump(int steps)
    {
        for (int step = 0; step < steps; ++step)
        {
            mHost.core.time += mStepTime;
            REQUIRE(mRegistry.step_station(mModule, session) == ModuleStatus::ok);
            mHost.store.finished = mHost.store.finished || mAutoFinish;
        }
    }

    station::Snapshot snapshot()
    {
        station::Snapshot copy{};
        const auto read = mRegistry.copy_station_snapshot(mModule, session, 0U, copy);
        REQUIRE(read);
        REQUIRE(read->status == station::SnapshotStatus::current);
        return copy;
    }

    station::SubmitStatus submit(station::StationRequestView request)
    {
        request.correlation = ++mCorrelation;
        const auto status = mRegistry.submit_station(mModule, session, request);
        REQUIRE(status);
        return *status;
    }

    // A request built from the current snapshot's binding and scope.
    station::StationRequestView request(station::Operation operation)
    {
        const auto current = snapshot();
        station::StationRequestView view{};
        view.operation = operation;
        view.binding = current.binding;
        view.scope = current.scope;
        return view;
    }

    std::vector<station::StationCommandResult> results()
    {
        std::vector<station::StationCommandResult> all;
        auto buffer = std::make_unique<std::array<station::StationCommandResult, 4U>>();
        for (;;)
        {
            const auto count = mRegistry.poll_station_results(mModule, session, *buffer);
            REQUIRE(count);
            all.insert(all.end(), buffer->begin(), buffer->begin() + static_cast<std::ptrdiff_t>(count->written));
            if (!count->more_pending)
            {
                return all;
            }
        }
    }

    std::vector<station::StationEvent> events()
    {
        std::vector<station::StationEvent> all;
        station::EventCursor cursor{};
        std::array<station::StationEvent, station::max_events_per_read> buffer{};
        for (;;)
        {
            const auto batch = mRegistry.read_station_events(mModule, session, cursor, buffer);
            REQUIRE(batch);
            REQUIRE(batch->status == station::EventBatchStatus::ok);
            all.insert(all.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(batch->written));
            cursor = batch->next_cursor;
            if (!batch->more_pending)
            {
                return all;
            }
        }
    }

    // Applies the one-channel record and checks it took.
    void configure()
    {
        auto view = request(station::Operation::apply_settings);
        const auto candidate = one_channel_record();
        view.candidate = &candidate;
        REQUIRE(submit(view) == station::SubmitStatus::accepted);
        pump(1);
        const auto done = results();
        REQUIRE(done.size() == 2U);
        REQUIRE(done.back().outcome.phase == station::Phase::completed);
    }

    // Starts the scan and holds the settled channel.
    void hold_channel()
    {
        auto start = request(station::Operation::scan);
        start.scan_action = station::ScanAction::start;
        REQUIRE(submit(start) == station::SubmitStatus::accepted);
        for (int step = 0; step < 30 && snapshot().scan != station::ScanPhase::scanning; ++step)
        {
            pump(1);
        }
        REQUIRE(snapshot().scan == station::ScanPhase::scanning);
        auto hold = request(station::Operation::scan);
        hold.scan_action = station::ScanAction::hold;
        REQUIRE(submit(hold) == station::SubmitStatus::accepted);
        pump(2);
        REQUIRE(snapshot().scan == station::ScanPhase::manual_hold);
        results();
    }

    ModuleRegistry& registry() { return mRegistry; }
    ModuleId module() const { return mModule; }
    void auto_finish_store(bool on) { mAutoFinish = on; }

private:
    Host& mHost;
    ModuleRegistry mRegistry;
    ModuleId mModule{};
    std::uint64_t mCorrelation{};
    bool mAutoFinish{};
    std::chrono::milliseconds mStepTime{100};
};

const station::ActionState* action(const station::Snapshot& snapshot, station::Operation operation, std::uint8_t variant)
{
    for (const auto& state : snapshot.actions.values())
    {
        if (state.operation == operation && state.variant == variant)
        {
            return &state;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("A local station reports what it is and what it can do before any device is bound", "[remote-ale-p2][local-station]")
{
    Host host;
    host.radio.phase = StationRadioPhase::no_provider;
    host.radio.confirmed.reset();
    Desk desk{host};
    const auto info = desk.registry().station_info(desk.module(), session);
    REQUIRE(info);
    CHECK(info->location == station::StationLocation::local);
    CHECK(info->binding != 0U);
    CHECK(info->limits.max_channels == 32U);
    CHECK(info->connection == station::Readiness::ready);
    // Capabilities are ascending, receive enable is offered and resume is not.
    std::uint16_t previous{};
    for (const auto& capability : info->capabilities.values())
    {
        CHECK(static_cast<std::uint16_t>(capability.operation) > previous);
        previous = static_cast<std::uint16_t>(capability.operation);
        CHECK(capability.operation != station::Operation::resume_after_controller_loss);
    }

    // Settings and Stop ALE are in reach with no device; scanning says why not.
    const auto current = desk.snapshot();
    CHECK(current.binding == info->binding);
    CHECK(current.rx_readiness == station::Readiness::unavailable);
    CHECK(current.tx_readiness == station::Readiness::unavailable);
    REQUIRE(action(current, station::Operation::stop_ale, 0U) != nullptr);
    CHECK(action(current, station::Operation::stop_ale, 0U)->available);
    REQUIRE(action(current, station::Operation::apply_settings, 0U) != nullptr);
    CHECK(action(current, station::Operation::apply_settings, 0U)->available);
    REQUIRE(action(current, station::Operation::scan, 0U) != nullptr);
    CHECK_FALSE(action(current, station::Operation::scan, 0U)->available);
    CHECK(action(current, station::Operation::scan, 0U)->reason != station::Inhibit::none);
    // The actions are listed in ascending (operation, variant) order.
    std::uint32_t last{};
    for (const auto& state : current.actions.values())
    {
        const std::uint32_t key = (static_cast<std::uint32_t>(state.operation) << 8U) | state.variant;
        CHECK(key > last);
        last = key;
        CHECK((state.available == (state.reason == station::Inhibit::none)));
    }
}

TEST_CASE("Settings apply, read back, refuse a stale revision and name the field of an invalid record", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    const auto before = desk.snapshot();

    auto view = desk.request(station::Operation::apply_settings);
    const auto candidate = one_channel_record();
    view.candidate = &candidate;
    REQUIRE(desk.submit(view) == station::SubmitStatus::accepted);
    desk.pump(1);
    auto done = desk.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[0].outcome.phase == station::Phase::accepted);
    CHECK(done[1].outcome.phase == station::Phase::completed);
    REQUIRE(done[1].settings.has_value());
    CHECK(done[1].settings->revision == 1U);

    // The snapshot moved to a new provider revision and shows the new config revision.
    const auto after = desk.snapshot();
    CHECK(after.revision > before.revision);
    CHECK(after.scope.config_revision == 1U);

    // Read back through the role: active has the record, saved has nothing yet.
    auto read = desk.request(station::Operation::read_settings);
    REQUIRE(desk.submit(read) == station::SubmitStatus::accepted);
    read.settings_selector = station::SettingsSelector::saved;
    REQUIRE(desk.submit(read) == station::SubmitStatus::accepted);
    desk.pump(1);
    done = desk.results();
    REQUIRE(done.size() == 2U);
    CHECK(done[0].outcome.phase == station::Phase::completed);
    CHECK(done[0].settings->settings == candidate);
    CHECK(done[1].outcome.phase == station::Phase::rejected);
    CHECK(done[1].outcome.status == station::Status::unavailable);

    // An apply built against the old config revision is refused as stale.
    REQUIRE(desk.submit(view) == station::SubmitStatus::accepted);
    desk.pump(1);
    done = desk.results();
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::rejected);
    CHECK(done.back().outcome.status == station::Status::stale);

    // An invalid record is refused with the wire field of its fault.
    auto invalid = one_channel_record();
    invalid.channels.values()[0].frequency_hz = 1U;
    auto check = desk.request(station::Operation::validate_settings);
    check.candidate = &invalid;
    REQUIRE(desk.submit(check) == station::SubmitStatus::accepted);
    desk.pump(1);
    done = desk.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].outcome.phase == station::Phase::rejected);
    CHECK(done[0].outcome.status == station::Status::invalid);
    REQUIRE(done[0].outcome.errors.size() == 1U);
    CHECK(done[0].outcome.errors.values()[0].field == 8U);
}

TEST_CASE("A durable change waits for the store, later changes wait behind it and Stop ALE does not", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();

    auto durable = desk.request(station::Operation::apply_settings);
    auto changed = one_channel_record();
    REQUIRE(changed.profile_name.assign("Saved name"));
    durable.candidate = &changed;
    durable.apply_mode = station::ApplyMode::durable;
    REQUIRE(desk.submit(durable) == station::SubmitStatus::accepted);
    auto follower = desk.request(station::Operation::set_transmit_enabled);
    follower.enabled = true;
    REQUIRE(desk.submit(follower) == station::SubmitStatus::accepted);
    auto stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);

    desk.pump(1);
    // The save was handed to the store and is not finished: the durable change has
    // only its accepted result; Stop ALE went past it; the other change waits.
    auto done = desk.results();
    std::size_t terminal_stop{};
    std::size_t terminal_other{};
    for (const auto& result : done)
    {
        if (result.operation == station::Operation::stop_ale && result.outcome.phase == station::Phase::completed)
        {
            ++terminal_stop;
        }
        else if (station::is_terminal(result.outcome.phase))
        {
            ++terminal_other;
        }
    }
    CHECK(terminal_stop == 1U);
    CHECK(terminal_other == 0U);
    CHECK(host.store.commits.size() == 1U);
    CHECK(host.store.commits[0].revision == 2U);
    CHECK(desk.snapshot().persistence == station::PersistencePhase::saving);
    CHECK_FALSE(desk.snapshot().scope.config_revision == 2U);

    // When the save finishes the change is active and saved, and the waiting
    // change runs. It was prepared against the earlier revision of the settings,
    // so it is refused as stale instead of being blessed after the change.
    host.store.finished = true;
    desk.pump(2);
    done = desk.results();
    std::size_t completed{};
    std::size_t stale_enables{};
    for (const auto& result : done)
    {
        completed += result.outcome.phase == station::Phase::completed ? 1U : 0U;
        stale_enables += result.operation == station::Operation::set_transmit_enabled && result.outcome.phase == station::Phase::rejected && result.outcome.status == station::Status::stale ? 1U : 0U;
    }
    CHECK(completed == 1U);
    CHECK(stale_enables == 1U);
    const auto current = desk.snapshot();
    CHECK(current.scope.config_revision >= 2U);
    CHECK(current.saved_revision == 2U);
    CHECK(current.persistence == station::PersistencePhase::clean);
}

TEST_CASE("A failed save leaves the active and saved settings as they were", "[remote-ale-p2][local-station]")
{
    Host host;
    host.store.fail_commits = true;
    Desk desk{host};
    desk.configure();
    desk.auto_finish_store(true);
    const auto before = desk.snapshot();

    auto durable = desk.request(station::Operation::apply_settings);
    auto changed = one_channel_record();
    REQUIRE(changed.profile_name.assign("Not saved"));
    durable.candidate = &changed;
    durable.apply_mode = station::ApplyMode::durable;
    REQUIRE(desk.submit(durable) == station::SubmitStatus::accepted);
    desk.pump(3);
    const auto done = desk.results();
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::failed);
    CHECK(done.back().outcome.status == station::Status::persistence_failure);
    const auto after = desk.snapshot();
    CHECK(after.scope.config_revision == before.scope.config_revision);
    CHECK(after.saved_revision == before.saved_revision);
    CHECK(after.persistence == station::PersistencePhase::failed);
}

TEST_CASE("A saved record is loaded and made active when the station starts", "[remote-ale-p2][local-station]")
{
    Host host;
    host.store.saved = station::SettingsRecord{.revision = 7U, .settings = one_channel_record()};
    Desk desk{host};
    desk.pump(2);
    const auto current = desk.snapshot();
    CHECK(current.scope.config_revision == 1U);
    CHECK(current.saved_revision == 1U);
    auto read = desk.request(station::Operation::read_settings);
    REQUIRE(desk.submit(read) == station::SubmitStatus::accepted);
    desk.pump(1);
    const auto done = desk.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].settings->settings == one_channel_record());
}

TEST_CASE("A command from another binding or context is refused, and what the station does not offer is unsupported", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();

    auto wrong_binding = desk.request(station::Operation::stop_ale);
    wrong_binding.binding += 1U;
    CHECK(desk.submit(wrong_binding) == station::SubmitStatus::stale);

    auto resume = desk.request(station::Operation::resume_after_controller_loss);
    CHECK(desk.submit(resume) == station::SubmitStatus::unsupported);

    auto old_context = desk.request(station::Operation::scan);
    old_context.scan_action = station::ScanAction::start;
    old_context.scope.station_epoch += 1U;
    REQUIRE(desk.submit(old_context) == station::SubmitStatus::accepted);
    desk.pump(1);
    const auto done = desk.results();
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::rejected);
    CHECK(done.back().outcome.status == station::Status::stale);
}

TEST_CASE("The station scans, holds, calls and stops through the host's devices and publishes what happened", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();

    const auto held = desk.snapshot();
    REQUIRE(held.channel_index.has_value());
    CHECK(held.confirmed_hz == channel_hz);
    REQUIRE(action(held, station::Operation::call, 0U) != nullptr);
    CHECK(action(held, station::Operation::call, 0U)->available);
    CHECK(held.tx_effective);
    CHECK(held.inhibit == station::Inhibit::none);

    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    call.directed_lqa = true;
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    desk.pump(2);
    auto done = desk.results();
    // A call is completed when its link is up, so it has only its accepted result.
    REQUIRE(done.size() == 1U);
    CHECK(done[0].outcome.phase == station::Phase::accepted);
    // The call was rendered, taken by the Audio output and keyed on the radio.
    CHECK(host.audio.began);
    CHECK(host.radio.phase == StationRadioPhase::transmit_confirmed);
    CHECK(desk.snapshot().link == station::LinkPhase::calling);

    auto stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);
    desk.pump(3);
    done = desk.results();
    // The stop retired the exchange: the call ends cancelled, not failed, and Stop ALE completes.
    std::size_t cancelled_calls{};
    std::size_t completed_stops{};
    for (const auto& result : done)
    {
        cancelled_calls += result.operation == station::Operation::call && result.outcome.phase == station::Phase::cancelled && result.outcome.status == station::Status::cancelled ? 1U : 0U;
        completed_stops += result.operation == station::Operation::stop_ale && result.outcome.phase == station::Phase::completed ? 1U : 0U;
    }
    CHECK(cancelled_calls == 1U);
    CHECK(completed_stops == 1U);
    CHECK(host.audio.aborted);
    CHECK(host.radio.phase == StationRadioPhase::receive_confirmed);
    const auto after = desk.snapshot();
    CHECK(after.scan == station::ScanPhase::stopped);
    CHECK(after.link == station::LinkPhase::idle);

    // The exchange was published as a link transition with the facts of its moment, and
    // reads back as the outcome the history records.
    std::optional<station::LinkTransition> ended;
    for (const auto& event : desk.events())
    {
        CHECK(event.delivery == station::EventDelivery::live);
        if (const auto* transition = std::get_if<station::LinkTransition>(&event.body); transition != nullptr && transition->terminal)
        {
            ended = *transition;
        }
    }
    REQUIRE(ended.has_value());
    CHECK(ended->origin == station::LinkOrigin::local);
    CHECK(ended->own.view() == "KG7HF");
    CHECK(ended->peer.view() == "K1ABC");
    CHECK(ended->confirmed_hz == channel_hz);
    CHECK(ended->lqa_requested);
    CHECK(ended->cause == station::LinkCause::operator_stop);
    CHECK(station::outcome_of(*ended) == station::ExchangeOutcome::cancelled);
}

TEST_CASE("A detach stops a keyed call with checked cleanup on the host's steps", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();
    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    desk.pump(2);
    REQUIRE(host.radio.phase == StationRadioPhase::transmit_confirmed);
    desk.results();

    // The close begins the stop and keeps the station until it has finished.
    const auto first = desk.registry().close_station(desk.module(), session);
    REQUIRE_FALSE(first);
    CHECK(first.error() == ModuleStatus::busy);
    const auto during = desk.registry().station_lifecycle(desk.module(), session);
    REQUIRE(during);
    CHECK_FALSE(during->drained);
    // New commands are refused while it detaches.
    const auto refused = desk.registry().submit_station(desk.module(), session, {.correlation = 99U, .operation = station::Operation::stop_ale, .binding = desk.snapshot().binding});
    REQUIRE(refused);
    CHECK(*refused == station::SubmitStatus::unavailable);

    std::optional<station::ProviderLifecycle> final_state;
    for (int attempt = 0; attempt < 40 && !final_state; ++attempt)
    {
        desk.pump(1);
        const auto closed = desk.registry().close_station(desk.module(), session);
        if (closed)
        {
            final_state = *closed;
        }
        else
        {
            REQUIRE(closed.error() == ModuleStatus::busy);
        }
    }
    REQUIRE(final_state.has_value());
    CHECK(final_state->drained);
    CHECK(final_state->disposition == station::StationDisposition::stopped);
    CHECK(host.audio.aborted);
    CHECK(host.radio.phase == StationRadioPhase::receive_confirmed);
}

// The engine's ending for each outcome the history records.
station::ExchangeEnd end_of(station::ExchangeOutcome outcome)
{
    using station::ExchangeEnd;
    using station::ExchangeOutcome;
    switch (outcome)
    {
    case ExchangeOutcome::no_response:
        return ExchangeEnd::response_timeout;
    case ExchangeOutcome::cancelled:
        return ExchangeEnd::operator_stop;
    case ExchangeOutcome::failed:
        return ExchangeEnd::hard_failure;
    case ExchangeOutcome::unlinked:
        return ExchangeEnd::unlinked;
    default:
        return ExchangeEnd::none;
    }
}

TEST_CASE("An exchange fact becomes a link transition and reads back as the outcome it recorded", "[remote-ale-p2][local-station]")
{
    using station::ExchangeOutcome;
    // Every outcome the history records survives the trip through the wire event.
    for (const auto outcome : {ExchangeOutcome::request_sent, ExchangeOutcome::linked, ExchangeOutcome::no_response, ExchangeOutcome::cancelled, ExchangeOutcome::failed, ExchangeOutcome::unlinked})
    {
        station::ExchangeNotice notice{};
        notice.exchange_id = 5U;
        notice.outcome = outcome;
        notice.end = end_of(outcome);
        const bool ended = notice.end != station::ExchangeEnd::none;
        notice.old_phase = outcome == ExchangeOutcome::request_sent ? station::LinkPhase::calling : station::LinkPhase::waiting_ack;
        notice.new_phase = ended ? station::LinkPhase::idle : (outcome == ExchangeOutcome::request_sent ? station::LinkPhase::waiting_response : station::LinkPhase::linked);
        notice.local_origin = true;
        REQUIRE(notice.own.assign("KG7HF"));
        REQUIRE(notice.peer.assign("K1ABC"));
        REQUIRE(notice.detail.assign("any sentence at all"));
        const auto transition = station::link_transition_for(notice, 9U);
        REQUIRE(transition.has_value());
        // The phases are the engine's, the cause is typed, and the sentence is not read.
        CHECK(transition->old_phase == notice.old_phase);
        CHECK(transition->new_phase == notice.new_phase);
        CHECK(transition->diagnostic == notice.detail);
        CHECK(station::outcome_of(*transition) == outcome);
    }
    // The failures that reached the peer and those that did not stay apart.
    station::ExchangeNotice ack{};
    ack.outcome = ExchangeOutcome::failed;
    ack.end = station::ExchangeEnd::acknowledgment_timeout;
    REQUIRE(ack.detail.assign("unrelated text"));
    CHECK(station::link_transition_for(ack, 1U)->cause == station::LinkCause::protocol_timeout);
    CHECK(station::link_transition_for(ack, 1U)->status == station::Status::station_failure);
    // A peer name that does not fit an address is left out, never cut.
    station::ExchangeNotice long_peer{};
    long_peer.outcome = ExchangeOutcome::request_sent;
    REQUIRE(long_peer.peer.assign("ABCDEFGHIJKLMNOP"));
    CHECK(station::link_transition_for(long_peer, 1U)->peer.empty());
    // A peer report is not a transition; it is published as its own event.
    station::ExchangeNotice report{};
    report.outcome = ExchangeOutcome::peer_report_received;
    CHECK_FALSE(station::link_transition_for(report, 1U).has_value());
    // A remote move that proves no outcome records none.
    station::LinkTransition intermediate{};
    intermediate.old_phase = station::LinkPhase::idle;
    intermediate.new_phase = station::LinkPhase::responding;
    CHECK_FALSE(station::outcome_of(intermediate).has_value());
    intermediate.new_phase = station::LinkPhase::retiring;
    CHECK_FALSE(station::outcome_of(intermediate).has_value());
}

// Reads the active or the saved record back through the role.
station::SettingsRecord read_record(Desk& desk, station::SettingsSelector selector)
{
    auto view = desk.request(station::Operation::read_settings);
    view.settings_selector = selector;
    REQUIRE(desk.submit(view) == station::SubmitStatus::accepted);
    desk.pump(1);
    for (const auto& result : desk.results())
    {
        if (result.operation == station::Operation::read_settings)
        {
            REQUIRE(result.outcome.phase == station::Phase::completed);
            REQUIRE(result.settings.has_value());
            return *result.settings;
        }
    }
    FAIL("The read of the settings gave no result.");
    return {};
}

std::size_t count_phase(const std::vector<station::StationCommandResult>& results, station::Operation operation, station::Phase phase)
{
    return static_cast<std::size_t>(std::ranges::count_if(results, [&](const station::StationCommandResult& result) { return result.operation == operation && result.outcome.phase == phase; }));
}

TEST_CASE("A Disable TX made while a durable change is saving stays in force and is saved after it", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();

    auto durable = desk.request(station::Operation::apply_settings);
    auto changed = one_channel_record();
    REQUIRE(changed.profile_name.assign("Saved name"));
    changed.tx_preference = true;
    durable.candidate = &changed;
    durable.apply_mode = station::ApplyMode::durable;
    REQUIRE(desk.submit(durable) == station::SubmitStatus::accepted);
    desk.pump(1);
    REQUIRE(host.store.commits.size() == 1U);
    CHECK(host.store.commits[0].settings.tx_preference);

    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(1);
    // The disable took effect at once, while the older change is still being saved.
    CHECK_FALSE(desk.snapshot().tx_preference);
    desk.results();

    // The older change finishes. It is saved as committed and activated with TX off.
    host.store.finished = true;
    desk.pump(1);
    CHECK_FALSE(desk.snapshot().tx_preference);
    CHECK_FALSE(read_record(desk, station::SettingsSelector::active).settings.tx_preference);
    // The disable is saved after it, as a record of its own with TX off.
    REQUIRE(host.store.commits.size() == 2U);
    CHECK_FALSE(host.store.commits[1].settings.tx_preference);
    host.store.finished = true;
    desk.pump(1);
    const auto done = desk.results();
    CHECK(count_phase(done, station::Operation::set_transmit_enabled, station::Phase::completed) == 1U);
    const auto saved = read_record(desk, station::SettingsSelector::saved);
    CHECK_FALSE(saved.settings.tx_preference);
    CHECK(saved.settings.profile_name.view() == "Saved name");
    CHECK(desk.snapshot().persistence == station::PersistencePhase::clean);
}

TEST_CASE("A save pending when TX is disabled saves the record it was given, then the newer one", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();

    auto save = desk.request(station::Operation::save_settings);
    REQUIRE(desk.submit(save) == station::SubmitStatus::accepted);
    desk.pump(1);
    REQUIRE(host.store.commits.size() == 1U);
    const auto given_revision = host.store.commits[0].revision;
    CHECK(host.store.commits[0].settings.tx_preference);

    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(1);
    CHECK_FALSE(desk.snapshot().tx_preference);

    // The save finishes: what is saved is the record that was committed, with TX
    // on, and the active record is newer. The saved readback says so.
    host.store.finished = true;
    desk.pump(1);
    const auto saved = read_record(desk, station::SettingsSelector::saved);
    CHECK(saved.revision == given_revision);
    CHECK(saved.settings.tx_preference);
    const auto active = read_record(desk, station::SettingsSelector::active);
    CHECK_FALSE(active.settings.tx_preference);
    CHECK(active.revision > saved.revision);
    CHECK(desk.snapshot().saved_revision == given_revision);

    // A job of its own saves the newer record; then saved and active agree.
    REQUIRE(host.store.commits.size() == 2U);
    CHECK_FALSE(host.store.commits[1].settings.tx_preference);
    host.store.finished = true;
    desk.pump(1);
    const auto after = read_record(desk, station::SettingsSelector::saved);
    CHECK_FALSE(after.settings.tx_preference);
    CHECK(after.revision == read_record(desk, station::SettingsSelector::active).revision);
}

TEST_CASE("A failed save of the TX preference leaves the disable in force and says so", "[remote-ale-p2][local-station]")
{
    Host host;
    host.store.fail_commits = true;
    Desk desk{host};
    desk.configure();
    desk.auto_finish_store(true);
    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(3);
    const auto done = desk.results();
    CHECK(count_phase(done, station::Operation::set_transmit_enabled, station::Phase::failed) == 1U);
    CHECK_FALSE(desk.snapshot().tx_preference);
    CHECK(desk.snapshot().persistence == station::PersistencePhase::failed);
}

TEST_CASE("An enable built before a change of the settings is refused as stale", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.auto_finish_store(true);
    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(3);
    desk.results();

    // Prepared now, against this revision of the active settings.
    auto enable = desk.request(station::Operation::set_transmit_enabled);
    enable.enabled = true;
    // Another change lands first.
    auto apply = desk.request(station::Operation::apply_settings);
    auto changed = one_channel_record();
    REQUIRE(changed.profile_name.assign("Another change"));
    changed.tx_preference = false;
    apply.candidate = &changed;
    REQUIRE(desk.submit(apply) == station::SubmitStatus::accepted);
    desk.pump(3);
    desk.results();

    REQUIRE(desk.submit(enable) == station::SubmitStatus::accepted);
    desk.pump(3);
    const auto done = desk.results();
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::rejected);
    CHECK(done.back().outcome.status == station::Status::stale);
    CHECK_FALSE(desk.snapshot().tx_preference);
    // The result tells the revision the station is at now, not the one before this step.
    CHECK(done.back().outcome.scope.config_revision == desk.snapshot().scope.config_revision);
}

TEST_CASE("A settings change waits for the saved record to load and never overwrites it", "[remote-ale-p2][local-station]")
{
    Host host;
    host.store.saved = station::SettingsRecord{.revision = 5U, .settings = one_channel_record()};
    host.store.hold_load = true;
    Desk desk{host};

    auto apply = desk.request(station::Operation::apply_settings);
    auto other = one_channel_record();
    REQUIRE(other.profile_name.assign("Early change"));
    apply.candidate = &other;
    REQUIRE(desk.submit(apply) == station::SubmitStatus::accepted);
    desk.pump(3);
    // The change is queued behind the load: no result yet, and nothing is active.
    CHECK(desk.results().empty());
    CHECK(desk.snapshot().scope.config_revision == 0U);

    // The load finishes and is activated first; the change, built against the
    // earlier revision, is then refused as stale instead of replacing it.
    host.store.finished = true;
    desk.pump(2);
    const auto done = desk.results();
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.status == station::Status::stale);
    const auto active = read_record(desk, station::SettingsSelector::active);
    CHECK(active.settings.profile_name.view() == "Local station");
}

TEST_CASE("A call is completed when its link is up, and fails when the exchange ends without one", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();
    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    desk.pump(2);
    auto done = desk.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].outcome.phase == station::Phase::accepted);

    // No peer answers and the output never finishes: past the playback and link
    // deadlines the exchange has ended with no link, which fails the call.
    host.core.time += std::chrono::seconds{120};
    desk.pump(3);
    done = desk.results();
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().operation == station::Operation::call);
    CHECK(done.back().outcome.phase == station::Phase::failed);
    CHECK(done.back().outcome.status == station::Status::station_failure);
    CHECK(desk.snapshot().link == station::LinkPhase::idle);
}

TEST_CASE("A Call on a stopped station takes the radio's frequency, is completed as any call is, and leaves the station stopped", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    // The scan was never started, and the radio is on a frequency the plan does not name.
    const auto stopped = desk.snapshot();
    REQUIRE(stopped.scan == station::ScanPhase::stopped);
    REQUIRE(host.radio.confirmed == 7'000'000U);
    REQUIRE(action(stopped, station::Operation::call, 0U) != nullptr);
    CHECK(action(stopped, station::Operation::call, 0U)->available);
    CHECK(action(stopped, station::Operation::call, 1U)->available);

    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    for (int step = 0; step < 60 && host.radio.phase != StationRadioPhase::transmit_confirmed; ++step)
    {
        desk.pump(1);
    }
    // Keyed on the frequency the radio was on, held for the call.
    REQUIRE(host.radio.phase == StationRadioPhase::transmit_confirmed);
    CHECK(host.radio.confirmed == 7'000'000U);
    const auto calling = desk.snapshot();
    CHECK(calling.scan == station::ScanPhase::manual_hold);
    CHECK(calling.confirmed_hz == 7'000'000U);
    CHECK_FALSE(calling.channel_index.has_value());
    auto done = desk.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].operation == station::Operation::call);
    CHECK(done[0].outcome.phase == station::Phase::accepted);

    // No peer answers: the exchange ends with no link, which fails the call as it
    // does from a held channel, and the station is stopped again by itself.
    host.core.time += std::chrono::seconds{120};
    // The scan reads stopped while the radio is still being given back; the stop
    // is over when the link no longer reads retiring.
    const auto stop_over = [&desk]
    {
        const auto now = desk.snapshot();
        return now.scan == station::ScanPhase::stopped && now.link != station::LinkPhase::retiring;
    };
    for (int step = 0; step < 60 && !stop_over(); ++step)
    {
        desk.pump(1);
    }
    done = desk.results();
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().operation == station::Operation::call);
    CHECK(done.back().outcome.phase == station::Phase::failed);
    const auto after = desk.snapshot();
    CHECK(after.scan == station::ScanPhase::stopped);
    CHECK(after.link == station::LinkPhase::idle);
    CHECK(host.radio.phase == StationRadioPhase::receive_confirmed);
}

TEST_CASE("A sounding is completed when it has played and the radio is unkeyed", "[remote-ale-p2][local-station]")
{
    Host host;
    host.audio.complete = true;
    Desk desk{host};
    desk.step_time(std::chrono::milliseconds{10});
    {
        auto view = desk.request(station::Operation::apply_settings);
        auto candidate = one_channel_record();
        candidate.sounding_seconds = 5U;
        view.candidate = &candidate;
        REQUIRE(desk.submit(view) == station::SubmitStatus::accepted);
        desk.pump(1);
        desk.results();
    }
    desk.hold_channel();
    auto sound = desk.request(station::Operation::sound);
    sound.sound_kind = station::SoundKind::tis;
    REQUIRE(desk.submit(sound) == station::SubmitStatus::accepted);
    desk.pump(1);
    auto done = desk.results();
    // Started and keyed, not yet played: only the accepted result so far.
    REQUIRE(done.size() == 1U);
    CHECK(host.radio.phase == StationRadioPhase::transmit_confirmed);

    bool completed = false;
    auto last = station::Phase::accepted;
    std::string why;
    for (int step = 0; step < 800 && !completed; ++step)
    {
        desk.pump(1);
        for (const auto& result : desk.results())
        {
            if (result.operation == station::Operation::sound)
            {
                last = result.outcome.phase;
                why = std::string{result.outcome.diagnostic.view()};
            }
            completed = completed || (result.operation == station::Operation::sound && result.outcome.phase == station::Phase::completed);
        }
    }
    INFO("the sounding ended " << static_cast<int>(last) << ": " << why << " after " << host.audio.submitted_bytes << " bytes, detail: " << std::string{desk.snapshot().diagnostic.view()});
    CHECK(completed);
    CHECK(host.radio.phase == StationRadioPhase::receive_confirmed);
    CHECK(host.audio.submitted_bytes > 0U);
}

TEST_CASE("A cleanup that fails during a detach is kept, and a retry after recovery issues the stop again", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();
    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    desk.pump(2);
    REQUIRE(host.radio.phase == StationRadioPhase::transmit_confirmed);
    desk.results();

    // The radio cannot be unkeyed: the stop fails and the failure is kept.
    host.radio.fail_unkey = true;
    REQUIRE(desk.registry().close_station(desk.module(), session).error() == ModuleStatus::busy);
    desk.pump(6);
    const auto stuck = desk.registry().station_lifecycle(desk.module(), session);
    REQUIRE(stuck);
    CHECK_FALSE(stuck->drained);
    CHECK(stuck->phase == station::LifecyclePhase::detaching);
    CHECK_FALSE(stuck->diagnostic.empty());
    // Nothing retries it by itself, and it is not reported as stopped.
    const auto requests_before = host.radio.requests.size();
    desk.pump(6);
    CHECK(host.radio.requests.size() == requests_before);
    CHECK_FALSE(desk.registry().close_station(desk.module(), session).has_value());

    // The radio recovers. The explicit retry (the close above already asked) issues the stop again.
    host.radio.fail_unkey = false;
    REQUIRE(desk.registry().close_station(desk.module(), session).error() == ModuleStatus::busy);
    std::optional<station::ProviderLifecycle> final_state;
    for (int attempt = 0; attempt < 40 && !final_state; ++attempt)
    {
        desk.pump(1);
        const auto closed = desk.registry().close_station(desk.module(), session);
        if (closed)
        {
            final_state = *closed;
        }
    }
    REQUIRE(final_state.has_value());
    CHECK(final_state->drained);
    CHECK(host.radio.phase == StationRadioPhase::receive_confirmed);
}

// The results of one operation, in the order they were published.
std::vector<station::StationCommandResult> only(const std::vector<station::StationCommandResult>& all, station::Operation operation)
{
    std::vector<station::StationCommandResult> out;
    std::ranges::copy_if(all, std::back_inserter(out), [operation](const auto& result) { return result.operation == operation; });
    return out;
}

TEST_CASE("A Disable TX made while the saved record loads is kept when the record is activated and is saved", "[remote-ale-p2][local-station]")
{
    Host host;
    host.store.saved = station::SettingsRecord{.revision = 7U, .settings = one_channel_record()};
    host.store.hold_load = true;
    Desk desk{host};
    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(2);
    // The disable is in force and is not complete: nothing is saved yet.
    auto done = desk.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].outcome.phase == station::Phase::accepted);

    // The load finishes. The record is activated with TX off, and the off is saved.
    host.store.finished = true;
    desk.pump(1);
    CHECK_FALSE(desk.snapshot().tx_preference);
    REQUIRE(host.store.commits.size() == 1U);
    CHECK_FALSE(host.store.commits[0].settings.tx_preference);
    host.store.finished = true;
    desk.pump(1);
    done = desk.results();
    REQUIRE(done.size() == 1U);
    CHECK(done[0].outcome.phase == station::Phase::completed);
    CHECK_FALSE(desk.snapshot().tx_preference);
    CHECK(desk.snapshot().persistence == station::PersistencePhase::clean);
}

TEST_CASE("A Disable TX is completed only when its transmit cleanup is, and a failed cleanup is reported", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();
    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    desk.pump(2);
    REQUIRE(host.radio.phase == StationRadioPhase::transmit_confirmed);
    desk.results();
    desk.auto_finish_store(true);

    // The radio cannot be unkeyed: the preference is saved, the cleanup fails.
    host.radio.fail_unkey = true;
    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(8);
    auto disables = only(desk.results(), station::Operation::set_transmit_enabled);
    REQUIRE_FALSE(disables.empty());
    CHECK(disables.back().outcome.phase == station::Phase::failed);
    CHECK(disables.back().outcome.status == station::Status::station_failure);
    CHECK_FALSE(desk.snapshot().tx_preference);
    CHECK(desk.snapshot().cleanup == station::CleanupPhase::pending);

    // The radio recovers and the disable is asked again: the cleanup is retried and the command completes.
    host.radio.fail_unkey = false;
    off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(8);
    disables = only(desk.results(), station::Operation::set_transmit_enabled);
    REQUIRE_FALSE(disables.empty());
    CHECK(disables.back().outcome.phase == station::Phase::completed);
    CHECK(desk.snapshot().cleanup == station::CleanupPhase::none);
    CHECK(host.radio.phase == StationRadioPhase::receive_confirmed);
}

TEST_CASE("An Enable TX takes effect after its save succeeds and never after a failed save", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.auto_finish_store(true);
    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(4);
    desk.results();
    REQUIRE_FALSE(desk.snapshot().tx_preference);

    host.store.fail_commits = true;
    auto on = desk.request(station::Operation::set_transmit_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(4);
    auto done = only(desk.results(), station::Operation::set_transmit_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::failed);
    CHECK(done.back().outcome.status == station::Status::persistence_failure);
    CHECK_FALSE(desk.snapshot().tx_preference); // The failed save did not newly enable TX.

    host.store.fail_commits = false;
    on = desk.request(station::Operation::set_transmit_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(4);
    done = only(desk.results(), station::Operation::set_transmit_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::completed);
    CHECK(desk.snapshot().tx_preference);
    CHECK(host.store.commits.back().settings.tx_preference);
}

TEST_CASE("A Stop ALE whose cleanup fails after it was accepted ends as a failure", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();
    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    desk.pump(2);
    REQUIRE(host.radio.phase == StationRadioPhase::transmit_confirmed);
    desk.results();

    host.radio.fail_unkey = true;
    auto stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);
    desk.pump(8);
    const auto stops = only(desk.results(), station::Operation::stop_ale);
    REQUIRE_FALSE(stops.empty());
    CHECK(stops.back().outcome.phase == station::Phase::failed);
    CHECK(stops.back().outcome.status == station::Status::station_failure);
}

TEST_CASE("A sounding cut short by a Disable TX is cancelled, not completed", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();
    desk.auto_finish_store(true);
    auto sound = desk.request(station::Operation::sound);
    sound.sound_kind = station::SoundKind::tis;
    REQUIRE(desk.submit(sound) == station::SubmitStatus::accepted);
    desk.pump(1);
    REQUIRE(host.radio.phase == StationRadioPhase::transmit_confirmed);
    desk.results();

    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(8);
    const auto done = desk.results();
    const auto sounds = only(done, station::Operation::sound);
    REQUIRE_FALSE(sounds.empty());
    CHECK(sounds.back().outcome.phase == station::Phase::cancelled);
    CHECK(sounds.back().outcome.status == station::Status::cancelled);
}

TEST_CASE("A station has the host's installation identity, and each new station instance has a fresh boot identity", "[remote-ale-p2][local-station]")
{
    Host host;
    station::ProviderInfo first;
    {
        Desk desk{host};
        const auto info = desk.registry().station_info(desk.module(), session);
        REQUIRE(info);
        first = *info;
        CHECK(first.device_id.size() == 16U);
    }
    Desk again{host};
    const auto info = again.registry().station_info(again.module(), session);
    REQUIRE(info);
    CHECK(info->device_id == first.device_id);
    CHECK(info->boot_id != first.boot_id);
    // The events of a new instance start again, under the new boot.
    again.pump(1);
    station::EventCursor cursor{};
    std::array<station::StationEvent, station::max_events_per_read> buffer{};
    const auto read = again.registry().read_station_events(again.module(), session, cursor, buffer);
    REQUIRE(read);
    CHECK(read->next_cursor.boot == info->boot_id);
}

TEST_CASE("A link ended by this station's unlink and one ended by the peer carry different causes and record the same outcome", "[remote-ale-p2][local-station]")
{
    using station::ExchangeEnd;
    using station::ExchangeOutcome;
    const auto transition_of = [](ExchangeEnd end, station::LinkPhase from)
    {
        station::ExchangeNotice notice{};
        notice.exchange_id = 3U;
        notice.outcome = ExchangeOutcome::unlinked;
        notice.end = end;
        notice.old_phase = from;
        notice.new_phase = station::LinkPhase::idle;
        return *station::link_transition_for(notice, 1U);
    };
    const auto local = transition_of(ExchangeEnd::unlinked, station::LinkPhase::linked);
    const auto peer = transition_of(ExchangeEnd::peer_closed, station::LinkPhase::linked);
    CHECK(local.cause == station::LinkCause::local_unlink);
    CHECK(peer.cause == station::LinkCause::peer_closed);
    CHECK(station::outcome_of(local) == ExchangeOutcome::unlinked);
    CHECK(station::outcome_of(peer) == ExchangeOutcome::unlinked);
    // A peer that ended an exchange before it was linked left a cancelled exchange.
    CHECK(station::outcome_of(transition_of(ExchangeEnd::ended_early, station::LinkPhase::calling)) == ExchangeOutcome::cancelled);
}

TEST_CASE("A Disable TX whose cleanup a Stop took over is not complete until the stop is", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.hold_channel();
    auto call = desk.request(station::Operation::call);
    call.peer = "K1ABC";
    REQUIRE(desk.submit(call) == station::SubmitStatus::accepted);
    desk.pump(2);
    REQUIRE(host.radio.phase == StationRadioPhase::transmit_confirmed);
    desk.results();
    desk.auto_finish_store(true);

    // The radio cannot be unkeyed. The Disable's cleanup fails; the Stop then takes it over and fails too.
    host.radio.fail_unkey = true;
    auto off = desk.request(station::Operation::set_transmit_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    auto stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);
    desk.pump(10);
    const auto done = desk.results();
    const auto disables = only(done, station::Operation::set_transmit_enabled);
    REQUIRE_FALSE(disables.empty());
    CHECK(disables.back().outcome.phase == station::Phase::failed);
    const auto stops = only(done, station::Operation::stop_ale);
    REQUIRE_FALSE(stops.empty());
    CHECK(stops.back().outcome.phase == station::Phase::failed);
}

TEST_CASE("A sounding whose receive could not be restored fails and is not reported as completed", "[remote-ale-p2][local-station]")
{
    Host host;
    host.audio.complete = true;
    Desk desk{host};
    desk.step_time(std::chrono::milliseconds{10});
    {
        auto view = desk.request(station::Operation::apply_settings);
        auto candidate = one_channel_record();
        candidate.sounding_seconds = 5U;
        view.candidate = &candidate;
        REQUIRE(desk.submit(view) == station::SubmitStatus::accepted);
        desk.pump(1);
        desk.results();
    }
    desk.hold_channel();
    auto sound = desk.request(station::Operation::sound);
    sound.sound_kind = station::SoundKind::tis;
    REQUIRE(desk.submit(sound) == station::SubmitStatus::accepted);
    desk.pump(1);
    desk.results();
    host.receive.fail_admit = true;
    station::Phase last = station::Phase::accepted;
    for (int step = 0; step < 900 && !station::is_terminal(last); ++step)
    {
        desk.pump(1);
        for (const auto& result : desk.results())
        {
            if (result.operation == station::Operation::sound)
            {
                last = result.outcome.phase;
            }
        }
    }
    CHECK(last == station::Phase::failed);
}

TEST_CASE("An owner stop cancels an action that has not begun and keeps the settings work", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    desk.auto_finish_store(true);
    // Admitted, not yet run: a scan start and a durable settings change.
    auto start = desk.request(station::Operation::scan);
    start.scan_action = station::ScanAction::start;
    REQUIRE(desk.submit(start) == station::SubmitStatus::accepted);
    auto durable = desk.request(station::Operation::apply_settings);
    auto changed = one_channel_record();
    REQUIRE(changed.profile_name.assign("Changed"));
    durable.candidate = &changed;
    durable.apply_mode = station::ApplyMode::durable;
    REQUIRE(desk.submit(durable) == station::SubmitStatus::accepted);
    REQUIRE(desk.registry().stop_station(desk.module(), session, StationStopCause::operator_stop) == ModuleStatus::ok);
    desk.pump(6);
    const auto done = desk.results();
    const auto scans = only(done, station::Operation::scan);
    REQUIRE_FALSE(scans.empty());
    CHECK(scans.back().outcome.phase == station::Phase::cancelled);
    CHECK(desk.snapshot().scan == station::ScanPhase::stopped);
    const auto applies = only(done, station::Operation::apply_settings);
    REQUIRE_FALSE(applies.empty());
    CHECK(applies.back().outcome.phase == station::Phase::completed);
}

TEST_CASE("Receive is enabled and disabled through the host's receive route and its phase shows in the snapshot", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.pump(1);
    CHECK(desk.snapshot().receive == station::ReceivePhase::receiving);
    auto off = desk.request(station::Operation::set_receive_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(2);
    auto done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::completed);
    CHECK(desk.snapshot().receive == station::ReceivePhase::stopped);
    CHECK_FALSE(host.receive.state.requested);

    // The route cannot start: the command fails and the snapshot says so.
    host.receive.fail_enable = true;
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(2);
    done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::failed);
    CHECK(done.back().outcome.diagnostic.view() == "No audio input");
    CHECK(desk.snapshot().receive == station::ReceivePhase::faulted);
}

TEST_CASE("What the receiver heard is published as a reception with its supplementary events", "[remote-ale-p2][local-station]")
{
    Host host;
    modem_app::terminal::AleRxObservation heard{};
    heard.session = {77U, 1U};
    heard.kind = modem_app::terminal::AleRxObservationKind::call;
    heard.source_kind = modem_app::terminal::AudioSourceKind::device;
    heard.segment = 2U;
    heard.sample_index = 96'000U;
    std::ranges::copy(std::string_view{"K1ABC"}, heard.origin_address.begin());
    std::ranges::copy(std::string_view{"KG7HF"}, heard.destination_address.begin());
    heard.confirmed_frequency_hz = channel_hz;
    heard.capture_tag = 9U;
    modem_app::AleReceivedFrameDetails frame{};
    frame.first_sample = 95'000U;
    auto& amd = frame.commands[frame.command_count++];
    amd.kind = modem_app::AleCommandKind::amd;
    amd.valid = true;
    std::ranges::copy(std::string_view{"HELLO"}, amd.text.begin());
    frame.local_quality = modem_app::AleLocalQuality{3U, 5U};
    heard.frame = frame;
    host.receive.heard.push_back(heard);
    Desk desk{host};
    desk.pump(2);
    const auto events = desk.events();
    // A supplement is the reception's own: it carries its sample, channel and source.
    const auto check_copied_meta = [](const station::StationEvent& event)
    {
        CHECK(event.meta.time_basis == station::TimeBasis::publication_only);
        CHECK_FALSE(event.meta.utc.has_value());
        CHECK(event.meta.source == station::Source::live);
        CHECK(event.meta.channel_generation == 9U);
        REQUIRE(event.meta.sample.has_value());
        CHECK(event.meta.sample->sample_index == 96'000U);
    };
    std::size_t receptions{};
    std::size_t amds{};
    std::size_t qualities{};
    for (const auto& event : events)
    {
        if (event.meta.kind == station::EventKind::reception)
        {
            ++receptions;
            // The time is when the receiver published it: no UTC is claimed for it.
            CHECK(event.meta.time_basis == station::TimeBasis::publication_only);
            CHECK_FALSE(event.meta.utc.has_value());
            CHECK(event.meta.source == station::Source::live);
            CHECK(event.delivery == station::EventDelivery::live);
            CHECK(event.meta.channel_generation == 9U);
            REQUIRE(event.meta.sample.has_value());
            CHECK(event.meta.sample->sample_index == 96'000U);
        }
        else if (event.meta.kind == station::EventKind::amd_received)
        {
            ++amds;
            CHECK(std::get<station::AmdReceived>(event.body).text.view() == "HELLO");
            check_copied_meta(event);
        }
        else if (event.meta.kind == station::EventKind::local_quality)
        {
            ++qualities;
            check_copied_meta(event);
        }
    }
    CHECK(receptions == 1U);
    CHECK(amds == 1U);
    CHECK(qualities == 1U);
    // Each is published once: a second step with nothing new adds nothing.
    desk.pump(2);
    CHECK(desk.events().size() == events.size());
}

TEST_CASE("Receive enable is rejected when the host has no receive route", "[remote-ale-p2][local-station]")
{
    Host host;
    host.services.receive = nullptr;
    Desk desk{host};
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(2);
    const auto done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::rejected);
    CHECK(done.back().outcome.status == station::Status::unavailable);
    CHECK(desk.snapshot().receive == station::ReceivePhase::stopped);
}

TEST_CASE("Receive enable is complete only when the route is receiving, and waits for the host until then", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = false, .settled = true, .phase = StationReceivePhase::stopped};
    Desk desk{host};
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(3);
    auto done = only(desk.results(), station::Operation::set_receive_enabled);
    // Admitted, and nothing more until the host has acted.
    REQUIRE(done.size() == 1U);
    CHECK(done[0].outcome.phase == station::Phase::accepted);
    host.receive.host_acts(StationReceivePhase::receiving);
    desk.pump(2);
    done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::completed);
    CHECK(desk.snapshot().receive == station::ReceivePhase::receiving);
}

TEST_CASE("A receive change the host examined without starting the route is a failure, not a success", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = false, .settled = true, .phase = StationReceivePhase::stopped};
    Desk desk{host};
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(2);
    desk.results();
    host.receive.host_acts(StationReceivePhase::stopped);
    desk.pump(2);
    const auto done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::failed);
}

TEST_CASE("One receive change is in flight at a time, and a failure belongs only to its own request", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = false, .settled = true, .phase = StationReceivePhase::stopped};
    Desk desk{host};
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    auto off = desk.request(station::Operation::set_receive_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(3);
    auto done = only(desk.results(), station::Operation::set_receive_enabled);
    // The second was refused busy at once; the first is still waiting for the host.
    const auto refused = std::ranges::count_if(done, [](const auto& result) { return result.outcome.phase == station::Phase::rejected && result.outcome.status == station::Status::busy; });
    CHECK(refused == 1);
    // The host cannot start the route: the first fails with its reason.
    host.receive.host_acts(StationReceivePhase::faulted, "No audio input is running.");
    desk.pump(2);
    done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::failed);
    CHECK(done.back().outcome.diagnostic.view() == "No audio input is running.");
    // A retry is not failed by the old fault before the host has acted on it.
    on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(3);
    CHECK(only(desk.results(), station::Operation::set_receive_enabled).size() == 1U); // only its accepted result
    host.receive.host_acts(StationReceivePhase::receiving);
    desk.pump(2);
    done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::completed);
}

TEST_CASE("A receive change is refused during a scan, and Enable needs the current command scope but Disable does not", "[remote-ale-p2][local-station]")
{
    Host host;
    Desk desk{host};
    desk.configure();
    // A request built now, before the scan changes the context.
    auto stale_on = desk.request(station::Operation::set_receive_enabled);
    stale_on.enabled = true;
    auto stale_off = desk.request(station::Operation::set_receive_enabled);
    stale_off.enabled = false;
    desk.hold_channel(); // a scan is under way
    auto off = desk.request(station::Operation::set_receive_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(2);
    auto done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::rejected);
    CHECK(done.back().outcome.status == station::Status::busy);
    // Enable with a command scope from before the scan is stale; Disable only needs the station.
    auto stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);
    desk.pump(6);
    desk.results();
    REQUIRE(desk.submit(stale_on) == station::SubmitStatus::accepted);
    desk.pump(2);
    done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::rejected);
    CHECK(done.back().outcome.status == station::Status::stale);
    REQUIRE(desk.submit(stale_off) == station::SubmitStatus::accepted);
    desk.pump(2);
    done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase != station::Phase::rejected);
}

TEST_CASE("A stop cancels a waiting receive change, and a detach asks the route off and waits for it", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = false, .settled = true, .phase = StationReceivePhase::stopped};
    Desk desk{host};
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(2);
    desk.results();
    REQUIRE(desk.registry().stop_station(desk.module(), session, StationStopCause::operator_stop) == ModuleStatus::ok);
    desk.pump(2);
    auto done = only(desk.results(), station::Operation::set_receive_enabled);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::cancelled);

    // The route is running when the detach begins: it is asked off and not released until it is.
    host.receive.state = StationReceiveState{.requested = true, .settled = true, .phase = StationReceivePhase::receiving};
    REQUIRE(desk.registry().close_station(desk.module(), session).error() == ModuleStatus::busy);
    desk.pump(4);
    CHECK_FALSE(host.receive.state.requested);
    CHECK_FALSE(desk.registry().close_station(desk.module(), session).has_value());
    host.receive.host_acts(StationReceivePhase::stopped);
    std::optional<station::ProviderLifecycle> final_state;
    for (int attempt = 0; attempt < 20 && !final_state; ++attempt)
    {
        desk.pump(1);
        const auto closed = desk.registry().close_station(desk.module(), session);
        if (closed)
        {
            final_state = *closed;
        }
    }
    REQUIRE(final_state.has_value());
    CHECK(final_state->drained);
}

TEST_CASE("A slot that once waited for receive retirement is clean when reused for Stop Scan", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = true, .settled = true, .phase = StationReceivePhase::receiving};
    Desk desk{host};
    desk.configure();
    auto stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);
    desk.pump(3);
    host.receive.host_acts(StationReceivePhase::stopped);
    desk.pump(3);
    auto done = only(desk.results(), station::Operation::stop_ale);
    REQUIRE_FALSE(done.empty());
    REQUIRE(done.back().outcome.phase == station::Phase::completed);

    // Receive is on again, and a scan is stopped: that stop leaves receive enabled.
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(2);
    host.receive.host_acts(StationReceivePhase::receiving);
    desk.pump(2);
    desk.results();
    desk.hold_channel();
    auto scan_stop = desk.request(station::Operation::scan);
    scan_stop.scan_action = station::ScanAction::stop;
    REQUIRE(desk.submit(scan_stop) == station::SubmitStatus::accepted);
    desk.pump(8);
    done = only(desk.results(), station::Operation::scan);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::completed);
    CHECK(host.receive.state.requested); // the scan stop did not turn receive off
}

TEST_CASE("A receive change right after the host finished the last one is not refused for it", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = false, .settled = true, .phase = StationReceivePhase::stopped};
    Desk desk{host};
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(2);
    desk.results();
    // The host acts, and the next command arrives before the station has taken a step.
    host.receive.host_acts(StationReceivePhase::receiving);
    auto off = desk.request(station::Operation::set_receive_enabled);
    off.enabled = false;
    REQUIRE(desk.submit(off) == station::SubmitStatus::accepted);
    desk.pump(2);
    const auto done = only(desk.results(), station::Operation::set_receive_enabled);
    const auto refused = std::ranges::count_if(done, [](const auto& result) { return result.outcome.phase == station::Phase::rejected; });
    CHECK(refused == 0);
    CHECK_FALSE(host.receive.state.settled); // the second request is the host's to act on
    CHECK_FALSE(host.receive.state.requested);
}

TEST_CASE("A stop withdraws a receive request the host has not acted on", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = false, .settled = true, .phase = StationReceivePhase::stopped};
    Desk desk{host};
    auto on = desk.request(station::Operation::set_receive_enabled);
    on.enabled = true;
    REQUIRE(desk.submit(on) == station::SubmitStatus::accepted);
    desk.pump(2);
    desk.results();
    REQUIRE_FALSE(host.receive.state.settled); // the host's wish is pending
    REQUIRE(desk.registry().stop_station(desk.module(), session, StationStopCause::operator_stop) == ModuleStatus::ok);
    desk.pump(2);
    // The wish is gone with the command, so the worker has nothing to start.
    CHECK(host.receive.revoked == 1);
    CHECK(host.receive.state.settled);
    CHECK_FALSE(host.receive.state.requested);
}

TEST_CASE("Stop ALE completes only when the receive route is retired, and fails with the host's reason", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = true, .settled = true, .phase = StationReceivePhase::receiving};
    Desk desk{host};
    auto stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);
    desk.pump(4);
    auto done = only(desk.results(), station::Operation::stop_ale);
    // The engine is idle, but the route has not been retired: still waiting.
    CHECK_FALSE(host.receive.state.requested);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::accepted);
    host.receive.host_acts(StationReceivePhase::stopped);
    desk.pump(3);
    done = only(desk.results(), station::Operation::stop_ale);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::completed);

    // A route the host cannot retire fails the stop with the host's own words.
    host.receive.state = StationReceiveState{.requested = true, .settled = true, .phase = StationReceivePhase::receiving};
    stop = desk.request(station::Operation::stop_ale);
    REQUIRE(desk.submit(stop) == station::SubmitStatus::accepted);
    desk.pump(3);
    desk.results();
    host.receive.host_acts(StationReceivePhase::faulted, "The route would not stop.");
    desk.pump(3);
    done = only(desk.results(), station::Operation::stop_ale);
    REQUIRE_FALSE(done.empty());
    CHECK(done.back().outcome.phase == station::Phase::failed);
    CHECK(done.back().outcome.diagnostic.view() == "The route would not stop.");
}

TEST_CASE("A detach that cannot retire the route keeps the failure, and a retry asks the host again", "[remote-ale-p2][local-station]")
{
    Host host;
    host.receive.delayed = true;
    host.receive.state = StationReceiveState{.requested = true, .settled = true, .phase = StationReceivePhase::receiving};
    Desk desk{host};
    REQUIRE(desk.registry().close_station(desk.module(), session).error() == ModuleStatus::busy);
    desk.pump(3);
    CHECK_FALSE(host.receive.state.requested);
    host.receive.host_acts(StationReceivePhase::faulted, "The route would not stop.");
    desk.pump(3);
    // The failure is kept: the detach does not complete, and the route is not asked again by itself.
    CHECK_FALSE(desk.registry().close_station(desk.module(), session).has_value());
    // The close above was the explicit retry: the next step issues the request to stop again.
    desk.pump(3);
    CHECK_FALSE(host.receive.state.settled);
    host.receive.host_acts(StationReceivePhase::stopped);
    std::optional<station::ProviderLifecycle> final_state;
    for (int attempt = 0; attempt < 20 && !final_state; ++attempt)
    {
        desk.pump(1);
        const auto closed = desk.registry().close_station(desk.module(), session);
        if (closed)
        {
            final_state = *closed;
        }
    }
    REQUIRE(final_state.has_value());
    CHECK(final_state->drained);
}

TEST_CASE("Text that does not fit and metrics out of range are flagged or left absent, never made valid", "[remote-ale-p2][local-station]")
{
    modem_app::terminal::AleRxObservation heard{};
    heard.kind = modem_app::terminal::AleRxObservationKind::call;
    heard.source_kind = modem_app::terminal::AudioSourceKind::device;
    // Sixteen characters fill the array with no terminator: longer than an address may be.
    std::ranges::fill(heard.origin_address, 'A');
    modem_app::AleReceivedFrameDetails frame{};
    frame.first_sample = 1U;
    auto& lqa = frame.commands[frame.command_count++];
    lqa.kind = modem_app::AleCommandKind::lqa;
    lqa.valid = true;
    lqa.peer_lqa = modem_app::AlePeerLqa{true, 31U, 20U, 7U};
    frame.local_quality = modem_app::AleLocalQuality{49U, 5U};
    heard.frame = frame;
    const auto facts = station::reception_facts_from(heard);
    CHECK((facts.reception.flags & station::reception_truncated) != 0U);
    CHECK(facts.reception.origin.empty());
    REQUIRE(facts.reception.commands.size() == 1U);
    const auto& peer = *facts.reception.commands.values()[0].peer_lqa;
    CHECK_FALSE(peer.ber_code.has_value()); // 31 is not a valid code
    CHECK(peer.sinad_db == std::optional<std::uint8_t>{20U});
    CHECK_FALSE(peer.multipath_ms.has_value());             // 7 is not a valid spread
    CHECK_FALSE(facts.reception.local_quality.has_value()); // 49 votes of 48 is not a measurement
}

} // namespace modem_test
