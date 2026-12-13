/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "operator_controller.hpp"

#include "answer_policy_store.hpp"
#include "audio_settings_store.hpp"
#include "native_audio_session.hpp"
#include "operator_log_records.hpp"
#include "reporting_settings_store.hpp"
#include "shared/ale/station_profile.hpp"
#include "shared/station/station_profile_store.hpp"
#include "tests/support/scratch_directory.hpp"
#include "tx_permission_store.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <thread>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;
using namespace std::chrono_literals;

std::filesystem::path fixture(const char* key)
{
    const auto* value = std::getenv(key);
    INFO(key);
    REQUIRE(value != nullptr);
    const std::filesystem::path path{value};
    REQUIRE(path.is_absolute());
    REQUIRE(std::filesystem::is_regular_file(path));
    return path;
}

template <typename Predicate> bool wait_for(Predicate predicate, std::chrono::seconds timeout = 10s)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(2ms);
    }
    return predicate();
}

class ScopedEnvironment final
{
public:
    ScopedEnvironment(const char* key, const char* value) : mKey{key}
    {
        if (const auto* previous = std::getenv(mKey))
        {
            mPrevious = previous;
        }
        REQUIRE(set(value) == 0);
    }
    ~ScopedEnvironment() { static_cast<void>(set(mPrevious ? mPrevious->c_str() : nullptr)); }

private:
    int set(const char* value) const
    {
#if defined(_WIN32)
        return _putenv_s(mKey, value != nullptr ? value : "");
#else
        return value != nullptr ? setenv(mKey, value, 1) : unsetenv(mKey);
#endif
    }
    const char* mKey;
    std::optional<std::string> mPrevious{};
};

TEST_CASE("Queued capture preserves every retained byte and both discontinuities", "[standalone-terminal][standalone-st04][capture-drain]")
{
    const ScopedEnvironment backlog{"TERMINAL_ST07B_CAPTURE_BACKLOG", "1"};
    const std::filesystem::path library{TERMINAL_NATIVE_AUDIO_TEST_LIBRARY};
    ModuleRegistry registry;
    NativeAudioSession audio{registry, library};
    AudioEndpointSelection capture{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    REQUIRE(audio.start({.capture = capture}) == ModuleStatus::ok);
    const auto observer = audio.subscriptions().attach();
    REQUIRE(observer);
    std::array<std::byte, 960U> bytes{};
    for (std::uint64_t burst = 0U; burst < 2U; ++burst)
    {
        REQUIRE(audio.capture_step() == NativeCaptureStep::delivered);
        const auto event = audio.subscriptions().take(*observer, bytes);
        REQUIRE(event);
        const auto* gap = std::get_if<AudioDiscontinuity>(&*event);
        REQUIRE(gap);
        CHECK(gap->source.epoch == burst + 2U);
        CHECK(gap->next_frame == burst * 5760U + 1920U);
        CHECK(gap->lost_frames == 1920U);
        CHECK(gap->reason == AudioGapReason::capture_loss);
        for (std::uint64_t block = 0U; block < 8U; ++block)
        {
            REQUIRE(audio.capture_step() == NativeCaptureStep::delivered);
            const auto received = audio.subscriptions().take(*observer, bytes);
            REQUIRE(received);
            const auto* info = std::get_if<AudioBlockInfo>(&*received);
            REQUIRE(info);
            const auto first_frame = burst * 5760U + 1920U + block * 480U;
            CHECK(info->first_frame == first_frame);
            CHECK(info->frames == 480U);
            CHECK(info->source.epoch == burst + 2U);
            std::array<std::byte, 960U> expected{};
            for (std::size_t i = 0U; i < 480U; ++i)
            {
                const auto value = ((first_frame + i) % 200U) * 100U;
                expected[i * 2U] = static_cast<std::byte>(value & 0xFFU);
                expected[i * 2U + 1U] = static_cast<std::byte>(value >> 8U);
            }
            CHECK(bytes == expected);
        }
    }
    REQUIRE(audio.capture_step() == NativeCaptureStep::pending);
    CHECK(audio.input().delivered_frames == 7680U);
    CHECK(audio.input().discarded_frames == 3840U);
    CHECK(audio.input().overrun_events == 8U);
    const auto stats = audio.subscriptions().stats(*observer);
    REQUIRE(stats);
    CHECK(stats->gap_events == 2U);
    CHECK(stats->dropped_frames == 0U);
    CHECK(stats->delivered_frames == 7680U);
    const auto drained = audio.subscriptions().take(*observer, bytes);
    REQUIRE(drained);
    CHECK(std::holds_alternative<AudioPending>(*drained));
    REQUIRE(audio.stop() == ModuleStatus::ok);
}

TEST_CASE("Native capture catches up queued blocks and gaps within a bounded turn", "[standalone-terminal][standalone-st04][capture-drain]")
{
    const ScopedEnvironment backlog{"TERMINAL_ST07B_CAPTURE_BACKLOG", "1"};
    const modem_system_test::ScratchDirectory directory{"queued capture"};
    const auto path = directory.path() / "audio.conf";
    AudioEndpointSelection capture{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    REQUIRE(save_audio_settings(path, {.source_kind = AudioSourceKind::device, .capture = capture}) == ModuleStatus::ok);
    // A long tick makes the first drain observable independently of wall-clock
    // throughput. Eighteen queued events require more than one bounded turn.
    OperatorController controller(
        {.audio = {}, .ale = {}, .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY, .audio_settings = path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY}, 2s);
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    auto panel = controller.audio_snapshot_after(0U);
    while ((!panel || panel->input.delivered_frames < 14U * 480U) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(2ms);
        panel = controller.audio_snapshot_after(0U);
    }
    REQUIRE(panel);
    REQUIRE(panel->input.delivered_frames == 14U * 480U);
    CHECK(panel->input.discarded_frames == 8U * 480U);
    CHECK(panel->input.overrun_events == 8U);
    CHECK(panel->input.source.epoch == 3U);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->input.delivered_frames == 16U * 480U; }));
    const auto recovered = controller.audio_snapshot_after(0U);
    REQUIRE(recovered);
    CHECK(recovered->input.phase == AudioStreamPhase::running);
    CHECK(recovered->input.discarded_frames == 8U * 480U);
    CHECK(recovered->input.overrun_events == 8U);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("Always ready native capture yields its turn and accepts close", "[standalone-terminal][standalone-st04][capture-drain]")
{
    const modem_system_test::ScratchDirectory directory{"capture fairness"};
    const auto path = directory.path() / "audio.conf";
    AudioEndpointSelection capture{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    REQUIRE(save_audio_settings(path, {.source_kind = AudioSourceKind::device, .capture = capture}) == ModuleStatus::ok);
    OperatorController controller(
        {.audio = {}, .ale = {}, .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY, .audio_settings = path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY}, 2s);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->input.delivered_frames != 0U; }));
    std::this_thread::sleep_for(20ms);
    const auto yielded = controller.audio_snapshot_after(0U);
    REQUIRE(yielded);
    CHECK(yielded->input.delivered_frames == 16U * 480U);
    CHECK(yielded->input.overrun_events == 0U);

    REQUIRE(wait_for([&]
    {
        const auto supervision = controller.audio_supervision_snapshot();
        const auto progressing = [&](std::string_view name)
        {
            return std::ranges::any_of(supervision.activities, [&](const HealthSnapshot& activity)
            {
                return std::string_view{activity.name.data()} == name &&
                    activity.expected == ExpectedActivityState::active && activity.last_position > 0U;
            });
        };
        return progressing("audio capture") && progressing("audio ingress");
    }, 2s));

    controller.request_close();
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (!controller.close_ready() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(2ms);
    }
    CHECK(controller.close_ready());
}

TEST_CASE("Audio software levels preserve legacy defaults and validate persistence", "[standalone-terminal][standalone-st07c]")
{
    const modem_system_test::ScratchDirectory directory{"software level settings"};
    const auto path = directory.path() / "audio.conf";
    const std::string legacy{"audio-settings-1\n0\n0\n0\n0\n0\n0\n"};
    {
        std::ofstream output{path};
        output << legacy;
    }
    const auto loaded = load_audio_settings(path);
    REQUIRE(loaded);
    CHECK(loaded->levels.rx == 10000U);
    CHECK(loaded->levels.tx == 10000U);
    std::ifstream unchanged{path};
    CHECK(std::string{std::istreambuf_iterator<char>{unchanged}, {}} == legacy);
    unchanged.close();
    REQUIRE(save_audio_settings(path, loaded->settings, {2345U, 6789U}) == ModuleStatus::ok);
    const auto restored = load_audio_settings(path);
    REQUIRE(restored);
    CHECK(restored->levels.rx == 2345U);
    CHECK(restored->levels.tx == 6789U);
    CHECK(restored->settings.source_kind == AudioSourceKind::file);
    CHECK(save_audio_settings(path, restored->settings, {10001U, 0U}) == ModuleStatus::invalid);
    CHECK(load_audio_settings(path)->levels.rx == 2345U);
    {
        std::ofstream invalid{path};
        invalid << "audio-settings-2\n0\n0\n0\n0\n0\n0\n0 10001\n";
    }
    const auto rejected = load_audio_settings(path);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error() == ModuleStatus::invalid);
}

TEST_CASE("Live software levels apply latest values reject stale scopes and persist on close", "[standalone-terminal][standalone-st07c]")
{
    const modem_system_test::ScratchDirectory directory{"live software levels"};
    const auto path = directory.path() / "audio.conf";
    AudioEndpointSelection capture{.format = replay_pcm16_format};
    AudioEndpointSelection playback{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    std::ranges::copy(std::string_view{"0|fake-output"}, playback.device.value.begin());
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = capture, .playback = playback};
    REQUIRE(save_audio_settings(path, settings, {9000U, 8000U}) == ModuleStatus::ok);
    OperatorController controller({.audio = {},
                                   .ale = std::filesystem::current_path() / TERMINAL_ALE_LIBRARY,
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = path,
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY});
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->tx_software_level.adjustment.available; }));
    const auto initial = controller.audio_snapshot_after(0U);
    REQUIRE(initial);
    CHECK(initial->rx_software_level.applied_level == 9000U);
    CHECK(initial->tx_software_level.applied_level == 8000U);
    REQUIRE(initial->rx_software_level.adjustment.available);
    REQUIRE(initial->subscribers.size() == 1U);
    CHECK(initial->subscribers.front().state == AudioSubscriberState::unavailable);
    CHECK_FALSE(initial->adjusted_rx_meter);
    REQUIRE(controller.set_rx_software_level(initial->input.source, initial->subscribers.front().id, 7654U).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->rx_software_level.applied_level == 7654U; }));
    const auto prepared = controller.audio_snapshot_after(0U);
    CHECK(prepared->subscribers.front().state == AudioSubscriberState::unavailable);
    CHECK_FALSE(prepared->adjusted_rx_meter);
    REQUIRE(controller.apply_settings(StationDraft{"Live levels", "ABC", {}}).applied);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->subscribers.front().state == AudioSubscriberState::accepted; }));
    const auto active = controller.audio_snapshot_after(0U);
    REQUIRE(active);
    CHECK(active->rx_software_level.applied_level == 7654U);
    const auto source = active->input.source;
    const auto subscriber = active->subscribers.front().id;
    const auto output = active->native.playback_stream;
    auto stale_source = source;
    ++stale_source.epoch;
    CHECK(controller.set_rx_software_level(stale_source, subscriber, 5000U).status == ModuleStatus::stale);
    CHECK(controller.set_rx_software_level(source, SubscriptionId{subscriber.value + 1U}, 5000U).status == ModuleStatus::stale);
    CHECK(controller.set_rx_software_level(source, subscriber, 10001U).status == ModuleStatus::invalid);
    CHECK(controller.set_tx_software_level(output + 1U, 5000U).status == ModuleStatus::stale);
    CHECK(controller.set_tx_software_level(output, 10001U).status == ModuleStatus::invalid);
    for (std::uint32_t level = 3000U; level < 3050U; ++level)
    {
        REQUIRE(controller.set_rx_software_level(source, subscriber, level).status == ModuleStatus::ok);
        REQUIRE(controller.set_tx_software_level(output, 10000U - level).status == ModuleStatus::ok);
    }
    REQUIRE(wait_for([&] {
        const auto state = controller.audio_snapshot_after(0U);
        return state->rx_software_level.applied_level == 3049U && state->tx_software_level.applied_level == 6951U &&
               !state->rx_software_level.pending && !state->tx_software_level.pending;
    }));
    const auto applied = controller.audio_snapshot_after(0U);
    REQUIRE(applied);
    CHECK(applied->input.source == source);
    CHECK(applied->native.playback_stream == output);
    CHECK(applied->input.phase == AudioStreamPhase::running);
    REQUIRE(applied->input.meter);
    // Applying the old device draft must retain current worker-applied levels.
    REQUIRE(controller.apply_settings(active->settings_revision, settings).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->settings_revision > active->settings_revision; }));
    const auto saved = load_audio_settings(path);
    REQUIRE(saved);
    CHECK(saved->levels.rx == 3049U);
    CHECK(saved->levels.tx == 6951U);
    CHECK(saved->settings.capture == settings.capture);
    CHECK(saved->settings.playback == settings.playback);
    REQUIRE(controller.route_subscriber(source, subscriber, false).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->subscribers.front().state == AudioSubscriberState::stopped; }));
    CHECK(controller.set_rx_software_level(source, subscriber, 5000U).status == ModuleStatus::stale);
    const auto disabled = controller.audio_snapshot_after(0U);
    REQUIRE(disabled);
    CHECK(disabled->rx_software_level.adjustment.available);
    CHECK_FALSE(disabled->adjusted_rx_meter);
    REQUIRE(controller.set_rx_software_level(source, disabled->subscribers.front().id, 6789U).status == ModuleStatus::ok);
    REQUIRE(controller.set_tx_software_level(output, 4321U).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->tx_software_level.applied_level == 4321U; }));
    REQUIRE(wait_for([&] { const auto settled = load_audio_settings(path); return settled && settled->levels.tx == 4321U; }));
    REQUIRE(controller.set_tx_software_level(output, 4567U).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->tx_software_level.applied_level == 4567U; }));
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
    const auto closed = load_audio_settings(path);
    REQUIRE(closed);
    CHECK(closed->levels.rx == 6789U);
    CHECK(closed->levels.tx == 4567U);
}

