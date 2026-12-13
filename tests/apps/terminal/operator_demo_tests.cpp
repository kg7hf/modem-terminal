/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "operator_controller.hpp"

#include "ale_station_panel_contract.hpp"
#include "audio_settings_store.hpp"
#include "radio_panel_contract.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <source_location>
#include <thread>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;
using namespace std::chrono_literals;

AudioEndpointSelection endpoint(std::string_view id, const AudioFormat& format)
{
    AudioEndpointSelection selection{.format = format};
    std::ranges::copy(id, selection.device.value.begin());
    return selection;
}

class ScopedDemoEnvironment
{
public:
    ScopedDemoEnvironment(const char* name, const std::string& value) : mName{name}
    {
        if (const auto* previous = std::getenv(name); previous != nullptr)
        {
            mPrevious = previous;
        }
        REQUIRE(set(value.c_str()) == 0);
    }
    ~ScopedDemoEnvironment() { static_cast<void>(set(mPrevious ? mPrevious->c_str() : nullptr)); }

private:
    int set(const char* value) const
    {
#ifdef _WIN32
        return _putenv_s(mName, value != nullptr ? value : "");
#else
        return value != nullptr ? setenv(mName, value, 1) : unsetenv(mName);
#endif
    }

    const char* mName;
    std::optional<std::string> mPrevious{};
};

class PeerEvidence
{
public:
    explicit PeerEvidence(const std::filesystem::path& path) : mPath{path}, mEnvironment{"TERMINAL_ST07B_PEER_EVIDENCE", path.string()} {}
    [[nodiscard]] std::string read() const
    {
        std::ifstream file{mPath};
        return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    }
    void await(std::string_view event, std::string_view after = {}) const
    {
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        const auto line = "\n" + std::string{event};
        const auto present = [&](const std::string& contents)
        {
            const auto marker = after.empty() ? 0U : contents.find("\n" + std::string{after});
            return marker != std::string::npos && contents.find(line, marker + (after.empty() ? 0U : after.size())) != std::string::npos;
        };
        auto contents = "\n" + read();
        while (!present(contents) && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(1ms);
            contents = "\n" + read();
        }
        INFO("Expected exact peer event: " << event);
        INFO(contents);
        REQUIRE(present(contents));
    }

private:
    std::filesystem::path mPath;
    ScopedDemoEnvironment mEnvironment;
};

template <typename Read, typename Predicate> auto await_snapshot(Read read, Predicate predicate, const std::source_location location = std::source_location::current())
{
    auto result = read();
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while ((!result || !predicate(*result)) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(1ms);
        result = read();
    }
    INFO("Snapshot awaited from line " << location.line());
    REQUIRE(result.has_value());
    if constexpr (requires {
                      result->status;
                      result->fault;
                  })
    {
        UNSCOPED_INFO("Last status=" << result->status << "; fault=" << result->fault);
    }
    if constexpr (requires { result->command_scope; })
    {
        UNSCOPED_INFO("Station scan=" << static_cast<unsigned>(result->scan) << " link=" << static_cast<unsigned>(result->link) << " detail=" << result->detail
                                      << "; arm=" << result->actions[static_cast<std::size_t>(StationAction::arm_transmit)].reason
                                      << "; sound=" << result->actions[static_cast<std::size_t>(StationAction::sound_tis)].reason
                                      << "; call=" << result->actions[static_cast<std::size_t>(StationAction::call)].reason);
    }
    REQUIRE(predicate(*result));
    return *result;
}

enum class DemoCall
{
    lqa,
    amd,
    idle_scan_gap,
    tx_permission,
    tx_fault
};

void run_demo(DemoCall mode)
{
    // The two physical seams are actual loaded TEST libraries. ALE and the
    // peer use the production core decoder/encoder. No received frame is
    // injected and no device is opened by this case.
    const std::filesystem::path native{TERMINAL_DEMO_NATIVE_AUDIO_LIBRARY};
    const std::filesystem::path radio{TERMINAL_DEMO_RADIO_LIBRARY};
    const std::filesystem::path ale{TERMINAL_DEMO_ALE_LIBRARY};
    REQUIRE(std::filesystem::is_regular_file(native));
    REQUIRE(std::filesystem::is_regular_file(radio));
    REQUIRE(std::filesystem::is_regular_file(ale));
    REQUIRE(native.filename().string().find("fake") != std::string::npos);
    REQUIRE(radio.filename().string().find("fake") != std::string::npos);
    const auto* peer = std::getenv("TERMINAL_ST07B_SOFTWARE_PEER");
    REQUIRE(peer != nullptr);
    REQUIRE(std::string_view{peer} == "BRAVO");

    const modem_system_test::ScratchDirectory scratch{"operator demo"};
    const PeerEvidence evidence{scratch.path() / "peer-events.txt"};
    const auto gap_trigger = scratch.path() / "capture-gap.trigger";
    const auto stall_trigger = scratch.path() / "capture-stall.trigger";
    std::optional<ScopedDemoEnvironment> gap_environment;
    std::optional<ScopedDemoEnvironment> stall_environment;
    if (mode == DemoCall::amd)
    {
        stall_environment.emplace("TERMINAL_V101_CAPTURE_STALL", stall_trigger.string());
    }
    if (mode == DemoCall::idle_scan_gap)
    {
        gap_environment.emplace("TERMINAL_ST07B_CAPTURE_GAP_TRIGGER", gap_trigger.string());
    }
    const auto loss_trigger = scratch.path() / "capture-loss.trigger";
    std::optional<ScopedDemoEnvironment> loss_environment;
    if (mode == DemoCall::tx_fault) { loss_environment.emplace("TERMINAL_V101_CAPTURE_LOSS", loss_trigger.string()); }
    const auto settings_file = scratch.path() / "audio.conf";
    const AudioSettingsDraft settings{.source_kind = AudioSourceKind::device, .capture = endpoint("0|fake-input", replay_pcm16_format), .playback = endpoint("0|fake-output", replay_pcm16_format)};
    REQUIRE(save_audio_settings(settings_file, settings) == ModuleStatus::ok);

    const auto history_file = scratch.path() / "ale-exchange-history.conf";
    OperatorController controller(
        {.audio = {}, .ale = ale, .native_audio = native, .audio_settings = settings_file, .radio = radio, .exchange_history = history_file, .station_module = TERMINAL_DEMO_STATION_LIBRARY}, 10ms);
    const auto audio = [&] { return controller.audio_snapshot_after(0U); };
    const auto station = [&] { return controller.station_snapshot_after(0U); };
    const auto radio_state = [&] { return controller.radio_snapshot_after(0U); };
    const auto exchanges = [&] { return controller.exchange_snapshot_after(0U); };
    // The newest LIVE record of the directed BRAVO exchange; restored rows
    // and sounding rejections never qualify.
    const auto bravo_record = [](const OperatorExchangeSnapshot& snapshot) -> const ExchangeRecord*
    {
        for (const auto& record : snapshot.history.exchanges)
        {
            if (!record.restored && record.peer == "BRAVO")
            {
                return &record;
            }
        }
        return nullptr;
    };
    const auto describe_exchanges = [](const OperatorExchangeSnapshot& snapshot)
    {
        std::string text = "revision=" + std::to_string(snapshot.revision) + " persistence=" + std::to_string(static_cast<unsigned>(snapshot.history.persistence.phase)) +
                           " written=" + std::to_string(snapshot.history.persistence.written) + " rejected=" + std::to_string(snapshot.history.rejected);
        for (const auto& record : snapshot.history.exchanges)
        {
            text += " [id=" + std::to_string(record.exchange_id) + (record.restored ? " restored" : "") + " peer=" + record.peer +
                    " origin=" + (record.local_origin ? "local" : "peer") + " outcome=" + std::to_string(static_cast<unsigned>(record.outcome)) +
                    " report=" + (record.peer_report ? "yes" : "no") + " detail=" + record.detail + "]";
        }
        return text;
    };
    // Like await_snapshot, but a timeout reports every record's actual state.
    const auto await_exchange = [&](auto predicate, const std::source_location location = std::source_location::current())
    {
        auto snapshot = exchanges();
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while ((!snapshot || !predicate(*snapshot)) && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(1ms);
            snapshot = exchanges();
        }
        INFO("Exchange history awaited from line " << location.line());
        REQUIRE(snapshot.has_value());
        INFO("Exchange history: " << describe_exchanges(*snapshot));
        REQUIRE(predicate(*snapshot));
        return *snapshot;
    };
    const auto captured = await_snapshot(audio, [](const auto& state) { return state.input.phase == AudioStreamPhase::running && state.input.delivered_frames != 0U; });
    CHECK(captured.native.actual_capture == settings.capture);
    CHECK(captured.native.actual_playback == settings.playback);
    const StationDraft demo_station{.profile_name = "Demo", .own_address = "NORTH", .call_scan_duration_s = 5U};
    REQUIRE(controller.apply_settings(demo_station).applied);
    static_cast<void>(await_snapshot([&] { return controller.snapshot_after(0U); },
                                     [](const auto& state) { return state.ale_route_active && state.replay_station && state.replay_station->own_address == "NORTH"; }));
    const auto metered = await_snapshot(audio, [](const auto& state) { return state.adjusted_rx_meter.has_value(); });
    CHECK(metered.adjusted_rx_meter->source == metered.input.source);
    if (mode == DemoCall::lqa)
    {
        // Change only duration after the same identity and route are live.
        auto shorter_sound = demo_station;
        shorter_sound.sounding_duration_s = 5U;
        REQUIRE(controller.apply_settings(shorter_sound).applied);
    }

    auto radio_commands = controller.radio_commands();
    REQUIRE(radio_commands.apply_setup);
    REQUIRE(radio_commands.submit);
    const RadioSetupDraft setup{.model_id = "icom-ic9100",
                                .device = "fake-civ-radio",
                                .civ_address = std::uint8_t{0x7CU},
                                .data_input = {},
                                .baud = 19200U,
                                .framing = SerialFraming::n81,
                                .flow_control = SerialFlowControl::none,
                                .ptt = PttMethod::cat};
    REQUIRE(radio_commands.apply_setup(setup).applied);
    static_cast<void>(await_snapshot(radio_state, [&](const auto& state) { return state.setup == setup && state.state == RadioPanelState::disconnected; }));
    REQUIRE(radio_commands.submit(RadioPanelAction::connect, std::nullopt) == ModuleStatus::ok);
    static_cast<void>(await_snapshot(radio_state, [](const auto& state) { return state.state == RadioPanelState::receive_confirmed; }));

    const auto allowed = [](const StationPanelSnapshot& state, StationAction action)
    {
        return state.actions[static_cast<std::size_t>(action)].available;
    };
    StationPlanDraft plan{
        .channels = {{"40m", "40 m", 7102000U, true}, {"20m", "20 m", 14109000U, true}},
        .groups = {{"listen", "HFL", {"40m"}, 1400U, false, true},
                   {"operating", "HFN", {"20m", "40m"}, 1200U, true, true},
                   {"manual", "Manual only", {"40m"}, 1800U, true, false}},
        .selected_group_id = "operating", .parked_vfo_b_hz = {}};
    const auto apply_plan = [&](const StationPlanDraft& desired)
    {
        REQUIRE(controller.configure_channels(desired).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [&](const auto& state)
        {
            return state.plan == desired && allowed(state, StationAction::scan_start);
        }));
    };
    const auto hold_single_member = [&]
    {
        REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state)
        {
            return state.scan == StationScanPhase::scanning && state.current_channel == 0U;
        }));
        REQUIRE(controller.scan(StationScanAction::hold).status == ModuleStatus::ok);
        return await_snapshot(station, [](const auto& state) { return state.scan == StationScanPhase::manual_hold; });
    };
    const auto stop_scan = [&]
    {
        REQUIRE(controller.scan(StationScanAction::stop).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [&](const auto& state)
        {
            return state.scan == StationScanPhase::stopped && allowed(state, StationAction::configure_channels);
        }));
    };
    if (mode == DemoCall::lqa)
    {
        plan.parked_vfo_b_hz = 10145500U;
        plan.selected_group_id = "listen";
        apply_plan(plan);
        const auto listen_only = hold_single_member();
        CHECK_FALSE(allowed(listen_only, StationAction::arm_transmit));
        CHECK_FALSE(allowed(listen_only, StationAction::sound_twas));
        REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
        CHECK_FALSE(allowed(listen_only, StationAction::call));
        stop_scan();

        plan.selected_group_id = "manual";
        apply_plan(plan);
        static_cast<void>(hold_single_member());
        const auto can_arm = await_snapshot(station, [&](const auto& state) { return state.transmit_armed && allowed(state, StationAction::call); });
        REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
        const auto calls_only = await_snapshot(station, [&](const auto& state) { return allowed(state, StationAction::call); });
        CHECK_FALSE(allowed(calls_only, StationAction::sound_twas));
        CHECK_FALSE(allowed(calls_only, StationAction::sound_tis));
        CHECK(controller.sound(calls_only.command_scope, StationSounding::twas).status == ModuleStatus::unavailable);
        stop_scan();
        plan.selected_group_id = "operating";
    }
    apply_plan(plan);
    REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
    const auto first = await_snapshot(station, [](const auto& state) { return state.scan == StationScanPhase::scanning && state.current_channel.has_value(); });
    CHECK(first.plan.selected_group_id == "operating");
    CHECK(first.current_channel == 1U);
    CHECK(first.confirmed_frequency_hz == 14109000U);
    if (mode == DemoCall::tx_permission)
    {
        REQUIRE(controller.set_transmit_enabled(false).status == ModuleStatus::ok);
        const auto disabled = await_snapshot(station, [](const auto& state) { return !state.transmit_armed; });
        CHECK(disabled.scan != StationScanPhase::stopped);
        CHECK_FALSE(allowed(disabled, StationAction::call));
        CHECK_FALSE(allowed(disabled, StationAction::sound_tis));
        REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state) { return state.transmit_armed && state.scan == StationScanPhase::scanning; }));
    }
    if (mode == DemoCall::idle_scan_gap)
    {
        REQUIRE(controller.scan(StationScanAction::hold).status == ModuleStatus::ok);
        const auto held = await_snapshot(station, [&](const auto& state)
        {
            return state.scan == StationScanPhase::manual_hold && state.transmit_armed;
        });
        REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state) { return state.transmit_armed; }));
        REQUIRE(controller.scan(StationScanAction::resume).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state) { return state.scan == StationScanPhase::scanning; }));

        const auto before = controller.audio_snapshot_after(0U);
        REQUIRE(before);
        std::ofstream trigger{gap_trigger};
        trigger.close();
        REQUIRE(trigger.good());

        const auto after = await_snapshot(audio, [&](const auto& state)
        {
            return state.input.source.epoch > before->input.source.epoch &&
                   state.input.delivered_frames > before->input.delivered_frames + 4800U;
        });
        CHECK(after.input.phase == AudioStreamPhase::running);
        CHECK(after.input.source.session == before->input.source.session);
        CHECK(after.input.source.source == before->input.source.source);
        CHECK(after.input.discarded_frames > before->input.discarded_frames);
        CHECK(after.playback_owner.empty());

        const auto advanced = await_snapshot(station, [&](const auto& state)
        {
            return state.scan == StationScanPhase::scanning && state.current_channel == 0U &&
                   state.detail == "Scanning resumed after an input discontinuity.";
        });
        CHECK(advanced.confirmed_frequency_hz == 7102000U);
        CHECK(advanced.link == StationLinkPhase::idle);
        CHECK(advanced.transmit_armed);
        const auto wrapped = await_snapshot(station, [](const auto& state)
        {
            return state.scan == StationScanPhase::scanning && state.current_channel == 1U;
        });
        CHECK(wrapped.confirmed_frequency_hz == 14109000U);
        CHECK(wrapped.transmit_armed);
        CHECK(audio()->playback_owner.empty());
        CHECK_FALSE(audio()->playback);
        CHECK(radio_state()->state == RadioPanelState::receive_confirmed);
        controller.request_close();
        static_cast<void>(await_snapshot([&] { return std::optional{controller.close_ready()}; },
                                         [](bool ready) { return ready; }));
        return;
    }
    const auto moved = await_snapshot(station, [&](const auto& state) { return state.scan == StationScanPhase::scanning && state.current_channel && state.current_channel != first.current_channel; });
    REQUIRE(moved.confirmed_frequency_hz);
    CHECK(moved.current_channel == 0U);
    CHECK(*moved.confirmed_frequency_hz == plan.channels.at(*moved.current_channel).frequency_hz);
    REQUIRE(controller.scan(StationScanAction::hold).status == ModuleStatus::ok);
    const auto held = await_snapshot(station,
                                     [](const auto& state)
                                     {
                                         return state.scan == StationScanPhase::manual_hold && state.current_channel && state.confirmed_frequency_hz &&
                                                state.transmit_armed;
                                     });
    REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
    static_cast<void>(await_snapshot(station, [](const auto& state) { return state.transmit_armed; }));

    if (mode == DemoCall::tx_permission || mode == DemoCall::tx_fault)
    {
        const auto callable = await_snapshot(station, [&](const auto& state) { return allowed(state, StationAction::call); });
        REQUIRE(controller.call(callable.command_scope, "SILENT", false).status == ModuleStatus::ok);
        const auto active = await_snapshot(audio, [](const auto& state) { return state.playback && state.playback->played_frames > 0U; });
        REQUIRE(active.playback);
        if (mode == DemoCall::tx_fault)
        {
            { std::ofstream loss{loss_trigger}; REQUIRE(loss.good()); }
            static_cast<void>(await_snapshot(audio, [](const auto& state) { return state.recoveries == 1U && state.input.phase == AudioStreamPhase::running; }));
            const auto stopped = await_snapshot(station, [](const auto& state) { return state.scan == StationScanPhase::stopped && state.link == StationLinkPhase::idle; });
            static_cast<void>(await_exchange([&](const auto& snapshot)
            {
                return std::ranges::any_of(snapshot.history.exchanges, [&](const auto& record)
                {
                    return record.peer == "SILENT" && record.local_origin && !record.restored &&
                        record.confirmed_frequency_hz == callable.confirmed_frequency_hz &&
                        record.outcome == StationExchangeOutcome::failed && record.detail == "station fault retired the exchange";
                });
            }));
            CHECK(stopped.transmit_armed); // remembered selection survived; it does not imply readiness
            CHECK_FALSE(allowed(stopped, StationAction::call));
            CHECK_FALSE(allowed(stopped, StationAction::sound_tis));
            CHECK(audio()->playback_owner.empty());
            REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
            static_cast<void>(await_snapshot(station, [](const auto& state) { return state.scan == StationScanPhase::scanning; }));
            REQUIRE(controller.scan(StationScanAction::hold).status == ModuleStatus::ok);
            static_cast<void>(await_snapshot(station, [&](const auto& state) { return state.scan == StationScanPhase::manual_hold && allowed(state, StationAction::call); }));
            CHECK(audio()->playback_owner.empty()); // fresh admission permits future TX but does not invent one
            CHECK(radio_state()->state == RadioPanelState::receive_confirmed);
            controller.request_close();
            static_cast<void>(await_snapshot([&] { return std::optional{controller.close_ready()}; }, [](bool ready) { return ready; }));
            return;
        }
        REQUIRE(controller.set_transmit_enabled(false).status == ModuleStatus::ok);
        REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
        const auto resumed = await_snapshot(station, [&](const auto& state)
        {
            return state.transmit_armed && state.link == StationLinkPhase::idle && state.scan == StationScanPhase::scanning &&
                   state.current_channel && state.current_channel != callable.current_channel;
        });
        CHECK(resumed.detail.find("Scanning resumed") != std::string::npos);
        static_cast<void>(await_exchange([&](const auto& snapshot)
        {
            return std::ranges::any_of(snapshot.history.exchanges, [&](const auto& record)
            {
                return record.peer == "SILENT" && record.local_origin && !record.restored &&
                    record.confirmed_frequency_hz == callable.confirmed_frequency_hz &&
                    record.outcome == StationExchangeOutcome::cancelled && record.detail == "stopped by operator";
            });
        }));
        static_cast<void>(await_snapshot(audio, [](const auto& state) { return state.playback_owner.empty(); }));
        CHECK(radio_state()->state == RadioPanelState::receive_confirmed);
        controller.request_close();
        static_cast<void>(await_snapshot([&] { return std::optional{controller.close_ready()}; }, [](bool ready) { return ready; }));
        return;
    }
    if (mode == DemoCall::lqa)
    {
        // Each sounding must acquire real output ownership, consume its PCM and
        // retire that grant before the next operation. The private peer pumps
        // one hardware-shaped block per capture tick, including under FIFO
        // backpressure; Finish alone never fabricates played completion.
        bool saw_pending_pcm = false;
        for (const auto kind : {StationSounding::twas, StationSounding::tis})
        {
            const auto ready = await_snapshot(station,
                                              [kind](const auto& state)
                                              {
                                                  const auto action = kind == StationSounding::twas ? StationAction::sound_twas : StationAction::sound_tis;
                                                  return state.actions[static_cast<std::size_t>(action)].available;
                                              });
            CHECK(ready.current_channel == held.current_channel);
            REQUIRE(controller.sound(ready.command_scope, kind).status == ModuleStatus::ok);
            const auto transmitting = await_snapshot(audio, [](const auto& state) { return !state.playback_owner.empty(); });
            REQUIRE(transmitting.tx_software_level.adjustment.available);
            REQUIRE(transmitting.rx_software_level.adjustment.available);
            CHECK_FALSE(transmitting.adjusted_rx_meter);
            REQUIRE_FALSE(transmitting.subscribers.empty());
            REQUIRE(controller.set_tx_software_level(transmitting.native.playback_stream, 9000U).status == ModuleStatus::ok);
            REQUIRE(controller.set_rx_software_level(transmitting.input.source, transmitting.subscribers.front().id, 9000U).status == ModuleStatus::ok);
            const auto adjusted = await_snapshot(audio, [](const auto& state) {
                return state.tx_software_level.applied_level == 9000U && state.rx_software_level.applied_level == 9000U &&
                       !state.tx_software_level.pending && !state.rx_software_level.pending;
            });
            CHECK(adjusted.native.playback_stream == transmitting.native.playback_stream);
            CHECK(adjusted.input.source == transmitting.input.source);
            // NORTH occupies two words. Seven whole repeats meet a 5 s target.
            constexpr std::uint64_t sounding_frames = 7U * 2U * 392U * 48U;
            static_cast<void>(await_snapshot(audio, [&](const auto& state)
            {
                if (state.playback && state.playback->submitted_frames > state.playback->played_frames)
                {
                    saw_pending_pcm = true;
                }
                return state.playback && state.playback->submitted_frames == sounding_frames;
            }));
            const auto done = await_snapshot(audio, [](const auto& state) { return state.playback_owner.empty(); });
            CHECK(done.input.source == captured.input.source);
            const auto station_done = controller.station_snapshot_after(0U);
            const auto radio_done = controller.radio_snapshot_after(0U);
            INFO("Audio retirement: " << done.status << "; fault=" << done.fault);
            if (done.playback)
            {
                UNSCOPED_INFO("Playback phase=" << static_cast<unsigned>(done.playback->phase) << " submitted=" << done.playback->submitted_frames << " played=" << done.playback->played_frames
                                                << " fault=" << static_cast<unsigned>(done.playback->fault));
            }
            if (station_done)
            {
                UNSCOPED_INFO("Station retirement: " << station_done->detail << "; armed=" << station_done->transmit_armed);
            }
            if (radio_done)
            {
                UNSCOPED_INFO("Radio retirement: " << radio_done->status << "; fault=" << radio_done->fault);
            }
            evidence.await(kind == StationSounding::twas ? "decoded-twas\n" : "decoded-tis\n");
            evidence.await(kind == StationSounding::twas ? "closed-twas\n" : "closed-tis\n");
        }
        CHECK(saw_pending_pcm);
    }

    const auto action = mode == DemoCall::amd ? StationAction::call_with_message : StationAction::call;
    const auto callable = await_snapshot(station, [action](const auto& state)
    {
        return state.actions[static_cast<std::size_t>(action)].available;
    });
    if (mode == DemoCall::amd)
    {
        REQUIRE(controller.call_with_message(callable.command_scope, "BRAVO", "HI PAUL@ 73").status == ModuleStatus::ok);
    }
    else
    {
        REQUIRE(controller.call(callable.command_scope, "BRAVO", true).status == ModuleStatus::ok);
    }
    // The 5 s setting rounds up to 13 prefix words. Each peer consumes two
    // address words, the destination is sent twice, and the CMD tail is intact.
    const auto outgoing_frames = (13U + 6U + (mode == DemoCall::amd ? 4U : 1U)) * 392U * 48U;
    {
        // The reviewer's open question lives on this await, so it keeps a
        // diagnostic trace: every playback token transition with the counts
        // at that moment, the maxima ever seen, the final playback state and
        // the peer evidence. The assertion itself is unchanged.
        std::string trace;
        std::uint64_t max_submitted{};
        std::uint64_t max_played{};
        std::optional<AudioPlaybackToken> seen_token;
        const auto note = [&](const auto& state)
        {
            if (!state.playback)
            {
                if (seen_token)
                {
                    trace += " [playback cleared]";
                    seen_token.reset();
                }
                return false;
            }
            const auto& playback = *state.playback;
            max_submitted = std::max(max_submitted, playback.submitted_frames);
            max_played = std::max(max_played, playback.played_frames);
            if (!seen_token || !(*seen_token == playback.token))
            {
                seen_token = playback.token;
                trace += " [token stream=" + std::to_string(playback.token.stream) + " request=" + std::to_string(playback.token.request) +
                         " phase=" + std::to_string(static_cast<unsigned>(playback.phase)) + " submitted=" + std::to_string(playback.submitted_frames) +
                         " played=" + std::to_string(playback.played_frames) + " owner=" + state.playback_owner + "]";
            }
            return playback.submitted_frames == outgoing_frames;
        };
        auto observed = audio();
        const auto trace_deadline = std::chrono::steady_clock::now() + 20s;
        bool complete = observed && note(*observed);
        while (!complete && std::chrono::steady_clock::now() < trace_deadline)
        {
            std::this_thread::sleep_for(1ms);
            observed = audio();
            complete = observed && note(*observed);
        }
        if (observed && observed->playback)
        {
            trace += " [final phase=" + std::to_string(static_cast<unsigned>(observed->playback->phase)) + " submitted=" + std::to_string(observed->playback->submitted_frames) +
                     " played=" + std::to_string(observed->playback->played_frames) + " fault=" + std::to_string(static_cast<int>(observed->playback->fault)) + "]";
        }
        INFO("Outgoing playback trace (expected submitted=" << outgoing_frames << " max submitted=" << max_submitted << " max played=" << max_played << "):" << trace);
        INFO("Peer evidence at this point:\n" << evidence.read());
        if (const auto at_await = station())
        {
            INFO("Station link=" << static_cast<unsigned>(at_await->link) << " peer=" << at_await->peer << " detail=" << at_await->detail);
        }
        REQUIRE(complete);
    }
    // The RUNTIME's own exchange record, produced by the real call above:
    // request_sent only once the request fully played and unkeyed.
    static_cast<void>(await_exchange([&](const auto& snapshot)
    {
        const auto* record = bravo_record(snapshot);
        return record != nullptr && record->local_origin && record->lqa_requested == (mode == DemoCall::lqa) &&
               record->outcome == StationExchangeOutcome::request_sent;
    }));
    auto observed_link = station();
    const auto link_deadline = std::chrono::steady_clock::now() + 20s;
    while ((!observed_link || observed_link->link != StationLinkPhase::linked || observed_link->peer != "BRAVO") && std::chrono::steady_clock::now() < link_deadline)
    {
        std::this_thread::sleep_for(1ms);
        observed_link = station();
    }
    REQUIRE(observed_link.has_value());
    INFO("Peer evidence: " << evidence.read());
    INFO("Station: " << observed_link->detail);
    if (const auto received = controller.snapshot_after(0U))
    {
        UNSCOPED_INFO("ALE route=" << received->ale_route_status << " processed=" << received->processed_frames << " source_drops=" << received->ale_dropped_source_frames
                                   << " gaps=" << received->ale_source_gap_events);
        for (const auto& observation : received->activity())
        {
            UNSCOPED_INFO("RX kind=" << static_cast<unsigned>(observation.kind) << " origin=" << observation.origin_address.data() << " destination=" << observation.destination_address.data()
                                     << " sample=" << observation.sample_index);
            if (observation.frame)
            {
                const auto& frame = *observation.frame;
                UNSCOPED_INFO("Frame conclusion=" << static_cast<unsigned>(frame.conclusion) << " origin_complete=" << frame.origin_complete << " destination_complete=" << frame.destination_complete
                                                  << " acquired_mid_chain=" << frame.acquired_mid_chain << " chain_broken=" << frame.chain_broken << " truncated=" << frame.truncated
                                                  << " words=" << frame.raw_word_count);
            }
        }
    }
    REQUIRE(observed_link->link == StationLinkPhase::linked);
    REQUIRE(observed_link->peer == "BRAVO");
    const auto linked = *observed_link;
    CHECK(linked.current_channel == held.current_channel);
    evidence.await("linked\n");
    evidence.await("closed-twas\n", "linked\n");
    if (mode == DemoCall::amd)
    {
        // The final space is wire padding. The literal '@' came from the draft.
        evidence.await("decoded-amd|NORTH|BRAVO|HI PAUL@ 73 |\n");
        CHECK_FALSE(linked.peer_lqa.has_value());
        const auto message_ready = await_snapshot(station, [](const auto& state)
        {
            return state.link == StationLinkPhase::linked && state.peer == "BRAVO" &&
                   state.actions[static_cast<std::size_t>(StationAction::send_message)].available;
        });
        CHECK(controller.send_message(message_ready.command_scope, "OTHER", "LINKED HELLO").status == ModuleStatus::stale);
        REQUIRE(controller.send_message(message_ready.command_scope, "BRAVO", "LINKED HELLO").status == ModuleStatus::ok);
        const auto transmitted = await_snapshot(station, [](const auto& state) { return state.message == StationMessagePhase::transmitted; });
        CHECK(transmitted.link == StationLinkPhase::linked);
        CHECK(transmitted.peer == "BRAVO");
        // The peer's normal receive framer publishes this message whole: since the core keeps a
        // transmission's first word after quiet (modem-core-full#267) it is no longer a recovered
        // partial frame with unconfirmed validity. Its link guard is unchanged.
        constexpr std::string_view received_message = "observed-linked-amd|NORTH|BRAVO|LINKED HELLO|whole|complete|valid|\n";
        evidence.await(received_message, "linked\n");
        // Wait for the peer's existing burst closure before the next operator transmission.
        evidence.await("closed-tis\n", received_message);
    }
    else
    {
        REQUIRE(linked.peer_lqa.has_value());
    }
    // No fabricated measured BER/SINAD is asserted: the peer reports what the
    // real core exchange supplies, including an honest unmeasured report.
    // The record advanced with the REAL link: linked, and in lqa mode the
    // peer's own directed report attached to THIS exchange.
    static_cast<void>(await_exchange([&](const auto& snapshot)
    {
        const auto* record = bravo_record(snapshot);
        if (record == nullptr || !record->local_origin)
        {
            return false;
        }
        if (mode == DemoCall::lqa)
        {
            // The peer's report rides the RESPONSE, before our acknowledgment
            // completes the link, so the record may already rest at linked
            // with the directed report attached. A directed LQA call then ends
            // its own link, so by now the record may rest at unlinked too.
            return (record->outcome == StationExchangeOutcome::linked || record->outcome == StationExchangeOutcome::peer_report_received || record->outcome == StationExchangeOutcome::unlinked) &&
                   record->peer_report.has_value();
        }
        return record->outcome == StationExchangeOutcome::linked && !record->peer_report.has_value();
    }));
    if (mode == DemoCall::lqa)
    {
        // A directed LQA call ends its own link: no operator Unlink. This
        // station sends the termination one frame gap after its
        // acknowledgment, the peer hears it as a second frame and unlinks,
        // and the channel the operator held is still held.
        static_cast<void>(await_snapshot(station, [](const auto& state) { return state.link == StationLinkPhase::idle; }));
        evidence.await("unlinked\n");
        const auto after_unlink =
            await_snapshot(station, [&](const auto& state)
                           { return state.link == StationLinkPhase::idle && state.scan == StationScanPhase::manual_hold && state.current_channel && state.current_channel == held.current_channel; });
        CHECK(after_unlink.transmit_armed);
        CHECK(after_unlink.detail == "Link ended after the LQA exchange.");
    }
    else
    {
        const auto unlink_ready = await_snapshot(
            station, [](const auto& state) { return state.link == StationLinkPhase::linked && state.peer == "BRAVO" && state.actions[static_cast<std::size_t>(StationAction::unlink)].available; });
        REQUIRE(controller.unlink(unlink_ready.command_scope).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state) { return state.link == StationLinkPhase::idle; }));
        evidence.await("unlinked\n");
        const auto after_unlink = await_snapshot(
            station, [&](const auto& state)
            { return state.link == StationLinkPhase::idle && state.scan == StationScanPhase::scanning && state.current_channel && state.current_channel != unlink_ready.current_channel; });
        CHECK(after_unlink.transmit_armed);
        CHECK(after_unlink.detail == "Link ended. Scanning resumed.");
    }

    // V1-02 end to end: the exchange the REAL flow above produced, closed by
    // the operator's unlink (in lqa mode, by the call's own termination) as
    // unlinked, with its event-time identities and confirmed frequency - and
    // in lqa mode the peer's directed report.
    const auto ended = await_exchange([&](const auto& snapshot)
    {
        const auto* record = bravo_record(snapshot);
        return record != nullptr && record->outcome == StationExchangeOutcome::unlinked;
    });
    const auto* unlinked_record = bravo_record(ended);
    REQUIRE(unlinked_record != nullptr);
    const auto remembered = *unlinked_record;
    CHECK(remembered.own_address == "NORTH");
    CHECK(remembered.local_origin);
    CHECK(remembered.lqa_requested == (mode == DemoCall::lqa));
    REQUIRE(remembered.confirmed_frequency_hz.has_value());
    CHECK(*remembered.confirmed_frequency_hz == *held.confirmed_frequency_hz);
    CHECK_FALSE(remembered.evidence_incomplete);
    CHECK(remembered.started_utc_ms != 0);
    CHECK(remembered.peer_report.has_value() == (mode == DemoCall::lqa));
    // Durability WITHOUT another exchange: polling is a reader; the
    // asynchronous writer alone makes the history durable.
    static_cast<void>(await_exchange([](const auto& snapshot)
    {
        return snapshot.history.persistence.phase == ExchangePersistPhase::written;
    }));
    // The same file restores into a FRESH history as display-only rows that
    // preserve what actually happened: peer, direction, frequency, report.
    AleExchangeHistory fresh;
    REQUIRE(fresh.load(history_file) == ModuleStatus::ok);
    const auto restored_rows = fresh.snapshot();
    const auto restored_match = std::ranges::find_if(restored_rows.exchanges, [&](const auto& row) { return row.exchange_id == remembered.exchange_id; });
    REQUIRE(restored_match != restored_rows.exchanges.end());
    CHECK(restored_match->restored);
    CHECK(restored_match->peer == remembered.peer);
    CHECK(restored_match->own_address == remembered.own_address);
    CHECK(restored_match->local_origin == remembered.local_origin);
    CHECK(restored_match->outcome == StationExchangeOutcome::unlinked);
    CHECK(restored_match->confirmed_frequency_hz == remembered.confirmed_frequency_hz);
    CHECK(restored_match->lqa_requested == remembered.lqa_requested);
    REQUIRE(restored_match->peer_report.has_value() == remembered.peer_report.has_value());
    if (remembered.peer_report)
    {
        CHECK(restored_match->peer_report->ber_code == remembered.peer_report->ber_code);
        CHECK(restored_match->peer_report->sinad_db == remembered.peer_report->sinad_db);
        CHECK(restored_match->peer_report->multipath_ms == remembered.peer_report->multipath_ms);
    }
    CHECK(fresh.highest_exchange_id() >= remembered.exchange_id);

    if (mode == DemoCall::amd)
    {
        // A SECOND exchange, retired mid-call by the OPERATOR through the
        // public stop path (the output abort): the record must say cancelled
        // by the operator, never a station fault.
        REQUIRE(controller.scan(StationScanAction::hold).status == ModuleStatus::ok);
        const auto again = await_snapshot(station, [](const auto& state)
        {
            return state.scan == StationScanPhase::manual_hold &&
                   state.actions[static_cast<std::size_t>(StationAction::call)].available;
        });
        const auto before_second = audio();
        REQUIRE(controller.call(again.command_scope, "BRAVO", false).status == ModuleStatus::ok);
        const auto calling = await_snapshot(audio, [&](const auto& state)
        {
            return state.playback.has_value() && !state.playback_owner.empty() &&
                   (!before_second || !before_second->playback || !(state.playback->token == before_second->playback->token));
        });
        REQUIRE(controller.abort_playback(calling.playback->token).status == ModuleStatus::ok);
        const auto stopped_exchange = await_exchange([&](const auto& snapshot)
        {
            const auto* record = bravo_record(snapshot);
            return record != nullptr && record->exchange_id != remembered.exchange_id && record->outcome == StationExchangeOutcome::cancelled;
        });
        const auto* cancelled_record = bravo_record(stopped_exchange);
        REQUIRE(cancelled_record != nullptr);
        CHECK(cancelled_record->detail == "stopped by operator");
        CHECK(cancelled_record->local_origin);
        // Scanning resumes so the shared tail below finds its usual state;
        // the retire's cleanup can briefly hold the action unavailable.
        static_cast<void>(await_snapshot(station, [&](const auto& state) { return allowed(state, StationAction::scan_start); }));
        REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state) { return state.scan == StationScanPhase::scanning; }));
    }

    if (mode == DemoCall::lqa)
    {
        // BRAVO receives PCM for this call too, but will not answer another address.
        // The channel is still held from the LQA call, so there is nothing to hold again.
        const auto unanswered = await_snapshot(station, [](const auto& state)
        {
            return state.scan == StationScanPhase::manual_hold &&
                state.actions[static_cast<std::size_t>(StationAction::call)].available;
        });
        REQUIRE(controller.call(unanswered.command_scope, "SILENT", false).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state)
        {
            return state.link == StationLinkPhase::waiting_for_response;
        }));
        const auto after_timeout = await_snapshot(station, [&](const auto& state)
        {
            return state.link == StationLinkPhase::idle && state.scan == StationScanPhase::scanning &&
                state.current_channel && state.current_channel != unanswered.current_channel;
        });
        CHECK(after_timeout.transmit_armed);
        CHECK(after_timeout.detail == "No complete ALE response arrived before the link deadline. Scanning resumed.");
    }

    REQUIRE(controller.scan(StationScanAction::stop).status == ModuleStatus::ok);
    static_cast<void>(await_snapshot(station, [](const auto& state)
    {
        return state.scan == StationScanPhase::stopped && state.transmit_armed;
    }));
    const auto retired = await_snapshot(audio, [](const auto& state) { return state.playback_owner.empty(); });
    CHECK(retired.input.source == captured.input.source);
    CHECK(retired.input.delivered_frames > captured.input.delivered_frames);
    CHECK(retired.input.discarded_frames == 0U);
    CHECK(retired.input.overrun_events == 0U);
    const auto final_view = controller.snapshot_after(0U);
    REQUIRE(final_view.has_value());
    CHECK(final_view->ale_dropped_source_frames == 0U);
    CHECK(final_view->ale_source_gap_events == 0U);

    if (mode == DemoCall::amd)
    {
        // An entirely silent capture stall can stop the station from the
        // supervisor while the native input still reports Running.
        static_cast<void>(await_snapshot(station, [&](const auto& state) { return allowed(state, StationAction::scan_start); }));
        REQUIRE(controller.scan(StationScanAction::start).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [&](const auto& state) { return allowed(state, StationAction::scan_hold); }));
        REQUIRE(controller.scan(StationScanAction::hold).status == ModuleStatus::ok);
        REQUIRE(controller.set_transmit_enabled(true).status == ModuleStatus::ok);
        const auto fault_call = await_snapshot(station, [&](const auto& state) { return allowed(state, StationAction::call); });
        REQUIRE(controller.call(fault_call.command_scope, "SILENT", false).status == ModuleStatus::ok);
        static_cast<void>(await_snapshot(station, [](const auto& state) { return state.link == StationLinkPhase::waiting_for_response; }));

        REQUIRE(std::ofstream{stall_trigger}.is_open());
        static_cast<void>(await_exchange([](const auto& snapshot)
        {
            return std::ranges::any_of(snapshot.history.exchanges, [](const auto& record)
            {
                return record.peer == "SILENT" && record.local_origin && !record.restored &&
                       record.outcome == StationExchangeOutcome::failed && record.detail == "station fault retired the exchange";
            });
        }));
        const auto recovered = await_snapshot(audio, [&](const auto& state)
        {
            return state.recoveries == 1U && state.input.phase == AudioStreamPhase::running && state.input.source != retired.input.source;
        });
        CHECK(recovered.last_recovery_failure == "The sound card stopped delivering audio.");
        const auto post_stall = station();
        REQUIRE(post_stall);
        CHECK(post_stall->transmit_armed); // the saved selection survives a host fault
        CHECK_FALSE(allowed(*post_stall, StationAction::call));
        CHECK_FALSE(allowed(*post_stall, StationAction::sound_tis));
    }

    controller.request_close();
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!controller.close_ready() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(controller.close_ready());
}
TEST_CASE("Operator demo scans and exchanges encoded audio with a software peer", "[standalone-terminal][standalone-st08]")
{
    run_demo(DemoCall::lqa);
}

TEST_CASE("Operator demo calls with AMD and resumes scan after unlink", "[standalone-terminal][standalone-st08b]")
{
    run_demo(DemoCall::amd);
}

TEST_CASE("Operator scan recovers from a capture gap and continues cycling", "[standalone-terminal][standalone-st08]")
{
    run_demo(DemoCall::idle_scan_gap);
}

TEST_CASE("Global TX changes while scanning and a rapid re-enable cannot erase active TX cleanup", "[standalone-terminal][standalone-st08][global-tx]")
{
    run_demo(DemoCall::tx_permission);
}

TEST_CASE("Global TX selection survives an active TX fault but needs fresh receive admission", "[standalone-terminal][standalone-st08][global-tx]")
{
    run_demo(DemoCall::tx_fault);
}

} // namespace
} // namespace modem_test