TEST_CASE("Listening monitor level changes without starting or stopping output", "[standalone-terminal][standalone-st07c]")
{
    const modem_system_test::ScratchDirectory directory{"monitor levels"};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  60s);
    const auto snapshot = [&] { return *controller.audio_snapshot_after(0U); };
    const auto idle = snapshot();
    CHECK(idle.monitor.level_adjustment.available);
    CHECK_FALSE(idle.action(AudioPanelAction::monitor).available);
    CHECK(controller.set_monitor_level(101U, false).status == ModuleStatus::invalid);
    for (std::uint8_t level = 30U; level < 40U; ++level)
    {
        REQUIRE(controller.set_monitor_level(level, true).status == ModuleStatus::ok);
    }
    REQUIRE(wait_for([&] {
        const auto audio = snapshot();
        return audio.monitor.volume_percent == 39U && audio.monitor.muted && !audio.monitor.level_pending;
    }));
    CHECK_FALSE(snapshot().playback);

    AudioEndpointSelection capture{.format = replay_pcm16_format};
    AudioEndpointSelection monitor{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    std::ranges::copy(std::string_view{"0|fake-output"}, monitor.device.value.begin());
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = capture, .monitor = monitor};
    REQUIRE(controller.apply_settings(idle.settings_revision, settings).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] {
        const auto audio = snapshot();
        return audio.action(AudioPanelAction::monitor).available && audio.input.delivered_frames > 0U;
    }));
    const auto ready = snapshot();
    CHECK_FALSE(ready.playback);

    REQUIRE(controller.set_monitor(ready.input.source, true).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] {
        const auto audio = snapshot();
        return audio.monitor.state == AudioMonitorState::running && audio.action(AudioPanelAction::monitor).available;
    }));
    const auto playing = snapshot();
    REQUIRE(playing.playback);
    CHECK(playing.monitor.volume_percent == 39U);
    CHECK(playing.monitor.muted);
    // A deliberately spaced capture tick makes adjustment wakeups observable
    // without depending on measured timer latency. Wait for each acknowledgement.
    for (std::uint8_t level = 50U; level <= 56U; ++level)
    {
        REQUIRE(controller.set_monitor_level(level, false).status == ModuleStatus::ok);
        REQUIRE(wait_for([&] {
            const auto audio = snapshot();
            return audio.monitor.volume_percent == level && !audio.monitor.muted && !audio.monitor.level_pending;
        }));
    }
    const auto changed = snapshot();
    REQUIRE(changed.playback);
    CHECK(changed.playback->token == playing.playback->token);
    CHECK(changed.input.delivered_frames == playing.input.delivered_frames);

    REQUIRE(controller.set_monitor(ready.input.source, false).status == ModuleStatus::ok);
    REQUIRE(controller.set_monitor_level(72U, false).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] {
        const auto audio = snapshot();
        return audio.monitor.state == AudioMonitorState::stopped && !audio.playback && audio.monitor.volume_percent == 72U;
    }));
    const auto stopped = snapshot();
    CHECK(stopped.input.source == ready.input.source);
    CHECK(stopped.input.phase == AudioStreamPhase::running);
    CHECK(stopped.monitor.level_adjustment.available);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("Operator preferences restore identity and monitor level without operating the radio", "[standalone-terminal][operator-preferences]")
{
    const modem_system_test::ScratchDirectory directory{"operator preferences"};
    const OperatorProviders providers{.audio = {},
                                      .ale = std::filesystem::current_path() / TERMINAL_ALE_LIBRARY,
                                      .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                      .audio_settings = directory.path() / "audio.conf",
                                      .radio = directory.path() / "radio provider placeholder",
                                      .station_plan = directory.path() / "ale-channel-plan.conf",
                                      .station_settings = directory.path() / "ale-station.conf",
                                      .radio_settings = directory.path() / "radio.conf",
                                      .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
                                      .station_record = directory.path() / "ale-station-settings.conf"};
    AudioEndpointSelection capture{.format = replay_pcm16_format};
    AudioEndpointSelection monitor{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    std::ranges::copy(std::string_view{"0|fake-output"}, monitor.device.value.begin());
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = capture, .monitor = monitor};
    const StationDraft station{"Saved station", "ABC", {}};
    const StationPlanDraft plan{.channels = {{"ch1", "One", 7102000U, true}},
                                .groups = {{"scan", "Station scan", {"ch1"}, 1200U, true, true}},
                                .selected_group_id = "scan", .parked_vfo_b_hz = {}};
    const RadioSetupDraft radio{.model_id = "icom-ic9100", .device = "fake-civ-radio", .civ_address = 0x7CU, .baud = 9600U};
    REQUIRE(save_audio_settings(providers.audio_settings, settings, {7200U, 9100U}) == ModuleStatus::ok);
    {
        OperatorController controller(providers);
        REQUIRE(wait_for([&] {
            const auto state = controller.audio_snapshot_after(0U);
            const auto radio_state = controller.radio_snapshot_after(0U);
            return state && state->input.meter && radio_state && radio_state->state == RadioPanelState::disconnected;
        }));
        const auto running = *controller.audio_snapshot_after(0U);
        REQUIRE(controller.apply_settings(station).applied);
        REQUIRE(controller.radio_commands().apply_setup(radio).applied);
        REQUIRE(wait_for([&] {
            const auto live = controller.snapshot_after(0U);
            return live->ale_route_active && live->apply_settings.available;
        }));
        CHECK(controller.audio_snapshot_after(0U)->input.source == running.input.source);
        REQUIRE(controller.configure_channels(plan).status == ModuleStatus::ok);
        REQUIRE(wait_for([&] {
            const auto current = controller.station_snapshot_after(0U);
            return current && current->plan.channels.size() == 1U && controller.audio_snapshot_after(0U)->apply_settings.available;
        }));
        REQUIRE(controller.set_monitor_level(31U, true).status == ModuleStatus::ok);
        REQUIRE(controller.apply_settings(running.settings_revision, settings).status == ModuleStatus::ok);
        REQUIRE(wait_for([&] {
            const auto saved = load_audio_settings(providers.audio_settings);
            return saved && saved->monitor.volume_percent == 31U && saved->monitor.muted;
        }));
        REQUIRE(controller.set_monitor_level(47U, true).status == ModuleStatus::ok);
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
    }
    {
        OperatorController restored(providers);
        REQUIRE(wait_for([&] { return restored.snapshot_after(0U)->ale_route_active; }));
        const auto view = restored.snapshot_after(0U);
        const auto audio = restored.audio_snapshot_after(0U);
        const auto radio_view = restored.radio_snapshot_after(0U);
        const auto station_view = restored.station_snapshot_after(0U);
        REQUIRE(radio_view);
        REQUIRE(station_view);
        CHECK(view->station == station);
        CHECK(view->replay_station == station);
        CHECK(audio->monitor.volume_percent == 47U);
        CHECK(audio->monitor.muted);
        CHECK(audio->action(AudioPanelAction::monitor).available);
        CHECK_FALSE(audio->playback);
        CHECK(audio->rx_software_level.applied_level == 7200U);
        CHECK(audio->tx_software_level.applied_level == 9100U);
        CHECK(radio_view->setup == radio);
        CHECK(radio_view->state == RadioPanelState::disconnected);
        CHECK_FALSE(radio_view->requested_hz);
        CHECK_FALSE(radio_view->confirmed_hz);
        REQUIRE(station_view->plan.channels.size() == 1U);
        CHECK(station_view->plan.channels.front().frequency_hz == 7102000U);
        CHECK(station_view->scan == StationScanPhase::stopped);
        CHECK(station_view->transmit_armed);
        restored.request_close();
        REQUIRE(wait_for([&] { return restored.close_ready(); }));
    }
}

TEST_CASE("A corrupt authoritative station record stays visible and repairs with TX and answer off", "[standalone-terminal][standalone-st04][station-load-failure]")
{
    const modem_system_test::ScratchDirectory directory{"corrupt station record"};
    const OperatorProviders providers{.audio = {},
                                      .ale = {},
                                      .station_plan = directory.path() / "old-plan.conf",
                                      .station_settings = directory.path() / "old-station.conf",
                                      .answer_policy = directory.path() / "old-answer.conf",
                                      .tx_permission = directory.path() / "old-tx.conf",
                                      .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
                                      .station_record = directory.path() / "station.conf"};
    REQUIRE(save_answer_policy(providers.answer_policy, {true}).is_ok());
    REQUIRE(save_tx_permission(providers.tx_permission, {true}).is_ok());
    const std::string broken{"modem-terminal station-settings v1\npartial"};
    {
        std::ofstream file{providers.station_record};
        file << broken;
    }
    {
        OperatorController controller{providers};
        REQUIRE(wait_for(
            [&]
            {
                const auto view = controller.station_snapshot_after(0U);
                return view && view->plan_persistence.phase != StationPlanPhase::unavailable;
            }));
        const auto view = controller.station_snapshot_after(0U);
        REQUIRE(view);
        CHECK(view->plan_persistence.phase == StationPlanPhase::failed);
        CHECK(view->plan_persistence.detail.find("could not be loaded") != std::string::npos);
        CHECK_FALSE(view->transmit_armed);
        CHECK_FALSE(controller.saved_answer_policy().auto_answer);
        CHECK_FALSE(controller.answer_policy_fault().empty());
        {
            const std::ifstream file{providers.station_record};
            CHECK(std::string{std::istreambuf_iterator<char>{file.rdbuf()}, {}} == broken);
        }

        REQUIRE(controller.apply_settings(StationDraft{"Recovered station", "KG7HF", {}}).applied);
        const StationPlanDraft plan{.channels = {{"ch1", "40 m", 7102000U, true}}, .groups = {{"hfn", "HFN", {"ch1"}, 1200U, true, true}}, .selected_group_id = "hfn", .parked_vfo_b_hz = {}};
        REQUIRE(controller.configure_channels(plan).status == ModuleStatus::ok);
        REQUIRE(wait_for(
            [&]
            {
                const auto saved = controller.station_snapshot_after(0U);
                return saved && saved->plan_persistence.phase == StationPlanPhase::saved;
            }));
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
    }
    OperatorController restored{providers};
    REQUIRE(wait_for(
        [&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::loaded;
        }));
    CHECK_FALSE(restored.station_snapshot_after(0U)->transmit_armed);
    CHECK_FALSE(restored.saved_answer_policy().auto_answer);
    CHECK(restored.answer_policy_fault().empty());
}

TEST_CASE("Channel plan Apply survives immediate Close and confirms durable restart", "[standalone-terminal][standalone-st04]")
{
    const modem_system_test::ScratchDirectory directory{"checked channel plan"};
    const OperatorProviders providers{.audio = {},
                                      .ale = {},
                                      .station_plan = directory.path() / "ale-channel-plan.conf",
                                      .station_settings = directory.path() / "ale-station.conf",
                                      .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
                                      .station_record = directory.path() / "ale-station-settings.conf"};
    const StationPlanDraft plan{
        .channels = {{"ch2", "Shared label", 10145501U, false}, {"ch1", "Shared label", 7102000U, true}},
        .groups = {{"hfn", "HFN", {"ch1"}, 1200U, true, false},
                   {"hfl", "HFL", {"ch1", "ch2"}, 1700U, false, true},
                   {"spare", "Spare", {}, 2300U, false, false}},
        .selected_group_id = "hfl", .parked_vfo_b_hz = 14109000U};
    auto park_outside_selected_group = plan;
    park_outside_selected_group.channels.push_back({"park", "Park channel", 18106000U, false});
    park_outside_selected_group.groups[1].channel_ids.push_back("park");
    park_outside_selected_group.selected_group_id = "hfn";
    park_outside_selected_group.parked_vfo_b_hz = 18106000U;
    // The one authoritative file of the station's settings.
    const auto read_file = [&]
    {
        const std::ifstream file{providers.station_record, std::ios::binary};
        REQUIRE(file);
        return std::string{std::istreambuf_iterator<char>{file.rdbuf()}, std::istreambuf_iterator<char>{}};
    };

    {
        OperatorController controller{providers};
        REQUIRE(wait_for([&]
        {
            const auto view = controller.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::missing;
        }));
        const auto refused = controller.configure_channels(plan);
        CHECK(refused.status == ModuleStatus::invalid);
        CHECK(refused.detail.find("Save your own address") != std::string::npos);
        CHECK_FALSE(std::filesystem::exists(providers.station_record));

        REQUIRE(controller.apply_settings(StationDraft{"Test station", "ABC", {}}).applied);
        REQUIRE(controller.configure_channels(plan).status == ModuleStatus::ok);
        // Do not wait for the plan snapshot or the file before Close.
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
        const auto saved = controller.station_snapshot_after(0U);
        REQUIRE(saved);
        CHECK(saved->plan_persistence.phase == StationPlanPhase::saved);
        CHECK(saved->scan == StationScanPhase::stopped);
        CHECK(saved->transmit_armed);
    }
    const auto durable = read_file();
    {
        OperatorController restored{providers};
        REQUIRE(wait_for([&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::loaded;
        }));
        const auto loaded = restored.station_snapshot_after(0U);
        CHECK(loaded->plan == plan);
        CHECK(loaded->scan == StationScanPhase::stopped);
        CHECK(loaded->transmit_armed);

        auto rejected = plan;
        rejected.channels[1].frequency_hz = 7U;
        REQUIRE(restored.configure_channels(rejected).status == ModuleStatus::ok);
        REQUIRE(wait_for([&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::failed;
        }));
        const auto held = restored.station_snapshot_after(0U);
        CHECK(held->plan_persistence.detail.find("frequencies") != std::string::npos);
        CHECK(held->plan == plan);
        CHECK(read_file() == durable);

        rejected = plan;
        rejected.groups[1].channel_ids.push_back("unknown");
        REQUIRE(restored.configure_channels(rejected).status == ModuleStatus::ok);
        REQUIRE(wait_for([&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::failed;
        }));
        CHECK(restored.station_snapshot_after(0U)->plan == plan);
        CHECK(read_file() == durable);

        REQUIRE(restored.configure_channels(park_outside_selected_group).status == ModuleStatus::ok);
        restored.request_close();
        REQUIRE(wait_for([&] { return restored.close_ready(); }));
        REQUIRE(restored.station_snapshot_after(0U)->plan_persistence.phase == StationPlanPhase::saved);
    }
    const auto parked_bytes = read_file();
    {
        OperatorController restored{providers};
        REQUIRE(wait_for([&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::loaded;
        }));
        REQUIRE(restored.station_snapshot_after(0U)->plan == park_outside_selected_group);
        // Selecting HFL includes 18.106 MHz for scanning even with its TX off.
        auto conflicting_group = park_outside_selected_group;
        conflicting_group.selected_group_id = "hfl";
        REQUIRE(restored.configure_channels(conflicting_group).status == ModuleStatus::ok);
        REQUIRE(wait_for([&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::failed;
        }));
        const auto held = restored.station_snapshot_after(0U);
        CHECK(held->plan_persistence.detail.find("selected scan group") != std::string::npos);
        CHECK(held->plan == park_outside_selected_group);
        CHECK(read_file() == parked_bytes);
    }
}

TEST_CASE("A channel plan saved by an earlier version is read once and never rewritten", "[standalone-terminal][standalone-st04]")
{
    const modem_system_test::ScratchDirectory directory{"earlier channel plan"};
    const auto plan_path = directory.path() / "ale-channel-plan.conf";
    // Each scenario starts with no authoritative file, so the earlier file is the one read.
    const auto providers_for = [&](const char* record)
    {
        return OperatorProviders{.audio = {},
                                 .ale = {},
                                 .station_plan = plan_path,
                                 .station_settings = directory.path() / "ale-station.conf",
                                 .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
                                 .station_record = directory.path() / record};
    };
    const auto read_plan = [&]
    {
        const std::ifstream file{plan_path, std::ios::binary};
        REQUIRE(file);
        return std::string{std::istreambuf_iterator<char>{file.rdbuf()}, std::istreambuf_iterator<char>{}};
    };

    // An earlier v4 preview stored its manual coupler options with the plan.
    // Loading it must preserve VFO parking without opting Radio into automatic tuning.
    modem_app::AleStationProfile earlier{};
    earlier.name = "Earlier";
    earlier.own_address = "ABC";
    earlier.source_kind = modem_app::AleSourceKind::live;
    earlier.channels = {{"ch1", "Fixture", 7102000U, modem_app::AleChannelMode::usb, true, true}};
    earlier.scan_lists = {{"scan", "Station scan", {"ch1"}, 1350U}};
    earlier.selected_scan_list_id = "scan";
    earlier.radio_policy = modem_app::AleRadioOperatingPolicy{.parked_vfo_b_hz = 14109000U};
    earlier.radio_policy->use_tuner_for_tx = true;
    earlier.radio_policy->tune_hold_ms = 7000U;
    REQUIRE(modem_app::save_ale_station_profile(plan_path, earlier).is_ok());
    auto earlier_bytes = read_plan();
    {
        OperatorController restored{providers_for("one.conf")};
        REQUIRE(wait_for(
            [&]
            {
                const auto view = restored.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::loaded;
            }));
        const auto loaded = restored.station_snapshot_after(0U);
        CHECK(loaded->plan_persistence.detail.find("Radio settings") != std::string::npos);
        CHECK(loaded->plan.parked_vfo_b_hz == std::optional<std::uint64_t>{14109000U});
        REQUIRE(restored.radio_snapshot_after(0U));
        CHECK_FALSE(restored.radio_snapshot_after(0U)->setup.tuner_control);
        CHECK(loaded->scan == StationScanPhase::stopped);
        CHECK(loaded->transmit_armed);
        CHECK(read_plan() == earlier_bytes);
    }

    // The deployed single-list format held the channel TX bit in the catalog
    // and no group policy. Preserve its association, dwell and eligibility.
    modem_app::AleStationProfile legacy{};
    legacy.name = "Legacy";
    legacy.own_address = "ABC";
    legacy.source_kind = modem_app::AleSourceKind::live;
    legacy.channels = {{"ch7", "Legacy channel", 10145501U, modem_app::AleChannelMode::usb, true, true}};
    legacy.scan_lists = {{"scan", "Station scan", {"ch7"}, 1350U}};
    legacy.selected_scan_list_id = "scan";
    REQUIRE(modem_app::save_ale_station_profile(plan_path, legacy).is_ok());
    const auto legacy_bytes = read_plan();
    REQUIRE(legacy_bytes.find("version=1\n") != std::string::npos);
    {
        OperatorController restored{providers_for("two.conf")};
        REQUIRE(wait_for([&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::loaded;
        }));
        const auto loaded = restored.station_snapshot_after(0U);
        const StationPlanDraft expected{
            .channels = {{"ch7", "Legacy channel", 10145501U, true}},
            .groups = {{"scan", "Station scan", {"ch7"}, 1350U, true, true}},
            .selected_group_id = "scan", .parked_vfo_b_hz = {}};
        CHECK(loaded->plan == expected);
        CHECK(loaded->scan == StationScanPhase::stopped);
        CHECK(loaded->transmit_armed);
        CHECK(read_plan() == legacy_bytes);
    }

    legacy.channels.front().receive_permitted = false;
    REQUIRE(modem_app::save_ale_station_profile(plan_path, legacy).is_ok());
    const auto restricted = read_plan();
    {
        OperatorController restored{providers_for("three.conf")};
        REQUIRE(wait_for([&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::failed;
        }));
        const auto loaded = restored.station_snapshot_after(0U);
        CHECK(loaded->plan_persistence.detail.find("Receive-disabled") != std::string::npos);
        CHECK(loaded->plan.channels.empty());
        CHECK(read_plan() == restricted);
    }

    const std::string malformed = "bad plan bytes\n";
    {
        std::ofstream file{plan_path, std::ios::binary | std::ios::trunc};
        REQUIRE(file);
        file << malformed;
    }
    OperatorController malformed_restart{providers_for("four.conf")};
    REQUIRE(wait_for([&]
    {
        const auto view = malformed_restart.station_snapshot_after(0U);
        return view && view->plan_persistence.phase == StationPlanPhase::failed;
    }));
    const auto shown = malformed_restart.station_snapshot_after(0U);
    CHECK(shown->plan_persistence.detail.find("could not be loaded") != std::string::npos);
    CHECK(shown->plan.channels.empty());
    CHECK(read_plan() == malformed);
}

TEST_CASE("Once the station holds a record it is the source of identity, TX and answer, and the earlier files are never written", "[standalone-terminal][standalone-st04]")
{
    const modem_system_test::ScratchDirectory directory{"station record source"};
    const auto earlier_tx = directory.path() / "tx-permission-v1.conf";
    const auto earlier_answer = directory.path() / "answer-policy-v1.conf";
    const auto earlier_station = directory.path() / "ale-station.conf";
    const OperatorProviders providers{.audio = {},
                                      .ale = {},
                                      .station_plan = directory.path() / "ale-channel-plan.conf",
                                      .station_settings = earlier_station,
                                      .answer_policy = earlier_answer,
                                      .tx_permission = earlier_tx,
                                      .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
                                      .station_record = directory.path() / "ale-station-settings.conf"};
    const StationPlanDraft plan{.channels = {{"ch1", "Fixture", 7102000U, true}}, .groups = {{"scan", "Station scan", {"ch1"}, 1200U, true, true}}, .selected_group_id = "scan", .parked_vfo_b_hz = {}};
    const auto bytes_of = [](const std::filesystem::path& path)
    {
        const std::ifstream file{path, std::ios::binary};
        return std::string{std::istreambuf_iterator<char>{file.rdbuf()}, std::istreambuf_iterator<char>{}};
    };

    {
        OperatorController controller{providers};
        REQUIRE(wait_for(
            [&]
            {
                const auto view = controller.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::missing;
            }));
        // With no record the earlier files are where the preferences are kept.
        REQUIRE(controller.apply_settings(StationDraft{"First", "ABC", {}}).applied);
        REQUIRE(controller.configure_channels(plan).status == ModuleStatus::ok);
        REQUIRE(wait_for(
            [&]
            {
                const auto view = controller.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::saved;
            }));
        // The record now exists. These changes are saved to it, not to the earlier files.
        REQUIRE(controller.set_transmit_enabled(false).status == ModuleStatus::ok);
        REQUIRE(controller.apply_answer_policy(AnswerPolicyDraft{false}).applied);
        REQUIRE(wait_for(
            [&]
            {
                const auto view = controller.station_snapshot_after(0U);
                return view && !view->transmit_armed;
            }));
        // An identity change waits for the station to be idle.
        bool identity_admitted = false;
        REQUIRE(wait_for(
            [&]
            {
                identity_admitted = identity_admitted || controller.apply_settings(StationDraft{"Second", "XYZ", {}}).applied;
                return identity_admitted;
            }));
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
    }

    // Earlier files that disagree with the record: written by the test after the run.
    REQUIRE(save_tx_permission(earlier_tx, {true}).is_ok());
    REQUIRE(save_answer_policy(earlier_answer, AnswerPolicyDraft{true}).is_ok());
    REQUIRE(save_station_draft(earlier_station, StationDraft{"Old", "OLD", {}}).is_ok());
    const auto tx_bytes = bytes_of(earlier_tx);
    const auto answer_bytes = bytes_of(earlier_answer);
    const auto station_bytes = bytes_of(earlier_station);
    {
        OperatorController restored{providers};
        REQUIRE(wait_for(
            [&]
            {
                const auto view = restored.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::loaded;
            }));
        const auto view = restored.snapshot_after(0U);
        const auto station = restored.station_snapshot_after(0U);
        REQUIRE(view);
        CHECK(view->station.own_address == "XYZ");
        CHECK(view->station.profile_name == "Second");
        CHECK_FALSE(restored.saved_answer_policy().auto_answer);
        CHECK(restored.answer_policy_fault().empty());
        CHECK_FALSE(station->transmit_armed);
        CHECK(station->transmit_permission_fault.empty());
        CHECK(station->plan == plan);
        // Editing the plan keeps the profile and the address the record holds.
        auto edited = plan;
        edited.groups.front().dwell_ms = 1700U;
        // The edit is admitted once; the station may need a moment before it takes one.
        bool edit_admitted = false;
        REQUIRE(wait_for(
            [&]
            {
                edit_admitted = edit_admitted || restored.configure_channels(edited).status == ModuleStatus::ok;
                return edit_admitted;
            }));
        REQUIRE(wait_for(
            [&]
            {
                const auto view = restored.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::saved;
            }));
        CHECK(restored.station_snapshot_after(0U)->plan == edited);
        CHECK(restored.snapshot_after(0U)->station.profile_name == "Second");
        CHECK(restored.snapshot_after(0U)->station.own_address == "XYZ");
        // A toggle after the restart is saved to the record; the earlier files stay as they were.
        REQUIRE(restored.set_transmit_enabled(true).status == ModuleStatus::ok);
        REQUIRE(wait_for([&] { return restored.station_snapshot_after(0U)->transmit_armed; }));
        restored.request_close();
        REQUIRE(wait_for([&] { return restored.close_ready(); }));
    }
    CHECK(bytes_of(earlier_tx) == tx_bytes);
    CHECK(bytes_of(earlier_answer) == answer_bytes);
    CHECK(bytes_of(earlier_station) == station_bytes);
    {
        OperatorController again{providers};
        REQUIRE(wait_for(
            [&]
            {
                const auto view = again.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::loaded;
            }));
        CHECK(again.station_snapshot_after(0U)->transmit_armed);
        CHECK_FALSE(again.saved_answer_policy().auto_answer);
        CHECK(again.snapshot_after(0U)->station.own_address == "XYZ");
        CHECK(again.snapshot_after(0U)->station.profile_name == "Second");
        CHECK(again.station_snapshot_after(0U)->plan.groups.front().dwell_ms == 1700U);
        again.request_close();
        REQUIRE(wait_for([&] { return again.close_ready(); }));
    }
}

TEST_CASE("A remembered Disable TX from an earlier file survives into the first record", "[standalone-terminal][standalone-st04]")
{
    const modem_system_test::ScratchDirectory directory{"remembered disable"};
    const auto earlier_tx = directory.path() / "tx-permission-v1.conf";
    const OperatorProviders providers{.audio = {},
                                      .ale = {},
                                      .station_plan = directory.path() / "ale-channel-plan.conf",
                                      .station_settings = directory.path() / "ale-station.conf",
                                      .tx_permission = earlier_tx,
                                      .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
                                      .station_record = directory.path() / "ale-station-settings.conf"};
    const StationPlanDraft plan{.channels = {{"ch1", "Fixture", 7102000U, true}}, .groups = {{"scan", "Station scan", {"ch1"}, 1200U, true, true}}, .selected_group_id = "scan", .parked_vfo_b_hz = {}};
    // Nothing is saved but a remembered Disable TX; there is no identity and no record.
    REQUIRE(save_tx_permission(earlier_tx, {false}).is_ok());
    {
        OperatorController controller{providers};
        REQUIRE(wait_for(
            [&]
            {
                const auto view = controller.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::missing;
            }));
        CHECK_FALSE(controller.station_snapshot_after(0U)->transmit_armed);
        REQUIRE(controller.apply_settings(StationDraft{"First", "ABC", {}}).applied);
        REQUIRE(controller.configure_channels(plan).status == ModuleStatus::ok);
        REQUIRE(wait_for(
            [&]
            {
                const auto view = controller.station_snapshot_after(0U);
                return view && view->plan_persistence.phase == StationPlanPhase::saved;
            }));
        CHECK_FALSE(controller.station_snapshot_after(0U)->transmit_armed);
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
    }
    // The earlier file now says TX is on. The record, which took the remembered disable, says off.
    REQUIRE(save_tx_permission(earlier_tx, {true}).is_ok());
    OperatorController restored{providers};
    REQUIRE(wait_for(
        [&]
        {
            const auto view = restored.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::loaded;
        }));
    CHECK_FALSE(restored.station_snapshot_after(0U)->transmit_armed);
    CHECK(restored.station_snapshot_after(0U)->transmit_permission_fault.empty());
}

TEST_CASE("Valid legacy answer-off without an identity keeps TX on and remains first use", "[standalone-terminal][standalone-st04][station-load-failure]")
{
    const modem_system_test::ScratchDirectory directory{"remembered answer off"};
    const OperatorProviders providers{.audio = {},
                                      .ale = {},
                                      .station_plan = directory.path() / "plan.conf",
                                      .station_settings = directory.path() / "identity.conf",
                                      .answer_policy = directory.path() / "answer.conf",
                                      .tx_permission = directory.path() / "tx.conf",
                                      .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
                                      .station_record = directory.path() / "record.conf"};
    REQUIRE(save_answer_policy(providers.answer_policy, {false}).is_ok());
    REQUIRE(save_tx_permission(providers.tx_permission, {true}).is_ok());
    OperatorController controller{providers};
    REQUIRE(wait_for(
        [&]
        {
            const auto view = controller.station_snapshot_after(0U);
            return view && view->plan_persistence.phase == StationPlanPhase::missing && view->transmit_armed;
        }));
    CHECK_FALSE(controller.saved_answer_policy().auto_answer);
    CHECK(controller.answer_policy_fault().empty());
    CHECK(controller.station_snapshot_after(0U)->transmit_permission_fault.empty());
    CHECK_FALSE(std::filesystem::exists(providers.station_record));
}

TEST_CASE("Malformed saved station and radio preferences remain visible during live capture", "[standalone-terminal][operator-preferences]")
{
    const modem_system_test::ScratchDirectory directory{"invalid operator preferences"};
    const OperatorProviders providers{.audio = {},
                                      .ale = std::filesystem::current_path() / TERMINAL_ALE_LIBRARY,
                                      .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                      .audio_settings = directory.path() / "audio.conf",
                                      .radio = directory.path() / "radio provider placeholder",
                                      .station_settings = directory.path() / "ale-station.conf",
                                      .radio_settings = directory.path() / "radio.conf",
                                      .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY};
    AudioEndpointSelection capture{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = capture};
    REQUIRE(save_audio_settings(providers.audio_settings, settings) == ModuleStatus::ok);
    constexpr std::string_view malformed = "malformed settings";
    for (const auto& path : {providers.station_settings, providers.radio_settings})
    {
        std::ofstream file(path, std::ios::binary);
        file << malformed;
        REQUIRE(file.good());
    }

    OperatorController controller(providers);
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->input.meter.has_value(); }));
    const auto initial = controller.snapshot_after(0U);
    CHECK(initial->station.own_address.empty());
    CHECK_FALSE(initial->ale_route_active);
    CHECK_FALSE(initial->station_settings_warning.empty());
    const auto radio = controller.radio_snapshot_after(0U);
    REQUIRE(radio);
    CHECK(radio->state == RadioPanelState::disconnected);
    CHECK(radio->setup.device.empty());
    CHECK_FALSE(radio->action(RadioPanelAction::connect).available);
    CHECK_FALSE(radio->status.empty());

    for (const auto& path : {providers.station_settings, providers.radio_settings})
    {
        std::ifstream file(path, std::ios::binary);
        std::string stored;
        REQUIRE(std::getline(file, stored));
        CHECK(stored == malformed);
    }
    REQUIRE(controller.apply_settings(StationDraft{"Recovered station", "ABC", {}}).applied);
    REQUIRE(controller.radio_commands().apply_setup({.model_id = "icom-ic9100", .device = "fake-civ-radio"}).applied);
    REQUIRE(wait_for([&] { return controller.snapshot_after(0U)->ale_route_active; }));
    CHECK(controller.snapshot_after(0U)->station_settings_warning.empty());
    CHECK(controller.radio_snapshot_after(0U)->status.empty());
}

TEST_CASE("Saved ALE operator tools restore exact drafts without starting station operations", "[standalone-terminal][operator-tools]")
{
    const modem_system_test::ScratchDirectory directory{"ALE operator tools"};
    const auto contact_path = directory.path() / "nested" / "ale-contacts.conf";
    const auto preset_path = directory.path() / "nested" / "ale-amd-presets.conf";
    const OperatorProviders providers{
        .audio = {}, .ale = {}, .contact_directory = contact_path, .amd_presets = preset_path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY};
    const std::vector<AleContact> contacts{{"K7ABC", "Station A"}, {"N0CALL", ""}};
    const std::vector<AmdPreset> presets{{"Report", "  QSL 59 @ "}, {"Ready", "READY"}};
    {
        OperatorController controller(providers);
        const auto empty = controller.ale_operator_tools();
        CHECK(empty.contacts.empty());
        CHECK(empty.presets.empty());
        CHECK(empty.contact_warning.empty());
        CHECK(empty.preset_warning.empty());
        REQUIRE(controller.apply_contacts(contacts).applied);
        REQUIRE(controller.apply_amd_presets(presets).applied);
        CHECK_FALSE(controller.apply_contacts({{"K7ABC", "First"}, {"K7ABC", "Duplicate"}}).applied);
        CHECK_FALSE(controller.apply_amd_presets({{"Invalid", "lowercase"}}).applied);
        CHECK(controller.ale_operator_tools().contacts == contacts);
        CHECK(controller.ale_operator_tools().presets == presets);
    }
    {
        OperatorController restarted(providers);
        const auto restored = restarted.ale_operator_tools();
        CHECK(restored.contacts == contacts);
        CHECK(restored.presets == presets);
        const auto snapshot = restarted.snapshot_after(0U);
        REQUIRE(snapshot);
        CHECK(snapshot->providers == ProviderState::none);
        CHECK(snapshot->phase == OperatorPhase::idle);
        CHECK_FALSE(snapshot->session);
        REQUIRE(restarted.apply_contacts({}).applied);
        REQUIRE(restarted.apply_amd_presets({}).applied);
    }
    {
        OperatorController restarted(providers);
        CHECK(restarted.ale_operator_tools().contacts.empty());
        CHECK(restarted.ale_operator_tools().presets.empty());
    }

    constexpr std::string_view malformed = "malformed ALE contact file";
    {
        std::ofstream file(contact_path, std::ios::binary);
        file << malformed;
        REQUIRE(file.good());
    }
    REQUIRE(save_amd_presets(preset_path, presets).is_ok());
    OperatorController repaired(providers);
    const auto damaged = repaired.ale_operator_tools();
    CHECK(damaged.contacts.empty());
    CHECK_FALSE(damaged.contact_warning.empty());
    CHECK(damaged.presets == presets);
    CHECK(damaged.preset_warning.empty());
    {
        std::ifstream file(contact_path, std::ios::binary);
        std::string stored;
        REQUIRE(std::getline(file, stored));
        CHECK(stored == malformed);
    }
    REQUIRE(repaired.apply_contacts(contacts).applied);
    CHECK(repaired.ale_operator_tools().contact_warning.empty());
}

TEST_CASE("Real operator replay keeps captured identity through Apply and closes a queued replay", "[standalone-terminal][standalone-st04]")
{
    const auto wav = fixture("TERMINAL_ST04_WAV");
    const auto package = std::filesystem::current_path();
    OperatorController controller({package / TERMINAL_FILE_AUDIO_LIBRARY, package / TERMINAL_ALE_LIBRARY}, 0ms);
    const auto initial = controller.snapshot_after(0U);
    REQUIRE(initial);
    CHECK(initial->providers == ProviderState::none);
    CHECK(initial->activity().empty());
    CHECK(initial->action(OperatorAction::open_replay).available);
    CHECK(initial->action(OperatorAction::settings).available);
    CHECK_FALSE(controller.apply_settings(StationDraft{"Local RX", "ABC-1", {}}).applied);
    REQUIRE(controller.apply_settings(StationDraft{"Local RX", "ABC", 7102000U}).applied);
    REQUIRE(controller.open_file(wav).status == ModuleStatus::ok);
    const auto selected = controller.audio_snapshot_after(0U);
    REQUIRE(selected);
    CHECK(selected->file_path == wav);
    CHECK(selected->input.phase == AudioStreamPhase::stopped);
    CHECK_FALSE(selected->input.actual_format);
    CHECK(selected->action(AudioPanelAction::start).available);
    REQUIRE(controller.start().status == ModuleStatus::ok);

    std::optional<OperatorSnapshot> finished;
    REQUIRE(wait_for(
        [&]
        {
            auto snapshot = controller.snapshot_after(0U);
            if (snapshot && snapshot->phase == OperatorPhase::completed)
            {
                finished = std::move(snapshot);
            }
            return finished.has_value();
        }));
    REQUIRE(finished->replay_station);
    CHECK(finished->providers == ProviderState::none);
    CHECK(finished->replay_station->own_address == "ABC");
    CHECK(finished->processed_frames == 912000U);
    CHECK(finished->dropped_observations == 0U);
    REQUIRE(finished->activity().size() == 1U);
    const auto& call = finished->activity().front();
    CHECK(call.kind == AleRxObservationKind::call);
    CHECK(std::string_view{call.origin_address.data()} == "KG7HF");
    CHECK(std::string_view{call.destination_address.data()} == "ABC");
    CHECK(call.sample_index == 899712U);
    REQUIRE(call.frame);
    REQUIRE(call.frame->local_quality);
    // 46 since the core keeps the call's first word after quiet (modem-core-full#267); it was 45.
    CHECK(call.frame->local_quality->word_count == 46U);

    // The real decoded call reaches the reporting host and never becomes a
    // report: only soundings preview. With no network provider in this
    // package, nothing could send, and the tab says so.
    const auto reporting = controller.reporting_snapshot_after(0U);
    REQUIRE(reporting);
    CHECK(reporting->rows.empty());
    CHECK_FALSE(reporting->transport_loaded);
    CHECK_FALSE(reporting->can_send_one);
    CHECK(reporting->send_reason == "The network provider is not part of this package.");

    const auto audio = controller.audio_snapshot_after(0U);
    REQUIRE(audio);
    CHECK(audio->input.phase == AudioStreamPhase::eof);
    CHECK(audio->original_file_format == replay_pcm16_format);
    CHECK(audio->total_file_frames == 912000U);
    CHECK(audio->input.next_frame == 912000U);
    CHECK(audio->input.delivered_frames == 912000U);
    REQUIRE(audio->subscribers.size() == 1U);
    CHECK(audio->subscribers.front().delivered_frames == 912000U);

    REQUIRE(controller.apply_settings(StationDraft{"Next RX", "W1XYZ", {}}).applied);
    const auto updated = controller.snapshot_after(finished->revision);
    REQUIRE(updated);
    REQUIRE(updated->replay_station);
    CHECK(updated->station.own_address == "W1XYZ");
    CHECK(updated->replay_station->own_address == "ABC");
    REQUIRE(updated->activity().size() == 1U);
    CHECK(std::string_view{updated->activity().front().own_address.data()} == "ABC");

    REQUIRE(controller.open_replay(wav) == ModuleStatus::ok);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
    const auto closed = controller.snapshot_after(0U);
    REQUIRE(closed);
    CHECK(closed->providers == ProviderState::none);
    CHECK_FALSE(closed->action(OperatorAction::open_replay).available);
}

TEST_CASE("The operator logs real ALE observations once and restores file logging off", "[standalone-terminal][standalone-st04]")
{
    const auto wav = fixture("TERMINAL_ST04_WAV");
    const auto package = std::filesystem::current_path();
    const modem_system_test::ScratchDirectory directory{"operator logging"};
    const auto destination = directory.path() / "events.jsonl";
    const OperatorProviders providers{
        .audio = package / TERMINAL_FILE_AUDIO_LIBRARY,
        .ale = package / TERMINAL_ALE_LIBRARY,
        .logging = TERMINAL_LOGGING_TEST_LIBRARY,
        .logging_settings = directory.path() / "logging.conf",
        .reception_logs_directory = directory.path() / "Logs",
        .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
    };
    {
        OperatorController controller(providers, 0ms);
        REQUIRE(wait_for([&] { return controller.logging_snapshot_after(0U)->can_apply; }));
        CHECK_FALSE(std::filesystem::exists(destination));
        const LoggingSettingsDraft draft{.category = ::modem::common::DiagnosticCategory::session,
                                         .file_enabled = true, .path = destination};
        REQUIRE(controller.apply_logging_settings(draft).applied);
        REQUIRE(wait_for([&] { return controller.logging_snapshot_after(0U)->file_active; }));
        REQUIRE(controller.apply_settings(StationDraft{"Local RX", "ABC", {}}).applied);
        REQUIRE(controller.open_replay(wav) == ModuleStatus::ok);
        REQUIRE(wait_for([&] { return controller.snapshot_after(0U)->phase == OperatorPhase::completed; }));
        REQUIRE(wait_for([&]
        {
            const auto snapshot = controller.logging_snapshot_after(0U);
            return snapshot->written == 1U && std::ranges::any_of(snapshot->records, [](const auto& row)
                { return row.message_id == ale_log_call_id; });
        }));
        const auto view = controller.logging_snapshot_after(0U);
        const auto decoded = controller.snapshot_after(0U);
        REQUIRE(decoded->activity().size() == 1U);
        const auto is_call = [](const auto& row) { return row.message_id == ale_log_call_id; };
        REQUIRE(std::ranges::count_if(view->records, is_call) == 1);
        const auto call = std::ranges::find_if(view->records, is_call);
        CHECK(call->session == decoded->activity().front().session.session);
        CHECK(decoded->reception_log.written == 0U);
        CHECK(call->sample_position_valid);
        CHECK(call->sample_position == 899712U);
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
        CHECK(controller.logging_snapshot_after(0U)->written == 1U);
    }
    std::ifstream lines(destination, std::ios::binary);
    std::string first;
    REQUIRE(std::getline(lines, first));
    CHECK(first.find("\"sample\":899712") != std::string::npos);
    std::string extra;
    CHECK_FALSE(std::getline(lines, extra));
    lines.close();

    OperatorController restored(providers);
    REQUIRE(wait_for([&] { return restored.logging_snapshot_after(0U)->can_apply; }));
    const auto logging = restored.logging_snapshot_after(0U);
    CHECK(logging->settings.path == destination);
    CHECK(logging->settings.category == ::modem::common::DiagnosticCategory::session);
    CHECK_FALSE(logging->settings.file_enabled);
    CHECK_FALSE(logging->file_active);
    CHECK(logging->written == 0U);
    restored.request_close();
    REQUIRE(wait_for([&] { return restored.close_ready(); }));
}

TEST_CASE("Local quality follows the actual live ALE route and survives capture replacement", "[standalone-terminal][standalone-st04][local-lqa-live]")
{
    const auto wav = fixture("TERMINAL_ST04_WAV").string();
    const ScopedEnvironment capture_fixture{"TERMINAL_ST07B_CAPTURE_WAV", wav.c_str()};
    const ScopedEnvironment paced_capture{"TERMINAL_ST07B_PACED_CAPTURE_WAV", "1"};
    const auto package = std::filesystem::current_path();
    const modem_system_test::ScratchDirectory directory{"operator receptions"};
    OperatorController controller(
        {
            .audio = {},
            .ale = package / TERMINAL_ALE_LIBRARY,
            .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
            .radio = TERMINAL_LOCAL_LQA_TEST_RADIO,
            .logging = TERMINAL_LOGGING_TEST_LIBRARY,
            .reception_logs_directory = directory.path() / "Logs",
            .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
        },
        10ms);
    REQUIRE(controller.apply_settings(StationDraft{"Local RX", "ABC", {}}).applied);
    REQUIRE(controller.configure_channels({{{"ch1", "Fixture", 7102000U, false}}, {{"scan", "Station scan", {"ch1"}, 30'000U}}, "scan", {}}).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.station_snapshot_after(0U)->plan.channels.size() == 1U; }));
    auto radio = controller.radio_commands();
    REQUIRE(radio.apply_setup({.model_id = "icom-ic9100", .device = "fake-civ-radio", .civ_address = std::uint8_t{0x7CU},
                              .data_input = {}, .baud = 19200U, .framing = SerialFraming::n81,
                              .flow_control = SerialFlowControl::none, .ptt = PttMethod::cat}).applied);
    REQUIRE(wait_for([&]
    {
        return controller.radio_snapshot_after(0U)->actions[static_cast<std::size_t>(RadioPanelAction::connect)].available;
    }));
    REQUIRE(radio.submit(RadioPanelAction::connect, std::nullopt) == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.radio_snapshot_after(0U)->state == RadioPanelState::receive_confirmed; }));

    AudioEndpointSelection capture{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = capture};
    const auto start_capture = [&]
    {
        REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->apply_settings.available; }));
        REQUIRE(controller.apply_settings(controller.audio_snapshot_after(0U)->settings_revision, settings).status == ModuleStatus::ok);
        REQUIRE(wait_for([&]
        {
            const auto audio = controller.audio_snapshot_after(0U);
            return audio->input.phase == AudioStreamPhase::running && audio->apply_settings.available &&
                controller.station_snapshot_after(0U)->actions[static_cast<std::size_t>(StationAction::scan_start)].available;
        }));
        REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
    };
    const auto wait_for_count = [&](std::uint64_t count)
    {
        const auto reached = wait_for([&]
        {
            const auto history = controller.local_lqa_snapshot_after(0U);
            return history->history.entries.size() == 1U && history->history.entries.front().reception_count == count;
        }, 24s);
        const auto history = *controller.local_lqa_snapshot_after(0U);
        if (!reached)
        {
            const auto station = *controller.station_snapshot_after(0U);
            const auto snapshot = *controller.snapshot_after(0U);
            UNSCOPED_INFO("Wanted " << count << "; entries=" << history.history.entries.size() << " rejected=" << history.history.rejected
                          << "; scan=" << static_cast<unsigned>(station.scan) << " " << station.detail
                          << "; source frames=" << snapshot.processed_frames << " gaps=" << snapshot.ale_source_gap_events);
            for (const auto& observation : snapshot.activity())
            {
                UNSCOPED_INFO("Kind=" << static_cast<unsigned>(observation.kind) << " Hz=" << observation.confirmed_frequency_hz.value_or(0U)
                              << " UTC=" << observation.observed_utc_unix_milliseconds.value_or(0)
                              << " capture=" << observation.capture_tag << " offset=" << observation.sample_index
                              << " local=" << (observation.frame && observation.frame->local_quality ? observation.frame->local_quality->word_count : 0U));
            }
        }
        REQUIRE(reached);
        return history;
    };

    const auto check_qualified_observation = [&](const LocalLqaEntry& entry)
    {
        const auto snapshot = controller.snapshot_after(0U);
        const auto reported = std::ranges::find_if(snapshot->activity(), [&](const AleRxObservation& observation)
        {
            return observation.session == entry.last_session && observation.sequence == entry.last_sequence;
        });
        REQUIRE(reported != snapshot->activity().end());
        REQUIRE(reported->frame);
        REQUIRE(reported->frame->local_quality);
        REQUIRE(reported->confirmed_frequency_hz == entry.key.frequency_hz);
        REQUIRE(reported->observed_utc_unix_milliseconds == entry.last_observed_utc_ms);
        CHECK(entry.word_count == reported->frame->local_quality->word_count);
        CHECK(entry.mean_vote_disagreements == reported->frame->local_quality->mean_vote_disagreements);
    };

    start_capture();
    const auto first = wait_for_count(1U);
    const auto& entry = first.history.entries.front();
    CHECK(std::string_view{entry.key.peer.data()} == "KG7HF");
    CHECK(entry.key.frequency_hz == 7102000U);
    check_qualified_observation(entry);
    CHECK(entry.last_observed_utc_ms > 0);
    const auto source = controller.audio_snapshot_after(0U)->input.source;
    CHECK(entry.last_session == source.session);
    REQUIRE(controller.scan(StationScanAction::stop).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.snapshot_after(0U)->action(OperatorAction::route_ale).available; }));
    const auto route = [&](bool enabled)
    {
        const auto audio = controller.audio_snapshot_after(0U);
        REQUIRE(audio->input.source == source);
        REQUIRE(controller.route_subscriber(source, audio->subscribers.front().id, enabled).status == ModuleStatus::ok);
        REQUIRE(wait_for([&] { return controller.snapshot_after(0U)->ale_route_active == enabled; }));
    };
    route(false);
    route(true);
    const auto reattached = wait_for_count(1U);
    CHECK(reattached.history.entries.front().last_session == entry.last_session);
    CHECK(reattached.history.entries.front().last_sequence == entry.last_sequence);

    auto no_capture = settings;
    no_capture.capture.reset();
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->apply_settings.available; }));
    REQUIRE(controller.apply_settings(controller.audio_snapshot_after(0U)->settings_revision, no_capture).status == ModuleStatus::ok);
    REQUIRE(wait_for([&]
    {
        const auto audio = controller.audio_snapshot_after(0U);
        return !audio->settings.capture && audio->input.phase == AudioStreamPhase::stopped;
    }));
    start_capture();
    const auto restarted = wait_for_count(2U);
    const auto& latest = restarted.history.entries.front();
    CHECK(latest.key == entry.key);
    check_qualified_observation(latest);
    CHECK(latest.last_observed_utc_ms >= entry.last_observed_utc_ms);
    CHECK(latest.last_session != source.session);
    CHECK(latest.last_session == controller.audio_snapshot_after(0U)->input.source.session);
    CHECK_FALSE(controller.local_lqa_snapshot_after(restarted.revision));

    const auto original = [&](const AleRxObservation& observation)
    {
        return observation.session == entry.last_session && observation.sequence == entry.last_sequence;
    };
    const auto before_scan = *controller.snapshot_after(0U);
    REQUIRE(std::ranges::any_of(before_scan.activity(), original));
    REQUIRE(controller.scan(StationScanAction::stop).status == ModuleStatus::ok);
    REQUIRE(wait_for([&]
    {
        return controller.station_snapshot_after(0U)->actions[static_cast<std::size_t>(StationAction::configure_channels)].available;
    }));
    const StationPlanDraft quick_scan{
        .channels = {{"ch1", "Fixture", 7102000U, false}, {"ch2", "Other", 10145500U, false}},
        .groups = {{"scan", "Station scan", {"ch1", "ch2"}, 35U}},
        .selected_group_id = "scan", .parked_vfo_b_hz = {},
    };
    REQUIRE(controller.configure_channels(quick_scan).status == ModuleStatus::ok);
    REQUIRE(wait_for([&]
    {
        const auto station = controller.station_snapshot_after(0U);
        return station->plan.channels.size() == 2U &&
               station->actions[static_cast<std::size_t>(StationAction::scan_start)].available;
    }));
    REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
    REQUIRE(wait_for([&]
    {
        const auto snapshot = controller.snapshot_after(0U);
        const auto& diagnostics = snapshot->source_diagnostics;
        return diagnostics.size() == operator_source_diagnostic_capacity &&
               diagnostics.front().session == latest.last_session && diagnostics.front().sequence > latest.last_sequence + 1U;
    }, 16s));
    const auto after_scan = *controller.snapshot_after(0U);
    CHECK(std::ranges::any_of(after_scan.activity(), original));
    CHECK(after_scan.omitted_activity == 0U);
    CHECK(after_scan.reception_log.written == 2U);
    CHECK(after_scan.reception_log.dropped == 0U);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
    CHECK(controller.local_lqa_snapshot_after(0U)->history.entries.front().reception_count == 2U);
    const auto journal = controller.snapshot_after(0U)->reception_log;
    REQUIRE(journal.written == 2U);
    CHECK(journal.error.empty());
    REQUIRE(std::filesystem::is_regular_file(journal.path));
    CHECK(journal.path.parent_path() == directory.path() / "Logs");

    // Simulate a prior interrupted write after two complete real receptions.
    {
        std::ofstream writer(journal.path, std::ios::binary | std::ios::app);
        writer << R"({"seq":3)";
        REQUIRE(writer.good());
    }
    const auto read_log = [](const std::filesystem::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
    };
    const auto original_log = read_log(journal.path);
    const auto settings_path = directory.path() / "restart-audio.conf";
    REQUIRE(save_audio_settings(settings_path, settings) == ModuleStatus::ok);

    OperatorController restored(
        {
            .audio = {},
            .ale = package / TERMINAL_ALE_LIBRARY,
            .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
            .audio_settings = settings_path,
            .logging = TERMINAL_LOGGING_TEST_LIBRARY,
            .reception_logs_directory = directory.path() / "Logs",
            .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
        },
        10ms);
    REQUIRE(wait_for([&]
    {
        const auto view = restored.snapshot_after(0U);
        return view->live_input && view->phase == OperatorPhase::receiving;
    }));
    const auto restored_view = *restored.snapshot_after(0U);
    REQUIRE(restored_view.activity().size() == 2U);
    REQUIRE(restored_view.restored_activity_count == 2U);
    REQUIRE(restored_view.restored_activity_session);
    CHECK(restored_view.restored_activity_session != restored_view.session);
    CHECK(restored_view.restored_activity_session != entry.last_session);
    CHECK(restored_view.restored_activity_session != latest.last_session);
    CHECK_FALSE(restored_view.reception_restore_warning.empty());
    for (const auto& observation : restored_view.activity())
    {
        CHECK(restored_view.is_saved_reception(observation));
        CHECK(observation.source_kind == AudioSourceKind::device);
        CHECK(observation.kind == AleRxObservationKind::call);
        CHECK(observation.confirmed_frequency_hz == 7102000U);
        CHECK(std::string_view{observation.origin_address.data()} == "KG7HF");
        CHECK(std::string_view{observation.destination_address.data()} == "ABC");
        CHECK_FALSE(observation.frame);
    }
    CHECK(restored_view.activity().front().sequence != restored_view.activity().back().sequence);
    CHECK(restored_view.activity().front().observed_utc_unix_milliseconds == entry.last_observed_utc_ms);
    CHECK(restored_view.activity().back().observed_utc_unix_milliseconds == latest.last_observed_utc_ms);
    CHECK(restored.local_lqa_snapshot_after(0U)->history.entries.empty());
    CHECK(restored.reporting_snapshot_after(0U)->rows.empty());
    restored.request_close();
    REQUIRE(wait_for([&] { return restored.close_ready(); }));
    const auto new_log = restored.snapshot_after(0U)->reception_log;
    REQUIRE(new_log.path != journal.path);
    CHECK(new_log.written == 0U);
    CHECK(new_log.dropped == 0U);
    CHECK(new_log.error.empty());
    CHECK(read_log(journal.path) == original_log);
}

TEST_CASE("Reporting controls remember their own fields across Apply and restart", "[standalone-terminal][standalone-st04]")
{
    const modem_system_test::ScratchDirectory directory{"automatic reporting preferences"};
    const auto path = directory.path() / "reporting.conf";
    const OperatorProviders providers{.audio = {}, .ale = {}, .reporting_settings = path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY};
    const ReportingSettingsDraft identity{"KG7HF", "TEST"};
    {
        OperatorController controller(providers);
        CHECK_FALSE(controller.reporting_snapshot_after(0U)->settings.automatic_send);
        REQUIRE(controller.apply_settings(identity).applied);
        auto stale_identity = identity;
        stale_identity.reporter = "N5PWU";
        REQUIRE(controller.set_automatic_send(true).applied);
        const auto enabled = controller.reporting_snapshot_after(0U);
        REQUIRE(enabled);
        CHECK(enabled->settings == ReportingSettingsDraft{"KG7HF", "TEST", true});
        CHECK_FALSE(enabled->transport_loaded);
        CHECK(enabled->rows.empty());

        REQUIRE(controller.apply_settings(stale_identity).applied);
        const auto saved = load_reporting_settings(path);
        REQUIRE(saved.has_value());
        CHECK(saved.value() == ReportingSettingsDraft{"N5PWU", "TEST", true});
        CHECK(controller.reporting_snapshot_after(0U)->settings == saved.value());

        CHECK_FALSE(controller.apply_settings(ReportingSettingsDraft{"invalid callsign", "TEST"}).applied);
        CHECK(controller.reporting_snapshot_after(0U)->settings == saved.value());
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
    }
    {
        OperatorController restored(providers);
        CHECK(restored.reporting_snapshot_after(0U)->settings == ReportingSettingsDraft{"N5PWU", "TEST", true});
        CHECK(restored.reporting_snapshot_after(0U)->rows.empty());
        REQUIRE(restored.set_automatic_send(false).applied);
        const auto disabled = load_reporting_settings(path);
        REQUIRE(disabled.has_value());
        CHECK(disabled.value() == ReportingSettingsDraft{"N5PWU", "TEST", false});
        restored.request_close();
        REQUIRE(wait_for([&] { return restored.close_ready(); }));
    }
}

TEST_CASE("Auto answer off observes an armed incoming call without replying", "[standalone-terminal][standalone-v103][local-lqa-live]")
{
    // The same live software-peer fixture as the local-quality case: the fake
    // radio confirms receive, the paced fake capture replays the real ION2G
    // call addressed to our own "ABC" - but the plan PERMITS transmission and
    // TX is ARMED, and the preference turns answering off only AFTER the
    // station confirms transmit_armed: the live armed transition through the
    // controller-to-runtime wiring, not a startup default.
    const auto wav = fixture("TERMINAL_ST04_WAV").string();
    const ScopedEnvironment capture_fixture{"TERMINAL_ST07B_CAPTURE_WAV", wav.c_str()};
    const ScopedEnvironment paced_capture{"TERMINAL_ST07B_PACED_CAPTURE_WAV", "1"};
    const auto package = std::filesystem::current_path();
    const modem_system_test::ScratchDirectory directory{"answer policy armed"};
    OperatorController controller(
        {
            .audio = {},
            .ale = package / TERMINAL_ALE_LIBRARY,
            .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
            .radio = TERMINAL_LOCAL_LQA_TEST_RADIO,
            .reception_logs_directory = directory.path() / "Logs",
            .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY,
        },
        10ms);
    REQUIRE(controller.set_transmit_enabled(false).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return !controller.station_snapshot_after(0U)->transmit_armed; }));
    // Keep bounded owned snapshots so a failed CI wait reports what was actually heard.
    const auto setup_started = std::chrono::steady_clock::now();
    std::ostringstream timing;
    const auto mark = [&](const char* name)
    {
        const auto audio = controller.audio_snapshot_after(0U);
        const auto view = controller.snapshot_after(0U);
        const auto station = controller.station_snapshot_after(0U);
        timing << name << " ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - setup_started).count()
               << " next=" << audio->input.next_frame << " input-delivered=" << view->processed_frames
               << " route-delivered=" << (audio->subscribers.empty() ? 0U : audio->subscribers.front().delivered_frames)
               << " gaps=" << view->ale_source_gap_events << " dropped=" << view->ale_dropped_source_frames
               << " overruns=" << audio->input.overrun_events << " discarded=" << audio->input.discarded_frames << " scan=" << static_cast<unsigned>(station->scan)
               << " armed=" << station->transmit_armed << " activity=" << view->activity().size() << '\n';
    };
    REQUIRE(controller.apply_settings(StationDraft{"Local RX", "ABC", {}}).applied);
    REQUIRE(controller.configure_channels({{{"ch1", "Fixture", 7102000U, true}}, {{"scan", "Station scan", {"ch1"}, 30'000U, true, true}}, "scan", {}}).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.station_snapshot_after(0U)->plan.channels.size() == 1U; }));
    auto radio = controller.radio_commands();
    REQUIRE(radio
                .apply_setup({.model_id = "icom-ic9100",
                              .device = "fake-civ-radio",
                              .civ_address = std::uint8_t{0x7CU},
                              .data_input = {},
                              .baud = 19200U,
                              .framing = SerialFraming::n81,
                              .flow_control = SerialFlowControl::none,
                              .ptt = PttMethod::cat})
                .applied);
    REQUIRE(wait_for([&] { return controller.radio_snapshot_after(0U)->actions[static_cast<std::size_t>(RadioPanelAction::connect)].available; }));
    REQUIRE(radio.submit(RadioPanelAction::connect, std::nullopt) == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.radio_snapshot_after(0U)->state == RadioPanelState::receive_confirmed; }));

    AudioEndpointSelection capture{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
    AudioEndpointSelection playback{.format = replay_pcm16_format};
    std::ranges::copy(std::string_view{"0|fake-output"}, playback.device.value.begin());
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = capture, .playback = playback};
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->apply_settings.available; }));
    REQUIRE(controller.apply_settings(controller.audio_snapshot_after(0U)->settings_revision, settings).status == ModuleStatus::ok);
    REQUIRE(wait_for(
        [&]
        {
            const auto audio = controller.audio_snapshot_after(0U);
            return audio->input.phase == AudioStreamPhase::running && controller.station_snapshot_after(0U)->actions[static_cast<std::size_t>(StationAction::scan_start)].available;
        }));
    mark("capture-ready");
    REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);

    // HOLD the single channel and ARM TX for real: the one thing left
    // between hearing the call and answering it is the preference.
    REQUIRE(wait_for(
        [&]
        {
            const auto station = controller.station_snapshot_after(0U);
            return station && station->actions[static_cast<std::size_t>(StationAction::scan_hold)].available;
        }));
    // This cursor is observed after admission, not the internal fence cursor.
    mark("hold-ready");
    REQUIRE(controller.scan(StationScanAction::hold).status == ModuleStatus::ok);
    REQUIRE(wait_for(
        [&]
        {
            const auto station = controller.station_snapshot_after(0U);
            return station && station->actions[static_cast<std::size_t>(StationAction::arm_transmit)].available;
        }));
    REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.station_snapshot_after(0U)->transmit_armed; }));

    // Only now - the station confirmed ARMED - does the preference go off:
    // the live transition on a running station is what the case proves.
    mark("armed");
    REQUIRE(controller.apply_answer_policy(AnswerPolicyDraft{false}).applied);
    mark("policy-queued");

    // The incoming call IS observed - turning answering off never hides it -
    // and it is a real ELIGIBLE call: the actual call kind, the exact
    // KG7HF -> ABC addressing, and a concluded, intact frame. A partial
    // frame's destination_complete alone would prove nothing about a
    // refused answer.
    const auto eligible_call = [](const AleRxObservation& observation)
    {
        if (observation.kind != AleRxObservationKind::call || !observation.frame)
        {
            return false;
        }
        const auto& frame = *observation.frame;
        return std::string_view{observation.origin_address.data()} == "KG7HF" && std::string_view{observation.destination_address.data()} == "ABC" && !frame.group_call &&
               frame.conclusion != modem_app::AleConclusion::none && frame.origin_complete && frame.destination_complete && !frame.chain_broken && !frame.truncated;
    };
    const bool observed = wait_for(
        [&]
        {
            const auto view = controller.snapshot_after(0U);
            return view && std::ranges::any_of(view->activity(), eligible_call);
        },
        24s);
    mark("wait-finished");
    const auto final_view = controller.snapshot_after(0U);
    const auto observations = final_view->activity();
    timing << "route=" << final_view->ale_route_status << " fault=" << final_view->fault
           << " dropped-observations=" << final_view->dropped_observations << " omitted-activity=" << final_view->omitted_activity << '\n';
    for (const auto& observation : observations.first(std::min(observations.size(), std::size_t{8U})))
    {
        timing << "observation kind=" << static_cast<unsigned>(observation.kind)
               << " sample=" << observation.sample_index << " tag=" << observation.capture_tag
               << " from=" << observation.origin_address.data() << " to=" << observation.destination_address.data();
        if (observation.frame)
        {
            const auto& frame = *observation.frame;
            timing << " conclusion=" << static_cast<unsigned>(frame.conclusion)
                   << " origin-complete=" << frame.origin_complete << " destination-complete=" << frame.destination_complete
                   << " broken=" << frame.chain_broken << " truncated=" << frame.truncated
                   << " acquired-mid-chain=" << frame.acquired_mid_chain << " commands=" << frame.command_count;
            for (std::size_t index = 0U; index < std::min(frame.command_count, std::size_t{3U}); ++index)
            {
                timing << " command-kind=" << static_cast<unsigned>(frame.commands[index].kind);
            }
        }
        timing << '\n';
    }
    timing << "diagnostic-observations-omitted=" << (observations.size() > 8U ? observations.size() - 8U : 0U);
    INFO(timing.str());
    REQUIRE(observed);

    // And no reply ever goes out: the link layer never leaves idle and the
    // fake radio is never keyed. A short settle after the observed call
    // gives a wrong answer time to appear; none may.
    std::this_thread::sleep_for(2s);
    const auto station = controller.station_snapshot_after(0U);
    REQUIRE(station);
    CHECK(station->link == StationLinkPhase::idle);
    CHECK(station->transmit_armed); // the preference never touched the arm
    CHECK(controller.radio_snapshot_after(0U)->state == RadioPanelState::receive_confirmed);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("Global TX permission defaults on and restores the last independent selection", "[standalone-terminal][standalone-st04][global-tx]")
{
    const modem_system_test::ScratchDirectory directory{"global tx permission"};
    const auto path = directory.path() / "tx.conf";
    const OperatorProviders providers{.audio = {}, .ale = {}, .tx_permission = path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY};
    for (const bool expected : {true, false, true})
    {
        OperatorController controller(providers);
        REQUIRE(wait_for([&] { const auto view = controller.station_snapshot_after(0U); return view && view->revision != 0U && view->transmit_armed == expected; }));
        const auto state = controller.station_snapshot_after(0U);
        CHECK(state->scan == StationScanPhase::stopped);
        CHECK_FALSE(state->actions[static_cast<std::size_t>(StationAction::call)].available);
        CHECK_FALSE(state->actions[static_cast<std::size_t>(StationAction::sound_tis)].available);
        REQUIRE(controller.set_transmit_enabled(!expected).status == ModuleStatus::ok);
        REQUIRE(wait_for([&] { return controller.station_snapshot_after(0U)->transmit_armed == !expected; }));
        const auto saved = load_tx_permission(path);
        REQUIRE(saved.has_value());
        CHECK(saved.value().enabled == !expected);
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
    }
}

TEST_CASE("Disable TX applies even when its selection cannot be saved", "[standalone-terminal][standalone-st04][global-tx]")
{
    const modem_system_test::ScratchDirectory directory{"global tx save failure"};
    const auto parent = directory.path() / "blocked";
    OperatorController controller({.audio = {}, .ale = {}, .tx_permission = parent / "tx.conf", .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY});
    REQUIRE(wait_for([&] { return controller.station_snapshot_after(0U)->transmit_armed; }));
    { std::ofstream blocker{parent}; REQUIRE(blocker.good()); blocker << "not a directory"; }
    CHECK(controller.set_transmit_enabled(false).status == ModuleStatus::failed);
    REQUIRE(wait_for([&] { const auto view = controller.station_snapshot_after(0U); return !view->transmit_armed && !view->transmit_permission_fault.empty(); }));
    CHECK(controller.set_transmit_enabled(true).status == ModuleStatus::failed);
    CHECK_FALSE(controller.station_snapshot_after(0U)->transmit_armed);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("An unreadable saved TX permission is reported without overwriting it", "[standalone-terminal][standalone-st04][global-tx]")
{
    const modem_system_test::ScratchDirectory directory{"invalid tx permission"};
    const auto path = directory.path() / "tx.conf";
    { std::ofstream invalid{path}; REQUIRE(invalid.good()); invalid << "invalid policy"; }
    OperatorController controller({.audio = {}, .ale = {}, .tx_permission = path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY});
    REQUIRE(wait_for([&] { const auto view = controller.station_snapshot_after(0U); return view && !view->transmit_permission_fault.empty(); }));
    CHECK_FALSE(controller.station_snapshot_after(0U)->transmit_armed);
    { std::ifstream preserved{path}; CHECK(std::string{std::istreambuf_iterator<char>{preserved}, {}} == "invalid policy"); }
    REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { const auto view = controller.station_snapshot_after(0U); return view->transmit_armed && view->transmit_permission_fault.empty(); }));
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("The answer preference persists independently of global TX permission", "[standalone-terminal][standalone-v103]")
{
    const modem_system_test::ScratchDirectory directory{"answer policy preference"};
    const auto path = directory.path() / "answer-policy.conf";
    const OperatorProviders providers{.audio = {}, .ale = {}, .answer_policy = path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY};
    {
        OperatorController controller(providers);
        // The default preserves today's behavior: answering is ON.
        CHECK(controller.saved_answer_policy().auto_answer);
        REQUIRE(controller.apply_answer_policy(AnswerPolicyDraft{false}).applied);
        CHECK_FALSE(controller.saved_answer_policy().auto_answer);
        const auto saved = load_answer_policy(path);
        REQUIRE(saved.has_value());
        CHECK_FALSE(saved.value().auto_answer);
        // Auto answer OFF leaves the independent first-use TX permission ON.
        if (const auto station = controller.station_snapshot_after(0U))
        {
            CHECK(station->transmit_armed);
        }
        controller.request_close();
        REQUIRE(wait_for([&] { return controller.close_ready(); }));
    }
    {
        OperatorController restored(providers);
        // Restoring Auto answer does not change the independent TX permission.
        CHECK_FALSE(restored.saved_answer_policy().auto_answer);
        if (const auto station = restored.station_snapshot_after(0U))
        {
            CHECK(station->transmit_armed);
        }
        REQUIRE(restored.apply_answer_policy(AnswerPolicyDraft{true}).applied);
        const auto enabled = load_answer_policy(path);
        REQUIRE(enabled.has_value());
        CHECK(enabled.value().auto_answer);
        restored.request_close();
        REQUIRE(wait_for([&] { return restored.close_ready(); }));
    }
}

TEST_CASE("A missing restored capture stays selected and never falls back", "[standalone-terminal][standalone-st04]")
{
    const modem_system_test::ScratchDirectory directory{"audio settings"};
    const auto path = directory.path() / "audio.conf";
    const std::string_view device = R"(source id\with "quoted" text)";
    AudioEndpointSelection capture;
    std::ranges::copy(device, capture.device.value.begin());
    capture.format = replay_pcm16_format;
    capture.format.sample_rate_hz = 44100U;
    capture.format.container_bits = 24U;
    capture.format.valid_bits = 24U;
    const AudioSettingsDraft saved{.source_kind = AudioSourceKind::device, .capture = capture};
    REQUIRE(save_audio_settings(path, saved) == ModuleStatus::ok);

    auto invalid = saved;
    invalid.capture->format.valid_bits = 25U;
    CHECK(save_audio_settings(path, invalid) == ModuleStatus::invalid);

    OperatorController controller(
        {.audio = {}, .ale = {}, .native_audio = directory.path() / "missing native provider", .audio_settings = path, .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY});
    const auto panel = controller.audio_snapshot_after(0U);
    REQUIRE(panel);
    CHECK(panel->settings.capture == capture);
    CHECK(panel->source_kind == AudioSourceKind::device);
    const auto wav = fixture("TERMINAL_ST04_WAV");
    CHECK_FALSE(panel->action(AudioPanelAction::open_file).available);
    REQUIRE(wait_for([&] {
        const auto view = controller.snapshot_after(0U);
        return view && view->phase == OperatorPhase::faulted;
    }));
    const auto failed = controller.audio_snapshot_after(0U);
    REQUIRE(failed);
    CHECK(failed->source_kind == AudioSourceKind::device);
    CHECK_FALSE(failed->file_path);
    CHECK_FALSE(failed->input.actual_format);
    CHECK_FALSE(failed->fault.empty());
    CHECK(controller.open_file(wav).status == ModuleStatus::unavailable);
    CHECK(controller.open_replay(wav) == ModuleStatus::unavailable);
    CHECK(controller.start().status == ModuleStatus::unavailable);
    REQUIRE(controller.apply_settings(failed->settings_revision, {}).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] {
        const auto view = controller.audio_snapshot_after(0U);
        return view && view->action(AudioPanelAction::open_file).available;
    }));
    CHECK(controller.open_file(wav).status == ModuleStatus::ok);
}

TEST_CASE("Configured capture runs through discovery and switches at a checked source boundary", "[standalone-terminal][standalone-st04]")
{
    const modem_system_test::ScratchDirectory directory{"audio discovery"};
    const auto path = directory.path() / "audio.conf";
    const auto endpoint = [](std::string_view identity, const AudioFormat& format)
    {
        AudioEndpointSelection selected{.format = format};
        std::ranges::copy(identity, selected.device.value.begin());
        return selected;
    };
    auto stereo = replay_pcm16_format;
    stereo.channels = 2U;
    stereo.channel_order = {AudioChannel::front_left, AudioChannel::front_right};
    auto low_rate = replay_pcm16_format;
    low_rate.sample_rate_hz = 8000U;
    const auto capture = endpoint("1|fake-input-b", low_rate);
    const auto playback = endpoint("0|fake-output", stereo);
    const auto monitor = endpoint("1|fake-output-b", stereo);
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = capture, .playback = playback, .monitor = monitor};
    REQUIRE(save_audio_settings(path, settings) == ModuleStatus::ok);

    OperatorController controller({.audio = {},
                                   .ale = std::filesystem::current_path() / TERMINAL_ALE_LIBRARY,
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = path,
                                   .recording = TERMINAL_RECORDING_TEST_LIBRARY,
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    const auto await_audio = [&controller](auto predicate)
    {
        std::optional<AudioPanelSnapshot> result;
        REQUIRE(wait_for([&] {
            auto current = controller.audio_snapshot_after(0U);
            if (current && predicate(*current))
            {
                result = std::move(current);
            }
            return result.has_value();
        }));
        return std::move(*result);
    };

    const auto initial = await_audio([](const auto& view) { return view.input.meter.has_value(); });
    REQUIRE(initial.native.actual_capture == capture);
    CHECK(initial.capture_devices.empty());
    REQUIRE(initial.subscribers.size() == 1U);
    CHECK(initial.subscribers.front().state == AudioSubscriberState::unavailable);
    CHECK(initial.rx_software_level.adjustment.available);
    CHECK_FALSE(initial.adjusted_rx_meter);
    CHECK(initial.playback_owner.empty());
    CHECK_FALSE(initial.playback);
    CHECK(controller.stop().status == ModuleStatus::unavailable);

    const auto expect_scan_blocker = [&](std::string_view reason)
    {
        INFO(reason);
        REQUIRE(wait_for([&] {
            const auto station = controller.station_snapshot_after(0U);
            if (!station)
            {
                return false;
            }
            const auto& scan = station->actions[static_cast<std::size_t>(StationAction::scan_start)];
            return !scan.available && scan.reason == reason;
        }));
    };
    expect_scan_blocker("Select a network in Settings > ALE channel plan.");

    REQUIRE(controller.refresh_devices().status == ModuleStatus::ok);
    const auto ready = await_audio([](const auto& view) {
        return view.action(AudioPanelAction::refresh_devices).available && !view.capture_devices.empty();
    });

    const auto check_choices = [](const AudioFormatChoices& choices, const AudioEndpointSelection& selected)
    {
        CHECK(choices.device == selected.device);
        CHECK(choices.phase == AudioFormatQueryPhase::ready);
        CHECK(std::ranges::find(choices.formats, selected.format) != choices.formats.end());
    };
    check_choices(ready.capture_formats, capture);
    check_choices(ready.playback_formats, playback);
    check_choices(ready.monitor_formats, monitor);
    CHECK(ready.settings_revision == initial.settings_revision);
    CHECK(ready.input.source == initial.input.source);

    auto missing = settings;
    missing.capture = endpoint("7|missing-source", replay_pcm16_format);
    REQUIRE(controller.apply_settings(ready.settings_revision, missing).status == ModuleStatus::ok);
    const auto rejected = await_audio([](const auto& view) { return view.apply_settings.available && !view.fault.empty(); });
    CHECK(rejected.native.actual_capture == capture);
    CHECK(rejected.input.source == initial.input.source);
    CHECK(rejected.settings.capture == capture);
    CHECK(rejected.settings_revision == ready.settings_revision);

    REQUIRE(controller.apply_settings(StationDraft{"Test station", "ABC", {}}).applied);
    REQUIRE(controller.configure_channels({{{"ch1", "Test", 7102000U, false}}, {{"scan", "Station scan", {"ch1"}}}, "scan", {}}).status == ModuleStatus::ok);
    expect_scan_blocker("Enable the ALE receive route on a live 48 kHz mono PCM16 input.");
    const auto named = await_audio([](const auto& view) { return view.apply_settings.available; });
    CHECK(named.input.source == initial.input.source);
    REQUIRE(controller.start_recording(named.input.source, directory.path() / "old-source.wav").status == ModuleStatus::ok);
    const auto recording = await_audio([](const auto& view) { return view.recording.committed_frames != 0U; });
    REQUIRE(recording.input.meter);
    REQUIRE(recording.recording.format == capture.format);

    auto replacement = settings;
    replacement.capture = endpoint("0|fake-input", replay_pcm16_format);
    REQUIRE(controller.apply_settings(recording.settings_revision, replacement).status == ModuleStatus::ok);
    const auto switched = await_audio([&](const auto& view) {
        return view.native.actual_capture == replacement.capture && !view.subscribers.empty() &&
               view.subscribers.front().gap_events != 0U && view.input.meter.has_value();
    });
    CHECK(switched.input.source != initial.input.source);
    CHECK(switched.recording.state == AudioRecordingState::partial);
    CHECK(switched.recording.format == capture.format);
    CHECK(switched.input.actual_format == replay_pcm16_format);
    CHECK(switched.recording.committed_frames >= recording.recording.committed_frames);
    CHECK(switched.playback_owner.empty());
    CHECK(switched.subscribers.front().state == AudioSubscriberState::accepted);
    expect_scan_blocker("The Radio provider is unavailable.");
    REQUIRE(controller.route_subscriber(switched.input.source, switched.subscribers.front().id, false).status == ModuleStatus::ok);
    const auto detached = await_audio([&](const auto& view) {
        return view.input.delivered_frames > switched.input.delivered_frames && !view.subscribers.empty() &&
               view.subscribers.front().state == AudioSubscriberState::stopped;
    });
    CHECK(detached.input.source == switched.input.source);
    CHECK(detached.input.phase == AudioStreamPhase::running);

    replacement.capture.reset();
    REQUIRE(controller.apply_settings(detached.settings_revision, replacement).status == ModuleStatus::ok);
    const auto cleared = await_audio([](const auto& view) {
        return view.action(AudioPanelAction::open_file).available;
    });
    CHECK_FALSE(cleared.settings.capture);
    CHECK_FALSE(cleared.native.actual_capture);
    CHECK_FALSE(cleared.file_path);
    CHECK(cleared.input.phase == AudioStreamPhase::stopped);
}

// ---- V1-01: bounded Audio recovery, through the loaded fake native provider ----

struct RecoveryFixture
{
    explicit RecoveryFixture(std::string_view name) : directory{std::string{name}}
    {
        std::ranges::copy(std::string_view{"0|fake-input"}, capture.device.value.begin());
        std::ranges::copy(std::string_view{"0|fake-output"}, playback.device.value.begin());
        settings = AudioSettingsDraft{.source_kind = AudioSourceKind::device, .capture = capture, .playback = playback};
        REQUIRE(save_audio_settings(directory.path() / "audio.conf", settings) == ModuleStatus::ok);
    }
    [[nodiscard]] std::filesystem::path trigger(std::string_view name) const { return directory.path() / std::string{name}; }
    static void touch(const std::filesystem::path& path, std::string_view text = "1")
    {
        std::ofstream file{path, std::ios::binary};
        file << text;
    }
    modem_system_test::ScratchDirectory directory;
    AudioEndpointSelection capture{.format = replay_pcm16_format};
    AudioEndpointSelection playback{.format = replay_pcm16_format};
    AudioSettingsDraft settings{};
};

[[nodiscard]] AudioPanelSnapshot await_audio_state(OperatorController& controller, const std::function<bool(const AudioPanelSnapshot&)>& predicate,
                                                   std::chrono::seconds timeout = 20s)
{
    std::optional<AudioPanelSnapshot> result;
    std::string last;
    const bool reached = wait_for([&] {
        auto current = controller.audio_snapshot_after(0U);
        if (current)
        {
            last = current->status + " | " + current->recovery + " | " + current->fault + " | input phase " +
                   std::to_string(static_cast<int>(current->input.phase));
        }
        if (current && predicate(*current))
        {
            result = std::move(current);
        }
        return result.has_value();
    }, timeout);
    INFO("last Audio state: " << last);
    REQUIRE(reached);
    return std::move(*result);
}

[[nodiscard]] bool capture_running(const AudioPanelSnapshot& view) noexcept
{
    return view.input.phase == AudioStreamPhase::running && view.input.delivered_frames != 0U;
}

TEST_CASE("A lost capture reopens the same endpoint as a new source and preserves TX selection", "[standalone-terminal][v1-01]")
{
    RecoveryFixture fixture{"audio recovery loss"};
    const auto loss = fixture.trigger("capture-loss");
    const ScopedEnvironment seam{"TERMINAL_V101_CAPTURE_LOSS", loss.string().c_str()};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = fixture.directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    const auto before = await_audio_state(controller, capture_running);
    CHECK(before.recoveries == 0U);

    RecoveryFixture::touch(loss); // the device stops: one capture failure
    const auto after = await_audio_state(controller, [&](const AudioPanelSnapshot& view) {
        return view.recoveries == 1U && capture_running(view) && view.input.source != before.input.source;
    });
    // The operator's selection is untouched; the stream is a new source.
    CHECK(after.settings.capture == fixture.capture);
    CHECK(after.settings.playback == fixture.playback);
    CHECK(after.native.actual_capture == fixture.capture);
    CHECK(after.native.actual_playback == fixture.playback); // the whole configuration came back
    CHECK_FALSE(after.output_unavailable);
    CHECK_FALSE(after.last_recovery_failure.empty()); // kept for the operator after recovery
    const auto station = controller.station_snapshot_after(0U);
    REQUIRE(station);
    CHECK(station->transmit_armed); // recovery preserves the selected permission; actual TX still needs fresh admission
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("A capture that silently stops is caught by the supervisor and reopened", "[standalone-terminal][v1-01]")
{
    RecoveryFixture fixture{"audio recovery stall"};
    const auto stall = fixture.trigger("capture-stall");
    const ScopedEnvironment seam{"TERMINAL_V101_CAPTURE_STALL", stall.string().c_str()};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = fixture.directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    const auto before = await_audio_state(controller, capture_running);

    // The incident's shape: no error, the buffers just stop coming back.
    RecoveryFixture::touch(stall);
    const auto after = await_audio_state(controller, [&](const AudioPanelSnapshot& view) {
        return view.recoveries == 1U && capture_running(view) && view.input.source != before.input.source;
    });
    CHECK(after.last_recovery_failure == "The sound card stopped delivering audio.");
    CHECK(after.native.actual_capture == fixture.capture);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("Recovery resumes a live scan with its TX selection, through a failed reopen", "[standalone-terminal][v1-01][local-lqa-live]")
{
    RecoveryFixture fixture{"audio recovery scan"};
    const auto loss = fixture.trigger("capture-loss");
    const auto opens = fixture.trigger("open-failures");
    const ScopedEnvironment loss_seam{"TERMINAL_V101_CAPTURE_LOSS", loss.string().c_str()};
    const ScopedEnvironment open_seam{"TERMINAL_V101_OPEN_FAILURES", opens.string().c_str()};
    const auto package = std::filesystem::current_path();
    OperatorController controller({.audio = {},
                                   .ale = package / TERMINAL_ALE_LIBRARY,
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .radio = TERMINAL_LOCAL_LQA_TEST_RADIO,
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  10ms);
    REQUIRE(controller.apply_settings(StationDraft{"Local RX", "ABC", {}}).applied);
    REQUIRE(controller.configure_channels({{{"ch1", "Fixture", 7102000U, false}}, {{"scan", "Station scan", {"ch1"}, 30'000U}}, "scan", {}}).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.station_snapshot_after(0U)->plan.channels.size() == 1U; }));
    auto radio = controller.radio_commands();
    REQUIRE(radio.apply_setup({.model_id = "icom-ic9100", .device = "fake-civ-radio", .civ_address = std::uint8_t{0x7CU},
                              .data_input = {}, .baud = 19200U, .framing = SerialFraming::n81,
                              .flow_control = SerialFlowControl::none, .ptt = PttMethod::cat}).applied);
    REQUIRE(wait_for([&] { return controller.radio_snapshot_after(0U)->actions[static_cast<std::size_t>(RadioPanelAction::connect)].available; }));
    REQUIRE(radio.submit(RadioPanelAction::connect, std::nullopt) == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.radio_snapshot_after(0U)->state == RadioPanelState::receive_confirmed; }));

    const AudioSettingsDraft capture_only{.source_kind = AudioSourceKind::device, .capture = fixture.capture};
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->apply_settings.available; }));
    REQUIRE(controller.apply_settings(controller.audio_snapshot_after(0U)->settings_revision, capture_only).status == ModuleStatus::ok);
    const auto scan_admissible = [&]
    {
        return controller.station_snapshot_after(0U)->actions[static_cast<std::size_t>(StationAction::scan_start)].available;
    };
    REQUIRE(wait_for([&] { return capture_running(*controller.audio_snapshot_after(0U)) && scan_admissible(); }));
    REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
    const auto scanning = [&]
    {
        const auto phase = controller.station_snapshot_after(0U)->scan;
        return phase == StationScanPhase::scanning || phase == StationScanPhase::signal_hold;
    };
    REQUIRE(wait_for(scanning, 15s));
    const auto first = *controller.audio_snapshot_after(0U);

    // The capture is lost while scanning: the stream comes back as a new
    // source and the scan resumes through its normal admission, disarmed.
    RecoveryFixture::touch(loss);
    REQUIRE(wait_for([&] {
        const auto audio = controller.audio_snapshot_after(0U);
        return audio->recoveries == 1U && capture_running(*audio) && audio->input.source != first.input.source;
    }, 20s));
    const bool resumed = wait_for(scanning, 20s);
    {
        const auto audio = *controller.audio_snapshot_after(0U);
        const auto station = *controller.station_snapshot_after(0U);
        const auto view = *controller.snapshot_after(0U);
        INFO("status=" << view.status << " | recovery=" << audio.recovery << " | scan=" << static_cast<unsigned>(station.scan)
             << " | scan_start=" << station.actions[static_cast<std::size_t>(StationAction::scan_start)].available << " "
             << station.actions[static_cast<std::size_t>(StationAction::scan_start)].reason << " | detail=" << station.detail);
        REQUIRE(resumed);
    }
    CHECK(controller.station_snapshot_after(0U)->transmit_armed);

    // Lost again, and the first reopen fails before the successful retry: the
    // intent of the original loss survives the stopped intermediate state.
    RecoveryFixture::touch(opens, "1");
    RecoveryFixture::touch(loss);
    REQUIRE(wait_for([&] {
        const auto audio = controller.audio_snapshot_after(0U);
        return audio->recoveries == 2U && capture_running(*audio);
    }, 20s));
    REQUIRE(wait_for(scanning, 20s));
    CHECK(controller.station_snapshot_after(0U)->transmit_armed);

    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("A plan change while recovery waits cancels the old scan intent", "[standalone-terminal][v1-01][local-lqa-live]")
{
    RecoveryFixture fixture{"audio recovery plan"};
    const auto loss = fixture.trigger("capture-loss");
    const auto opens = fixture.trigger("open-failures");
    const ScopedEnvironment loss_seam{"TERMINAL_V101_CAPTURE_LOSS", loss.string().c_str()};
    const ScopedEnvironment open_seam{"TERMINAL_V101_OPEN_FAILURES", opens.string().c_str()};
    const auto package = std::filesystem::current_path();
    OperatorController controller({.audio = {},
                                   .ale = package / TERMINAL_ALE_LIBRARY,
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .radio = TERMINAL_LOCAL_LQA_TEST_RADIO,
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  10ms);
    REQUIRE(controller.apply_settings(StationDraft{"Local RX", "ABC", {}}).applied);
    REQUIRE(controller.configure_channels({{{"ch1", "Fixture", 7102000U, false}}, {{"scan", "Station scan", {"ch1"}, 30'000U}}, "scan", {}}).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.station_snapshot_after(0U)->plan.channels.size() == 1U; }));
    auto radio = controller.radio_commands();
    REQUIRE(radio.apply_setup({.model_id = "icom-ic9100", .device = "fake-civ-radio", .civ_address = std::uint8_t{0x7CU},
                              .data_input = {}, .baud = 19200U, .framing = SerialFraming::n81,
                              .flow_control = SerialFlowControl::none, .ptt = PttMethod::cat}).applied);
    REQUIRE(wait_for([&] { return controller.radio_snapshot_after(0U)->actions[static_cast<std::size_t>(RadioPanelAction::connect)].available; }));
    REQUIRE(radio.submit(RadioPanelAction::connect, std::nullopt) == ModuleStatus::ok);
    REQUIRE(wait_for([&] { return controller.radio_snapshot_after(0U)->state == RadioPanelState::receive_confirmed; }));

    const AudioSettingsDraft capture_only{.source_kind = AudioSourceKind::device, .capture = fixture.capture};
    REQUIRE(wait_for([&] { return controller.audio_snapshot_after(0U)->apply_settings.available; }));
    REQUIRE(controller.apply_settings(controller.audio_snapshot_after(0U)->settings_revision, capture_only).status == ModuleStatus::ok);
    const auto scan_admissible = [&]
    {
        return controller.station_snapshot_after(0U)->actions[static_cast<std::size_t>(StationAction::scan_start)].available;
    };
    REQUIRE(wait_for([&] { return capture_running(*controller.audio_snapshot_after(0U)) && scan_admissible(); }));
    REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
    const auto scanning = [&]
    {
        const auto phase = controller.station_snapshot_after(0U)->scan;
        return phase == StationScanPhase::scanning || phase == StationScanPhase::signal_hold;
    };
    REQUIRE(wait_for(scanning, 15s));
    // Lost while scanning, the reopen fails, and while it waits the operator
    // applies a new plan. The old intent must not start the new plan's scan.
    RecoveryFixture::touch(opens, "1");
    RecoveryFixture::touch(loss);
    // Wait until the failed open is used up and the next attempt is waiting
    // (the attempt number carries over: these losses come close together).
    REQUIRE(wait_for([&] {
        std::ifstream count{opens};
        unsigned left = 1U;
        count >> left;
        return left == 0U && controller.audio_snapshot_after(0U)->recovery.starts_with("Audio lost. Reconnecting in");
    }, 20s));
    REQUIRE(controller.configure_channels({{{"ch2", "Other", 7185000U, false}}, {{"other", "Other scan", {"ch2"}, 30'000U}}, "other", {}}).status == ModuleStatus::ok);
    REQUIRE(wait_for([&] {
        const auto audio = controller.audio_snapshot_after(0U);
        return audio->recoveries == 1U && capture_running(*audio);
    }, 20s));
    std::this_thread::sleep_for(1s); // longer than the resume would take
    const auto station = controller.station_snapshot_after(0U);
    REQUIRE(station);
    CHECK(station->scan == StationScanPhase::stopped);
    CHECK(station->transmit_armed);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("A playback that will not reopen leaves receive running without it", "[standalone-terminal][v1-01]")
{
    RecoveryFixture fixture{"audio recovery output"};
    const auto loss = fixture.trigger("capture-loss");
    const auto absent = fixture.trigger("playback-absent");
    const ScopedEnvironment loss_seam{"TERMINAL_V101_CAPTURE_LOSS", loss.string().c_str()};
    const ScopedEnvironment absent_seam{"TERMINAL_V101_PLAYBACK_ABSENT", absent.string().c_str()};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = fixture.directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    const auto before = await_audio_state(controller, capture_running);

    RecoveryFixture::touch(absent); // the output endpoint goes away
    RecoveryFixture::touch(loss);   // and the stream fails with it
    const auto degraded = await_audio_state(controller, [&](const AudioPanelSnapshot& view) {
        return view.recoveries == 1U && capture_running(view) && view.input.source != before.input.source;
    });
    CHECK(degraded.output_unavailable);
    CHECK(degraded.native.actual_capture == fixture.capture);   // the same capture endpoint
    CHECK_FALSE(degraded.native.actual_playback);               // no output instance at all
    CHECK(degraded.settings.playback == fixture.playback);      // the desired output is kept
    CHECK_FALSE(degraded.recovery.empty());                     // and its absence is shown

    // The output is back; an explicit Reconnect restores the whole configuration.
    std::filesystem::remove(absent);
    REQUIRE(degraded.reconnect.available);
    REQUIRE(controller.reconnect().status == ModuleStatus::ok);
    const auto whole = await_audio_state(controller, [&](const AudioPanelSnapshot& view) {
        return capture_running(view) && view.input.source != degraded.input.source && view.native.actual_playback.has_value();
    });
    CHECK_FALSE(whole.output_unavailable);
    CHECK(whole.native.actual_playback == fixture.playback);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("An unchanged Apply leaves recovery armed for a later capture loss", "[standalone-terminal][v1-01]")
{
    RecoveryFixture fixture{"audio recovery apply"};
    const auto loss = fixture.trigger("capture-loss");
    const ScopedEnvironment seam{"TERMINAL_V101_CAPTURE_LOSS", loss.string().c_str()};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = fixture.directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    const auto before = await_audio_state(controller, capture_running);
    // The operator applies the same selection: the live stream is not replaced.
    REQUIRE(controller.apply_settings(before.settings_revision, before.settings).status == ModuleStatus::ok);
    const auto applied = await_audio_state(controller, [&](const AudioPanelSnapshot& view) {
        return view.settings_revision != before.settings_revision && capture_running(view);
    });
    CHECK(applied.input.source == before.input.source);

    RecoveryFixture::touch(loss);
    const auto after = await_audio_state(controller, [&](const AudioPanelSnapshot& view) {
        return view.recoveries == 1U && capture_running(view) && view.input.source != before.input.source;
    });
    CHECK(after.native.actual_capture == fixture.capture);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("A persisted hardware level that fails to restore is a failed attempt, retried", "[standalone-terminal][v1-01]")
{
    RecoveryFixture fixture{"audio recovery level"};
    auto settings = fixture.settings;
    settings.playback_level = AudioLevelSetting{AudioLevelUnit::percent, 50.0}; // the fake's real level control
    REQUIRE(save_audio_settings(fixture.directory.path() / "audio.conf", settings) == ModuleStatus::ok);
    const auto loss = fixture.trigger("capture-loss");
    const auto levels = fixture.trigger("level-failures");
    const ScopedEnvironment loss_seam{"TERMINAL_V101_CAPTURE_LOSS", loss.string().c_str()};
    const ScopedEnvironment level_seam{"TERMINAL_V101_LEVEL_FAILURES", levels.string().c_str()};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = fixture.directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    const auto before = await_audio_state(controller, capture_running);

    RecoveryFixture::touch(levels, "1"); // the first reopen cannot restore the output level
    RecoveryFixture::touch(loss);
    const auto after = await_audio_state(controller, [&](const AudioPanelSnapshot& view) {
        return view.recoveries == 1U && capture_running(view) && view.input.source != before.input.source;
    });
    REQUIRE(after.settings.playback_level); // the desired level is kept
    CHECK(after.settings.playback_level->value == 50.0);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("A Reconnect that fails is retried inside the same bounded policy", "[standalone-terminal][v1-01]")
{
    RecoveryFixture fixture{"audio recovery reconnect"};
    const auto opens = fixture.trigger("open-failures");
    const ScopedEnvironment open_seam{"TERMINAL_V101_OPEN_FAILURES", opens.string().c_str()};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = fixture.directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    const auto before = await_audio_state(controller, capture_running);
    REQUIRE(before.reconnect.available);

    RecoveryFixture::touch(opens, "1"); // the device is absent for the reopen the Reconnect makes
    REQUIRE(controller.reconnect().status == ModuleStatus::ok); // checked Stop, then the reopen
    // The failed full reopen is followed, within the budget, by the capture endpoint alone.
    const auto after = await_audio_state(controller, [](const AudioPanelSnapshot& view) { return view.recoveries == 1U && capture_running(view); });
    CHECK(after.output_unavailable);
    CHECK(after.native.actual_capture == fixture.capture);
    CHECK(after.settings.playback == fixture.playback);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

TEST_CASE("Stop during a recovery wait cancels it, and Reconnect starts fresh", "[standalone-terminal][v1-01]")
{
    RecoveryFixture fixture{"audio recovery stop"};
    const auto loss = fixture.trigger("capture-loss");
    const auto opens = fixture.trigger("open-failures");
    const ScopedEnvironment loss_seam{"TERMINAL_V101_CAPTURE_LOSS", loss.string().c_str()};
    const ScopedEnvironment open_seam{"TERMINAL_V101_OPEN_FAILURES", opens.string().c_str()};
    OperatorController controller({.audio = {},
                                   .ale = {},
                                   .native_audio = TERMINAL_NATIVE_AUDIO_TEST_LIBRARY,
                                   .audio_settings = fixture.directory.path() / "audio.conf",
                                   .station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY},
                                  2ms);
    static_cast<void>(await_audio_state(controller, capture_running));

    RecoveryFixture::touch(opens, "1"); // the first reopen finds the device absent
    RecoveryFixture::touch(loss);
    // The first reopen fails (the device is absent): the second attempt is waiting.
    const auto waiting = await_audio_state(controller, [](const AudioPanelSnapshot& view) {
        return view.recovery.starts_with("Audio lost. Reconnecting in") && view.recovery.find("(attempt 2 of") != std::string::npos;
    });
    CHECK_FALSE(capture_running(waiting));

    // The operator stops: no attempt runs afterwards, however long we wait.
    static_cast<void>(controller.request_stop());
    std::this_thread::sleep_for(3s); // past the 1 s and 2 s backoff steps
    const auto stopped = controller.audio_snapshot_after(0U);
    REQUIRE(stopped);
    CHECK(stopped->recovery.empty());
    CHECK_FALSE(capture_running(*stopped));
    CHECK(stopped->recoveries == 0U);
    CHECK(stopped->settings.capture == fixture.capture); // Stop never clears the selection

    // An explicit Reconnect opens the same endpoints again (the absent count is used up).
    REQUIRE(controller.reconnect().status == ModuleStatus::ok);
    const auto reopened = await_audio_state(controller, capture_running);
    CHECK(reopened.native.actual_capture == fixture.capture);
    controller.request_close();
    REQUIRE(wait_for([&] { return controller.close_ready(); }));
}

} // namespace
} // namespace modem_test
