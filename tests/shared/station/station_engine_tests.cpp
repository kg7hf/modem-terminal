/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/station/station_engine.hpp"

#include "modem/m141/modulation/ale_tx_render_host.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The station engine, driven through a fake Environment: no radio, no sound
// card, no thread, no file. These cases show the engine runs on its own
// and make the choices the screen and a remote controller will both read.

namespace modem_test
{
using namespace ::modem_app;
using namespace ::modem_app::station;
using CoreStatus = ::modem::common::Status;
using CoreCode = ::modem::common::StatusCode;

namespace
{

constexpr std::uint64_t channel_hz = 7'102'000U;

class FakeClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {time, {}}; }
    std::chrono::steady_clock::time_point time{std::chrono::steady_clock::time_point{} + std::chrono::seconds{100}};
};

// Device calls succeed at once unless the test holds close pending. The fake
// records requests and delivers one decoded frame at a time.
class FakeEnvironment final : public Environment
{
public:
    // Radio and capture facts the test can change.
    RadioView radio_state{RadioPhase::receive_confirmed, channel_hz, false, true};
    bool live_input{true};
    bool output_usable{true};
    CoreStatus close_outcome{};
    std::optional<ProtocolFrame> incoming{};
    // A played transmission reports its last buffer returned, so the leg completes.
    bool complete_playback{};
    bool playback_fails{};
    // Receive has not been admitted again after a transmission.
    bool rx_wait{};

    // What the engine did.
    std::vector<std::string> calls;
    std::size_t prepared_samples{};
    bool keyed{};
    bool closed{};
    bool scan_preparing{}; // The radio reports its scan preparation still under way.
    bool receive_fencing{}; // The receive route reports its fence still under way.
    bool quiet_channel{};   // The capture reports the admitted channel settled, with no signal on it.

    [[nodiscard]] std::uint64_t issue_identity() noexcept override { return ++mIdentity; }

    [[nodiscard]] bool available() const noexcept override { return radio_state.phase == RadioPhase::receive_confirmed; }
    [[nodiscard]] RadioView radio() const noexcept override { return radio_state; }
    [[nodiscard]] bool output_ready() const noexcept override { return output_usable; }
    [[nodiscard]] bool live_input_ready() const noexcept override { return live_input; }
    [[nodiscard]] bool output_active() const noexcept override { return keyed && !closed; }
    [[nodiscard]] bool waiting_rx() const noexcept override { return rx_wait; }
    [[nodiscard]] bool receive_fenced() const noexcept override { return false; }
    [[nodiscard]] std::uint64_t receive_generation() const noexcept override { return mGeneration; }
    [[nodiscard]] std::uint64_t source_gaps() const noexcept override { return 0U; }
    void mark_capture_source() noexcept override {}
    [[nodiscard]] bool capture_source_matches() const noexcept override { return true; }

    [[nodiscard]] CoreStatus prepare_scan(std::optional<std::uint64_t>) noexcept override
    {
        const auto noted = note("prepare_scan");
        return scan_preparing ? CoreStatus{CoreCode::busy, "The radio is still preparing the scan"} : noted;
    }
    [[nodiscard]] CoreStatus end_scan() noexcept override { return note("end_scan"); }
    [[nodiscard]] CoreStatus retire_tune() noexcept override { return CoreStatus::success(); }
    [[nodiscard]] CoreStatus refresh_receive() noexcept override { return note("refresh_receive"); }
    [[nodiscard]] CoreStatus service_receive() noexcept override { return CoreStatus::success(); }
    void service_playback() noexcept override {}
    [[nodiscard]] FramePoll poll_frame(ProtocolFrame& frame) noexcept override
    {
        if (!incoming)
        {
            return FramePoll::empty;
        }
        frame = *incoming;
        incoming.reset();
        return FramePoll::frame;
    }

    // The scan radio and capture.
    [[nodiscard]] ::modem::common::Result<AleConfirmedTune> tune_usb(std::uint64_t hz) noexcept override { return AleConfirmedTune{hz, true}; }
    [[nodiscard]] CoreStatus configure_channels(std::span<const AleScanChannel>) noexcept override { return CoreStatus::success(); }
    [[nodiscard]] CoreStatus suspend_samples() noexcept override
    {
        return receive_fencing ? CoreStatus{CoreCode::busy, "The receive route is still being fenced"} : CoreStatus::success();
    }
    [[nodiscard]] ::modem::common::Result<std::uint64_t> admit_channel(std::size_t) noexcept override
    {
        mGeneration = ++mIdentity;
        return mGeneration;
    }
    [[nodiscard]] std::optional<AleScanActivity> activity() const noexcept override { return quiet_channel ? std::optional{AleScanActivity{mGeneration, 1U, false}} : std::nullopt; }
    [[nodiscard]] CoreStatus capture_health() noexcept override { return CoreStatus::success(); }

    // The playback port.
    [[nodiscard]] CoreStatus prepare(std::string_view, std::span<const float> samples) noexcept override
    {
        prepared_samples = samples.size();
        return note("prepare");
    }
    [[nodiscard]] CoreStatus confirm_channel(std::uint64_t) noexcept override { return CoreStatus::success(); }
    [[nodiscard]] CoreStatus mute_receive(bool) noexcept override { return CoreStatus::success(); }
    [[nodiscard]] CoreStatus key(std::optional<std::uint32_t>) noexcept override
    {
        keyed = true;
        closed = false;
        return note("key");
    }
    [[nodiscard]] bool key_expired() const noexcept override { return false; }
    [[nodiscard]] CoreStatus play() noexcept override { return note("play"); }
    [[nodiscard]] AlePlaybackProgress progress() const noexcept override
    {
        if (playback_fails)
        {
            return {0U, 0U, true};
        }
        return complete_playback ? AlePlaybackProgress{1U, 1U, false} : AlePlaybackProgress{};
    }
    [[nodiscard]] CoreStatus unkey() noexcept override { return note("unkey"); }
    [[nodiscard]] CoreStatus close() noexcept override
    {
        static_cast<void>(note("close"));
        closed = close_outcome.is_ok();
        return close_outcome;
    }

private:
    [[nodiscard]] CoreStatus note(const char* what)
    {
        calls.emplace_back(what);
        return CoreStatus::success();
    }

    std::uint64_t mIdentity{};
    std::uint64_t mGeneration{};
};

class Recorder final : public ExchangeObserver
{
public:
    void on_exchange(const ExchangeNotice& notice) noexcept override { notices.push_back(notice); }
    std::vector<ExchangeNotice> notices;
};

Settings one_channel_record()
{
    Settings settings{};
    REQUIRE(settings.profile_id.assign("standalone"));
    REQUIRE(settings.profile_name.assign("Test station"));
    REQUIRE(settings.own.assign("KG7HF"));
    Channel channel{};
    REQUIRE(channel.id.assign("ch1"));
    REQUIRE(channel.name.assign("Fixture"));
    channel.frequency_hz = channel_hz;
    channel.tx_allowed = true;
    REQUIRE(settings.channels.push_back(channel));
    Group group{};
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

ProtocolFrame incoming_call(std::string_view own)
{
    using namespace ::modem::m141;
    Ale2GFrame outgoing;
    REQUIRE(ale_build_individual_call(outgoing, own, "K1ABC", ale_default_scanning_words, Ale2GWordType::tis).is_ok());
    Ale2GFrameAssembler assembler;
    std::size_t symbol = ale_symbols_per_word;
    for (const auto word : outgoing.words())
    {
        Ale2GReceivedWord received{};
        received.word = word;
        received.symbol_index = symbol;
        REQUIRE_FALSE(assembler.add(received));
        symbol += ale_symbols_per_word;
    }
    REQUIRE(assembler.flush());
    return {assembler.completed(), {}};
}

const ActionView& action_of(const EngineView& view, Action action)
{
    return view.actions[static_cast<std::size_t>(action)];
}

// An engine with a fake environment, one channel applied and the station
// address set.
struct Station
{
    FakeClock clock;
    FakeEnvironment environment;
    ::modem::m141::AleHostTxStorage storage;
    Engine engine{environment, clock, storage.view()};
    Recorder recorder;

    Station()
    {
        engine.set_observer(&recorder);
        REQUIRE(engine.apply(one_channel_record()).status == CommandStatus::ok);
    }

    // Starts the scan, lets the channel settle and holds it.
    void hold_channel()
    {
        REQUIRE(engine.perform(Action::scan_start, 0U, {}, false, {}, 30U, 30U).status == CommandStatus::ok);
        engine.step(); // fence, prepare, tune
        clock.time += std::chrono::milliseconds{100};
        engine.step(); // settle, admit
        REQUIRE(engine.view().scan == ScanPhase::scanning);
        REQUIRE(engine.perform(Action::scan_hold, 0U, {}, false, {}, 30U, 30U).status == CommandStatus::ok);
        engine.step(); // tell the link about the held channel
    }
};

} // namespace

TEST_CASE("A station with nothing applied says why each action is out of reach, with typed reasons", "[remote-ale-p2][engine]")
{
    FakeClock clock;
    FakeEnvironment environment;
    ::modem::m141::AleHostTxStorage storage;
    Engine engine{environment, clock, storage.view()};

    const auto view = engine.view();
    CHECK_FALSE(action_of(view, Action::scan_start).available);
    CHECK(action_of(view, Action::scan_start).inhibit == Inhibit::no_channel);
    CHECK_FALSE(action_of(view, Action::call).available);
    // A call needs no held channel on a stopped scan; what this station lacks first is its own address.
    CHECK(action_of(view, Action::call).inhibit == Inhibit::station_unconfigured);
    CHECK_FALSE(action_of(view, Action::sound_twas).available);
    CHECK(action_of(view, Action::sound_twas).inhibit == Inhibit::group_denied);
    CHECK_FALSE(action_of(view, Action::unlink).available);
    CHECK(action_of(view, Action::unlink).inhibit == Inhibit::busy);
    // Nothing to stop and TX already enabled: not available, not blocked, redundant.
    CHECK(action_of(view, Action::scan_stop).redundant);
    CHECK(action_of(view, Action::scan_stop).inhibit == Inhibit::none);
    CHECK(action_of(view, Action::arm_transmit).redundant);
    CHECK(action_of(view, Action::disarm_transmit).available);
    CHECK(engine.settings().tx_preference == view.transmit_armed);
    CHECK(engine.settings().auto_answer);
    CHECK(engine.settings().own.empty());
    CHECK(action_of(view, Action::configure_channels).available);
    for (const auto& action : view.actions)
    {
        // An available action has no inhibit and no sentence; every other one has a sentence.
        CHECK((action.available ? std::string_view{action.reason}.empty() : !std::string_view{action.reason}.empty()));
        CHECK((action.available ? action.inhibit == Inhibit::none : true));
    }
}

TEST_CASE("Scan start is held back for each device or setting it lacks", "[remote-ale-p2][engine]")
{
    Station station;
    CHECK(action_of(station.engine.view(), Action::scan_start).available);

    station.environment.live_input = false;
    CHECK(action_of(station.engine.view(), Action::scan_start).inhibit == Inhibit::radio_not_ready);
    station.environment.live_input = true;

    station.environment.radio_state.phase = RadioPhase::disconnected;
    CHECK(action_of(station.engine.view(), Action::scan_start).inhibit == Inhibit::radio_not_ready);
    station.environment.radio_state.phase = RadioPhase::cleanup_pending;
    CHECK(action_of(station.engine.view(), Action::scan_start).inhibit == Inhibit::cleanup_pending);
    station.environment.radio_state.phase = RadioPhase::receive_confirmed;

    station.environment.radio_state.in_flight = true;
    CHECK(action_of(station.engine.view(), Action::scan_start).inhibit == Inhibit::busy);
}

TEST_CASE("Applying settings activates its address and both automatic answer gates together", "[remote-ale-p2][engine]")
{
    Station station;
    auto settings = one_channel_record();
    REQUIRE(settings.own.assign("BRAVO"));
    SECTION("TX and automatic answer enabled") {}
    SECTION("TX permission disabled")
    {
        settings.tx_preference = false;
    }
    SECTION("Automatic answer disabled")
    {
        settings.auto_answer = false;
    }

    REQUIRE(station.engine.apply(settings).status == CommandStatus::ok);
    CHECK(station.engine.settings() == settings);
    CHECK(station.engine.own_address() == "BRAVO");
    CHECK(station.engine.view().transmit_armed == settings.tx_preference);
    CHECK(action_of(station.engine.view(), Action::scan_start).available);
    station.hold_channel();
    station.environment.incoming = incoming_call("BRAVO");
    station.engine.step();
    CHECK(station.environment.keyed == (settings.tx_preference && settings.auto_answer));
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("Applying settings is refused for an invalid record and while the station is busy", "[remote-ale-p2][engine]")
{
    Station station;
    const auto original = station.engine.settings();
    const auto initial_scope = station.engine.view().command_scope;
    auto changed = original;
    REQUIRE(changed.own.assign("BRAVO"));
    changed.tx_preference = false;
    changed.auto_answer = false;
    changed.channels.values()[0].frequency_hz = 1U;
    const auto refused = station.engine.apply(changed);
    CHECK(refused.status == CommandStatus::invalid);
    CHECK(refused.detail.view().find("frequencies") != std::string_view::npos);
    CHECK(station.engine.settings() == original);
    CHECK(station.engine.own_address() == original.own.view());
    CHECK(station.engine.view().transmit_armed == original.tx_preference);
    CHECK(station.engine.view().command_scope == initial_scope);

    station.hold_channel();
    const auto busy_scope = station.engine.view().command_scope;
    changed.channels.values()[0].frequency_hz = channel_hz;
    CHECK(station.engine.apply(changed).status == CommandStatus::busy);
    CHECK(station.engine.settings() == original);
    CHECK(station.engine.own_address() == original.own.view());
    CHECK(station.engine.view().transmit_armed == original.tx_preference);
    CHECK(station.engine.view().command_scope == busy_scope);
    CHECK_FALSE(action_of(station.engine.view(), Action::configure_channels).available);
    CHECK(action_of(station.engine.view(), Action::configure_channels).inhibit == Inhibit::busy);
    // Neither refusal changed the running station's identity or answer permission.
    station.environment.incoming = incoming_call("KG7HF");
    station.engine.step();
    CHECK(station.environment.keyed);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("Scalar identity and answer updates keep Settings readback coherent", "[remote-ale-p2][engine]")
{
    Station station;
    station.engine.set_identity("BRAVO");
    CHECK(station.engine.own_address() == "BRAVO");
    CHECK(station.engine.settings().own.view() == "BRAVO");
    station.engine.set_identity("not-an-address");
    CHECK(station.engine.settings().own.view() == "BRAVO");
    CHECK(station.engine.own_address() == "BRAVO");
    station.hold_channel();
    station.engine.set_identity("NORTH");
    CHECK(station.engine.settings().own.view() == "BRAVO");
    CHECK(station.engine.own_address() == "BRAVO");

    station.engine.set_answer_preference(false);
    CHECK_FALSE(station.engine.settings().auto_answer);
    CHECK(station.engine.settings().tx_preference);
    station.environment.incoming = incoming_call("BRAVO");
    station.engine.step();
    CHECK_FALSE(station.environment.keyed);
    station.engine.set_answer_preference(true);
    CHECK(station.engine.settings().auto_answer);
    station.environment.incoming = incoming_call("BRAVO");
    station.engine.step();
    CHECK(station.environment.keyed);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("An engine scans, holds, calls and stops with checked cleanup through a fake environment", "[remote-ale-p2][engine]")
{
    Station station;
    station.hold_channel();
    const auto held = station.engine.view();
    REQUIRE(held.current_channel.has_value());
    CHECK(*held.current_channel == 0U);
    CHECK(held.scan == ScanPhase::manual_hold);
    CHECK(action_of(held, Action::call).available);
    CHECK(action_of(held, Action::sound_tis).available);

    // A stale scope is refused before anything happens.
    const auto stale = station.engine.perform(Action::call, held.command_scope + 1U, "K1ABC", false, {}, 30U, 30U);
    CHECK(stale.status == CommandStatus::stale);

    const auto placed = station.engine.perform(Action::call, held.command_scope, "K1ABC", false, {}, 30U, 30U);
    REQUIRE(placed.status == CommandStatus::ok);
    // The call was rendered into the station's own storage and keyed.
    CHECK(station.environment.prepared_samples > 0U);
    CHECK(station.environment.prepared_samples <= ::modem::m141::ale_tx_max_samples);
    CHECK(station.environment.keyed);
    CHECK(station.engine.view().link == LinkPhase::calling);
    CHECK_FALSE(action_of(station.engine.view(), Action::call).available);

    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    CHECK(station.engine.idle());
    CHECK(station.environment.closed);
    CHECK(station.engine.view().scan == ScanPhase::stopped);

    // The one exchange was told to the observer as it happened, with the
    // facts of that moment.
    REQUIRE(station.recorder.notices.size() == 1U);
    const auto& notice = station.recorder.notices.front();
    CHECK(notice.exchange_id == 1U);
    CHECK(notice.outcome == ExchangeOutcome::cancelled);
    CHECK(notice.local_origin);
    CHECK(notice.own.view() == "KG7HF");
    CHECK(notice.peer.view() == "K1ABC");
    CHECK(notice.confirmed_hz == channel_hz);
    CHECK(notice.detail.view() == "stopped by operator");
}

// ---------------------------------------------------------------------------
// A call from a stopped scan.
// ---------------------------------------------------------------------------

namespace
{

constexpr std::uint64_t unlisted_hz = 14'109'000U;

std::size_t times(const FakeEnvironment& environment, std::string_view what)
{
    std::size_t count = 0U;
    for (const auto& call : environment.calls)
    {
        count += call == what ? 1U : 0U;
    }
    return count;
}

std::size_t first_of(const FakeEnvironment& environment, std::string_view what)
{
    for (std::size_t index = 0U; index < environment.calls.size(); ++index)
    {
        if (environment.calls[index] == what)
        {
            return index;
        }
    }
    return environment.calls.size();
}

// Turns of the station, each a tenth of a second later, until the condition holds.
template <typename Condition> bool turns_until(Station& station, Condition done, int limit = 40)
{
    for (int turn = 0; turn < limit && !done(); ++turn)
    {
        station.engine.step();
        station.clock.time += std::chrono::milliseconds{100};
    }
    return done();
}

CommandResult call_now(Station& station, std::string_view peer = "K1ABC", bool request_lqa = false)
{
    return station.engine.perform(Action::call, station.engine.view().command_scope, peer, request_lqa, {}, 30U, 30U);
}

// The record with a second channel that the selected network does not list.
Settings two_channel_record(bool second_tx_allowed)
{
    auto settings = one_channel_record();
    Channel other{};
    REQUIRE(other.id.assign("ch2"));
    REQUIRE(other.name.assign("Elsewhere"));
    other.frequency_hz = unlisted_hz;
    other.tx_allowed = second_tx_allowed;
    REQUIRE(settings.channels.push_back(other));
    return settings;
}

} // namespace

TEST_CASE("A call on a stopped scan takes the radio's frequency, and the station stops again when the exchange ends", "[remote-ale-p2][engine][stopped-call]")
{
    Station station;
    station.environment.complete_playback = true;
    const auto before = station.engine.view();
    REQUIRE(before.scan == ScanPhase::stopped);
    CHECK(action_of(before, Action::call).available);
    CHECK(action_of(before, Action::call).inhibit == Inhibit::none);
    CHECK(action_of(before, Action::call_with_message).available);
    // Sounding keeps its rule: a held channel.
    CHECK_FALSE(action_of(before, Action::sound_twas).available);

    const auto asked = call_now(station);
    REQUIRE(asked.status == CommandStatus::ok);
    CHECK(asked.detail.empty());
    // Nothing is keyed by the command. The exchange has its identity already, and
    // every action that would start something else waits.
    const auto taking = station.engine.view();
    CHECK_FALSE(station.environment.keyed);
    CHECK(taking.exchange_id == 1U);
    CHECK(taking.link == LinkPhase::idle);
    CHECK_FALSE(station.engine.idle());
    CHECK_FALSE(action_of(taking, Action::call).available);
    CHECK_FALSE(action_of(taking, Action::scan_start).available);
    CHECK_FALSE(action_of(taking, Action::scan_hold).available);
    CHECK_FALSE(action_of(taking, Action::scan_resume).available);
    CHECK(action_of(taking, Action::scan_stop).available);
    CHECK(station.recorder.notices.empty());

    // A call that arrives while the frequency is being taken is not answered:
    // the station's own call comes first.
    station.environment.incoming = incoming_call("KG7HF");
    REQUIRE(turns_until(station, [&] { return station.environment.keyed; }));
    // The radio was prepared and the frequency taken as Scan and Hold do it, before the key.
    CHECK(first_of(station.environment, "prepare_scan") < first_of(station.environment, "key"));
    const auto calling = station.engine.view();
    CHECK(calling.scan == ScanPhase::manual_hold);
    CHECK(calling.link == LinkPhase::calling);
    CHECK(calling.peer.view() == "K1ABC");
    REQUIRE(calling.current_channel.has_value());
    CHECK(*calling.current_channel == 0U); // the plan names this frequency
    CHECK(calling.confirmed_hz == channel_hz);
    CHECK_FALSE(action_of(calling, Action::scan_resume).available);
    CHECK_FALSE(action_of(calling, Action::call).available);

    // No station answers. The link's own deadline ends the exchange and the
    // station stops, with nothing asked of the operator.
    station.environment.incoming.reset();
    REQUIRE(turns_until(station, [&] { return station.engine.view().scan == ScanPhase::stopped && station.engine.idle(); }, 1200));
    const auto after = station.engine.view();
    CHECK(after.link == LinkPhase::idle);
    CHECK(after.exchange_id == 0U);
    CHECK(after.detail.view() == "No complete ALE response arrived before the link deadline.");
    CHECK(times(station.environment, "end_scan") == 1U);
    CHECK(station.environment.closed);
    REQUIRE(station.recorder.notices.size() == 2U);
    CHECK(station.recorder.notices[0].outcome == ExchangeOutcome::request_sent);
    CHECK(station.recorder.notices[0].exchange_id == 1U);
    CHECK(station.recorder.notices[0].local_origin);
    CHECK(station.recorder.notices[0].confirmed_hz == channel_hz);
    CHECK(station.recorder.notices[1].outcome == ExchangeOutcome::no_response);
    CHECK(station.recorder.notices[1].end == ExchangeEnd::response_timeout);
    CHECK(station.recorder.notices[1].peer.view() == "K1ABC");

    // The stop leaves no mark that holds the next call back.
    CHECK(action_of(after, Action::call).available);
    station.environment.keyed = false;
    REQUIRE(call_now(station).status == CommandStatus::ok);
    REQUIRE(turns_until(station, [&] { return station.environment.keyed; }));
    CHECK(station.engine.view().exchange_id == 2U);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    CHECK(station.engine.view().scan == ScanPhase::stopped);
    CHECK(station.recorder.notices.back().outcome == ExchangeOutcome::cancelled);
    CHECK(station.recorder.notices.back().end == ExchangeEnd::operator_stop);
}

TEST_CASE("A frequency the channel plan does not name can be called on from a stopped scan", "[remote-ale-p2][engine][stopped-call]")
{
    Station station;
    station.environment.radio_state.confirmed_hz = unlisted_hz; // the operator tuned the radio by hand
    const auto before = station.engine.view();
    CHECK(action_of(before, Action::call).available);
    CHECK_FALSE(before.current_channel.has_value());

    REQUIRE(call_now(station, "K1ABC", true).status == CommandStatus::ok);
    REQUIRE(turns_until(station, [&] { return station.environment.keyed; }));
    const auto calling = station.engine.view();
    CHECK(calling.scan == ScanPhase::manual_hold);
    CHECK(calling.link == LinkPhase::calling);
    CHECK_FALSE(calling.current_channel.has_value()); // no plan channel is claimed for it
    CHECK(calling.confirmed_hz == unlisted_hz);

    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    CHECK(station.engine.view().scan == ScanPhase::stopped);
    REQUIRE(station.recorder.notices.size() == 1U);
    CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::cancelled);
    CHECK(station.recorder.notices.front().lqa_requested);
    CHECK(station.recorder.notices.front().confirmed_hz == unlisted_hz);
}

TEST_CASE("What the channel plan says of TX holds for a call from a stopped scan", "[remote-ale-p2][engine][stopped-call]")
{
    FakeClock clock;
    FakeEnvironment environment;
    ::modem::m141::AleHostTxStorage storage;
    Engine engine{environment, clock, storage.view()};
    const auto call_state = [&] { return action_of(engine.view(), Action::call); };

    SECTION("the plan names the radio's frequency with TX off")
    {
        auto record = one_channel_record();
        record.channels.values()[0].tx_allowed = false;
        REQUIRE(engine.apply(record).status == CommandStatus::ok);
        CHECK_FALSE(call_state().available);
        CHECK(call_state().inhibit == Inhibit::channel_denied);
        CHECK(std::string_view{call_state().reason} == "The ALE channel plan does not allow TX on the radio's frequency.");
    }
    SECTION("a channel outside the selected network has TX off, and the radio is on it")
    {
        REQUIRE(engine.apply(two_channel_record(false)).status == CommandStatus::ok);
        environment.radio_state.confirmed_hz = unlisted_hz;
        CHECK_FALSE(call_state().available);
        CHECK(call_state().inhibit == Inhibit::channel_denied);
    }
    SECTION("a channel outside the selected network has TX on, and the radio is on it")
    {
        REQUIRE(engine.apply(two_channel_record(true)).status == CommandStatus::ok);
        environment.radio_state.confirmed_hz = unlisted_hz;
        CHECK(call_state().available);
    }
    SECTION("the selected network has TX off: no frequency is allowed, in the plan or not")
    {
        auto record = one_channel_record();
        record.groups.values()[0].tx_allowed = false;
        REQUIRE(engine.apply(record).status == CommandStatus::ok);
        CHECK(call_state().inhibit == Inhibit::group_denied);
        environment.radio_state.confirmed_hz = unlisted_hz;
        CHECK_FALSE(call_state().available);
        CHECK(call_state().inhibit == Inhibit::group_denied);
    }
    // A refused call takes nothing: no radio preparation, no key, no exchange.
    if (!call_state().available)
    {
        CHECK(engine.perform(Action::call, engine.view().command_scope, "K1ABC", false, {}, 30U, 30U).status == CommandStatus::unavailable);
        CHECK(environment.calls.empty());
        CHECK(engine.view().exchange_id == 0U);
        CHECK(engine.idle());
    }
}

TEST_CASE("A stopped scan says what a call lacks, in the order an operator would put it right", "[remote-ale-p2][engine][stopped-call]")
{
    Station station;
    const auto call_state = [&] { return action_of(station.engine.view(), Action::call); };
    REQUIRE(call_state().available);

    SECTION("TX is off")
    {
        station.engine.set_transmit_permission(false);
        CHECK(call_state().inhibit == Inhibit::permission_off);
        CHECK(std::string_view{call_state().reason} == "Enable TX to call on the radio's frequency.");
    }
    SECTION("the receive route is not live")
    {
        station.environment.live_input = false;
        CHECK(call_state().inhibit == Inhibit::radio_not_ready);
        CHECK(std::string_view{call_state().reason} == "Enable the ALE receive route on a live 48 kHz mono PCM16 input.");
    }
    SECTION("the radio is not connected")
    {
        station.environment.radio_state.phase = RadioPhase::disconnected;
        CHECK(call_state().inhibit == Inhibit::radio_not_ready);
        CHECK(std::string_view{call_state().reason} == "Connect the radio on the Radio tab.");
    }
    SECTION("the radio is busy with another operation")
    {
        station.environment.radio_state.in_flight = true;
        CHECK(call_state().inhibit == Inhibit::busy);
    }
    SECTION("the radio has not confirmed a frequency")
    {
        station.environment.radio_state.confirmed_hz.reset();
        CHECK(call_state().inhibit == Inhibit::no_channel);
        CHECK(std::string_view{call_state().reason} == "The radio has not confirmed a frequency. Tune the radio, or hold a scan channel.");
    }
    SECTION("the audio output is not ready")
    {
        station.environment.output_usable = false;
        CHECK(call_state().inhibit == Inhibit::output_not_ready);
    }
    CHECK_FALSE(call_state().available);
    CHECK(call_now(station).status == CommandStatus::unavailable);
    CHECK(station.environment.calls.empty());
    CHECK(station.recorder.notices.empty());
}

TEST_CASE("A call from a stopped scan that cannot be placed is one ended exchange, and the station stops", "[remote-ale-p2][engine][stopped-call]")
{
    Station station;
    station.environment.complete_playback = true;
    REQUIRE(call_now(station).status == CommandStatus::ok);
    const auto stopped_again = [&] { return station.engine.view().scan == ScanPhase::stopped && station.engine.idle(); };

    SECTION("the audio output is lost before the call is placed")
    {
        station.environment.output_usable = false;
        REQUIRE(turns_until(station, stopped_again, 200));
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::failed);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::hard_failure);
        CHECK(station.recorder.notices.front().detail.view() == "The call was not made: the channel, the radio or the audio output did not become ready.");
        CHECK(station.engine.view().detail.view() == "The call was not made: the channel, the radio or the audio output did not become ready.");
    }
    SECTION("the radio is tuned away before the call is placed")
    {
        station.environment.radio_state.confirmed_hz = unlisted_hz;
        REQUIRE(turns_until(station, stopped_again, 200));
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::failed);
    }
    SECTION("the audio output is first ready after the bound has passed")
    {
        station.environment.output_usable = false;
        CHECK_FALSE(turns_until(station, stopped_again, 101)); // the last of these turns is at ten seconds exactly
        CHECK(station.recorder.notices.empty());
        // Ready on the first turn past the bound: the bound is read first, and nothing is keyed.
        station.environment.output_usable = true;
        REQUIRE(turns_until(station, stopped_again, 3));
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::failed);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::hard_failure);
        CHECK_FALSE(turns_until(station, [&] { return station.environment.keyed; }, 20));
    }
    SECTION("the receive route never finishes its fence")
    {
        station.environment.receive_fencing = true;
        CHECK_FALSE(turns_until(station, stopped_again, 100));
        CHECK(station.recorder.notices.empty());
        // The bound ends the call. The stop it starts needs the same fence, as an
        // operator's Stop does, so it stays owed for as long as the route will
        // not give it: the station reads retiring, and nothing is keyed.
        REQUIRE(turns_until(station, [&] { return !station.recorder.notices.empty(); }, 5));
        CHECK(times(station.environment, "prepare_scan") == 0U);
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::failed);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::hard_failure);
        CHECK(station.engine.view().link == LinkPhase::retiring);
        CHECK_FALSE(action_of(station.engine.view(), Action::call).available);
        CHECK_FALSE(turns_until(station, [&] { return station.environment.keyed; }, 20));
        // The route answers, and the operator's Stop finishes what is owed.
        station.environment.receive_fencing = false;
        REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
        CHECK(stopped_again());
        CHECK(station.recorder.notices.size() == 1U);
    }
    SECTION("the radio never finishes its scan preparation")
    {
        // The preparation ends each turn early for as long as it reads busy; the
        // bound on the call is read before it, so the call still ends on time.
        station.environment.scan_preparing = true;
        CHECK_FALSE(turns_until(station, stopped_again, 100)); // ten seconds: still inside the bound
        CHECK(station.recorder.notices.empty());
        REQUIRE(turns_until(station, stopped_again, 5));
        CHECK(times(station.environment, "prepare_scan") > 1U);
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::failed);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::hard_failure);
        CHECK(station.recorder.notices.front().detail.view() == "The call was not made: the channel, the radio or the audio output did not become ready.");
        // The radio's answer comes at last; the ended call is not placed by it.
        station.environment.scan_preparing = false;
        CHECK_FALSE(turns_until(station, [&] { return station.environment.keyed; }, 20));
        CHECK(station.engine.view().scan == ScanPhase::stopped);
    }
    SECTION("TX is disabled while the radio is still preparing the scan")
    {
        station.environment.scan_preparing = true;
        station.engine.step();
        station.engine.set_transmit_permission(false);
        REQUIRE(turns_until(station, stopped_again, 20));
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::cancelled);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::operator_stop);
        CHECK(station.engine.view().detail.view() == "TX was disabled; the call was not made.");
    }
    SECTION("the operator stops the station before the call is placed")
    {
        station.engine.step();
        REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
        CHECK(stopped_again());
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::cancelled);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::operator_stop);
        // The stopped call is not placed later.
        CHECK_FALSE(turns_until(station, [&] { return station.environment.keyed; }, 20));
    }
    SECTION("TX is disabled before the call is placed")
    {
        station.engine.step();
        station.engine.set_transmit_permission(false);
        REQUIRE(turns_until(station, stopped_again, 20));
        CHECK_FALSE(station.environment.keyed);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::cancelled);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::operator_stop);
        CHECK(station.engine.view().detail.view() == "TX was disabled; the call was not made.");
    }
    SECTION("TX is disabled and enabled again before the next turn, while the radio is still preparing the scan")
    {
        station.environment.scan_preparing = true;
        station.engine.step();
        station.engine.set_transmit_permission(false);
        // The call ended at the revocation; the permission given back does not revive it.
        REQUIRE(station.recorder.notices.size() == 1U);
        station.engine.set_transmit_permission(true);
        station.environment.scan_preparing = false;
        CHECK_FALSE(turns_until(station, [&] { return station.environment.keyed; }, 150));
        CHECK(stopped_again());
        CHECK(times(station.environment, "key") == 0U);
        REQUIRE(station.recorder.notices.size() == 1U);
        CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::cancelled);
        CHECK(station.recorder.notices.front().end == ExchangeEnd::operator_stop);
        // The station takes a new call afterwards, as from any stopped scan.
        CHECK(action_of(station.engine.view(), Action::call).available);
    }
    SECTION("the call is keyed and its playback fails")
    {
        station.environment.complete_playback = false;
        station.environment.playback_fails = true;
        REQUIRE(turns_until(station, stopped_again, 200));
        CHECK(station.environment.keyed);
        REQUIRE_FALSE(station.recorder.notices.empty());
        CHECK(station.recorder.notices.back().outcome == ExchangeOutcome::failed);
    }
    CHECK(station.recorder.notices.back().exchange_id == 1U);
    CHECK(station.recorder.notices.back().local_origin);
    CHECK(station.recorder.notices.back().peer.view() == "K1ABC");
    CHECK(times(station.environment, "end_scan") == 1U);
    CHECK(station.engine.view().exchange_id == 0U);
}

TEST_CASE("A call on a held channel is placed at once, as before", "[remote-ale-p2][engine][stopped-call]")
{
    Station station;
    station.hold_channel();
    const auto prepared = times(station.environment, "prepare_scan");
    REQUIRE(call_now(station).status == CommandStatus::ok);
    CHECK(station.environment.keyed); // by the command itself, not a later turn
    CHECK(times(station.environment, "prepare_scan") == prepared);
    // Its exchange ends in the scan it came from, not in a stop.
    station.engine.set_transmit_permission(false);
    station.engine.step();
    station.engine.step();
    station.engine.step();
    CHECK(station.engine.view().scan != ScanPhase::stopped);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("Disabling TX stops a keyed call with checked cleanup and records who stopped it", "[remote-ale-p2][engine]")
{
    Station station;
    station.hold_channel();
    const auto scope = station.engine.view().command_scope;
    REQUIRE(station.engine.perform(Action::call, scope, "K1ABC", true, {}, 30U, 30U).status == CommandStatus::ok);

    station.engine.set_transmit_permission(false);
    CHECK_FALSE(station.engine.settings().tx_preference);
    CHECK(station.engine.view().transmit_cleanup_pending);
    station.engine.step();
    station.engine.step();
    const auto after = station.engine.view();
    CHECK_FALSE(after.transmit_cleanup_pending);
    CHECK_FALSE(after.transmit_armed);
    CHECK(action_of(after, Action::call).inhibit == Inhibit::permission_off);
    CHECK(action_of(after, Action::arm_transmit).available);
    CHECK(station.environment.closed);

    REQUIRE(station.recorder.notices.size() == 1U);
    CHECK(station.recorder.notices.front().lqa_requested);
    CHECK(station.recorder.notices.front().outcome == ExchangeOutcome::cancelled);

    station.engine.set_transmit_permission(true);
    CHECK(station.engine.settings().tx_preference);
    CHECK(action_of(station.engine.view(), Action::arm_transmit).redundant);
}

TEST_CASE("Re-enabling TX updates Settings without cancelling pending transmit cleanup", "[remote-ale-p2][engine]")
{
    Station station;
    station.hold_channel();
    REQUIRE(station.engine.perform(Action::call, station.engine.view().command_scope, "K1ABC", false, {}, 30U, 30U).status == CommandStatus::ok);
    station.environment.close_outcome = {CoreCode::busy, "Output close pending"};
    station.engine.set_transmit_permission(false);
    station.engine.set_transmit_permission(true);
    station.engine.set_answer_preference(false);
    CHECK(station.engine.settings().tx_preference);
    CHECK_FALSE(station.engine.settings().auto_answer);
    CHECK(station.engine.view().transmit_armed);
    CHECK(station.engine.view().transmit_cleanup_pending);
    station.engine.step();
    CHECK(station.engine.view().transmit_cleanup_pending);
    CHECK_FALSE(station.environment.closed);
    CHECK_FALSE(action_of(station.engine.view(), Action::call).available);
    const auto pending_settings = station.engine.settings();
    // A busy station refuses a different plan but takes a change of the scalar values it reads when it acts.
    auto other = one_channel_record();
    REQUIRE(other.profile_name.assign("Another profile"));
    CHECK(station.engine.apply(other).status == CommandStatus::busy);
    CHECK(station.engine.settings() == pending_settings);
    auto scalar = pending_settings;
    scalar.sounding_seconds = 12U;
    scalar.auto_answer = true;
    // An invalid value is refused before any change, busy or not.
    auto invalid_scalar = pending_settings;
    invalid_scalar.sounding_seconds = 1U;
    CHECK(station.engine.apply(invalid_scalar).status == CommandStatus::invalid);
    CHECK(station.engine.settings() == pending_settings);
    CHECK(station.engine.apply(scalar).status == CommandStatus::ok);
    CHECK(station.engine.settings().sounding_seconds == 12U);
    CHECK(station.engine.settings().auto_answer);
    CHECK(station.engine.view().transmit_cleanup_pending);
    REQUIRE(station.engine.apply(pending_settings).status == CommandStatus::ok);
    CHECK(station.engine.settings() == pending_settings);

    station.environment.close_outcome = CoreStatus::success();
    station.engine.step();
    station.engine.step();
    CHECK_FALSE(station.engine.view().transmit_cleanup_pending);
    CHECK(station.environment.closed);
    CHECK(station.engine.settings() == pending_settings);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

// ---------------------------------------------------------------------------
// A directed LQA call ends its own link.
// ---------------------------------------------------------------------------

namespace
{

using ::modem::m141::Ale2GLinkAction;
using ::modem::m141::Ale2GLinkState;
using ::modem::m141::Ale2GLinkStation;

constexpr std::chrono::milliseconds frame_gap{::modem::m141::ale_frame_gap_words * ::modem::m141::ale_redundant_word_ms};

// A frame as the other station hears it: its words through the core's frame assembler.
ProtocolFrame heard(const ::modem::m141::Ale2GFrame& outgoing)
{
    using namespace ::modem::m141;
    Ale2GFrameAssembler assembler;
    std::size_t symbol = ale_symbols_per_word;
    for (const auto word : outgoing.words())
    {
        Ale2GReceivedWord received{};
        received.word = word;
        received.symbol_index = symbol;
        static_cast<void>(assembler.add(received));
        symbol += ale_symbols_per_word;
    }
    static_cast<void>(assembler.flush());
    return {assembler.completed(), {}};
}

std::size_t count_of(const FakeEnvironment& environment, std::string_view what)
{
    std::size_t count = 0U;
    for (const auto& call : environment.calls)
    {
        count += call == what ? 1U : 0U;
    }
    return count;
}

// The engine's station on a held channel, the peer K1ABC as the core's own link
// station, and a twin of the engine's link (the same core station, given the
// same events) whose frames are the ones the engine put on the air. With held
// false the scan is left stopped, and the call takes the radio's frequency.
struct Exchange
{
    Station station;
    Ale2GLinkStation twin;
    Ale2GLinkStation peer;
    bool held;

    Exchange() : Exchange{true, default_link_timeout_seconds} {}
    explicit Exchange(bool hold) : Exchange{hold, default_link_timeout_seconds} {}
    explicit Exchange(std::uint32_t link_timeout_seconds) : Exchange{true, link_timeout_seconds} {}

    // link_timeout_seconds is the record's link inactivity timeout, applied
    // while the station is still idle.
    Exchange(bool hold, std::uint32_t link_timeout_seconds) : held{hold}
    {
        if (link_timeout_seconds != default_link_timeout_seconds)
        {
            auto record = one_channel_record();
            record.link_timeout_seconds = link_timeout_seconds;
            REQUIRE(station.engine.apply(record).status == CommandStatus::ok);
        }
        station.environment.complete_playback = true;
        if (held)
        {
            station.hold_channel();
        }
        REQUIRE(twin.configure("KG7HF").is_ok());
        REQUIRE(peer.configure("K1ABC").is_ok());
    }

    [[nodiscard]] std::uint32_t now_ms() const noexcept { return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(station.clock.time.time_since_epoch()).count()); }

    void steps(int count = 3)
    {
        for (int i = 0; i < count; ++i)
        {
            station.engine.step();
        }
    }

    void advance(std::chrono::milliseconds time)
    {
        station.clock.time += time;
        steps();
    }

    // Our call, played and unkeyed; the peer has heard it and has its response ready.
    // peer_hears_request false: the peer takes the call as a plain one (a
    // station that does not do LQA), so its response carries no report.
    void call(bool request_lqa, bool peer_wants_report = true, bool peer_hears_request = true)
    {
        ::modem::m141::Ale2GLqaReport ours{};
        ours.report_requested = request_lqa && peer_hears_request;
        twin.set_lqa_report(ours);
        REQUIRE(twin.begin_call("K1ABC", now_ms()));
        ::modem::m141::Ale2GLqaReport theirs{};
        theirs.report_requested = peer_wants_report;
        theirs.ber = 3U;
        theirs.sinad = 20U;
        peer.set_lqa_report(theirs);
        REQUIRE(station.engine.perform(Action::call, station.engine.view().command_scope, "K1ABC", request_lqa, {}, 30U, 30U).status == CommandStatus::ok);
        if (held)
        {
            steps();
        }
        // From a stopped scan the frequency is taken first, over a few turns.
        REQUIRE(turns_until(station, [&] { return station.engine.view().link == LinkPhase::waiting_response; }));
        static_cast<void>(twin.on_transmit_complete(now_ms()));
        REQUIRE(peer.on_frame(heard(twin.outgoing()).frame, now_ms()).action == Ale2GLinkAction::transmit);
    }

    // The peer's response reaches us; our acknowledgment is played and unkeyed; the peer hears it.
    void link()
    {
        const auto response = heard(peer.outgoing());
        static_cast<void>(peer.on_transmit_complete(now_ms()));
        REQUIRE(twin.on_frame(response.frame, now_ms()).action == Ale2GLinkAction::transmit);
        station.environment.incoming = response;
        steps();
        REQUIRE(station.engine.view().link == LinkPhase::linked);
        REQUIRE(peer.on_frame(heard(twin.outgoing()).frame, now_ms()).action == Ale2GLinkAction::linked);
        REQUIRE(twin.on_transmit_complete(now_ms()).action == Ale2GLinkAction::linked);
    }
};

} // namespace

TEST_CASE("A directed LQA call ends its own link after its acknowledgment and one frame gap", "[remote-ale-p2][engine][lqa-unlink]")
{
    Exchange x;
    auto& engine = x.station.engine;
    auto& environment = x.station.environment;
    x.call(true);

    // The peer's report is told when its response arrives, with the link still to complete.
    x.link();
    CHECK(x.peer.has_peer_lqa_report()); // our acknowledgment carried our report: both directions measured
    REQUIRE(engine.view().peer_lqa.has_value());
    const auto keys_linked = count_of(environment, "key");
    CHECK(keys_linked == 2U); // the call and the acknowledgment
    {
        const auto& notices = x.station.recorder.notices;
        REQUIRE(notices.size() == 3U);
        CHECK(notices[0].outcome == ExchangeOutcome::request_sent);
        CHECK(notices[1].outcome == ExchangeOutcome::peer_report_received);
        CHECK(notices[2].outcome == ExchangeOutcome::linked);
        CHECK(notices[2].lqa_requested);
    }

    // Nothing is keyed inside the frame gap.
    x.advance(frame_gap - std::chrono::milliseconds{10});
    CHECK(engine.view().link == LinkPhase::linked);
    CHECK(count_of(environment, "key") == keys_linked);
    CHECK(action_of(engine.view(), Action::unlink).available);

    // Past it the termination goes out, and the link drops when it has played and unkeyed.
    x.advance(std::chrono::milliseconds{20});
    CHECK(count_of(environment, "key") == keys_linked + 1U);
    CHECK(count_of(environment, "unkey") == keys_linked + 1U);
    const auto ended = engine.view();
    CHECK(ended.link == LinkPhase::idle);
    CHECK(std::string_view{ended.detail.view()} == "Link ended after the LQA exchange.");

    // The peer hears the core's ordinary termination and drops its link.
    REQUIRE(x.twin.terminate_link());
    static_cast<void>(x.peer.on_frame(heard(x.twin.outgoing()).frame, x.now_ms()));
    CHECK(x.peer.state() == Ale2GLinkState::idle);

    // One more fact: this station unlinked. The report stays with the exchange.
    {
        const auto& notices = x.station.recorder.notices;
        REQUIRE(notices.size() == 4U);
        CHECK(notices[3].outcome == ExchangeOutcome::unlinked);
        CHECK(notices[3].end == ExchangeEnd::unlinked);
        CHECK(notices[3].lqa_requested);
        CHECK(notices[3].exchange_id == notices[0].exchange_id);
    }

    // The channel the operator held is still held, and the station can call again.
    x.advance(std::chrono::seconds{10});
    const auto after = engine.view();
    CHECK(after.scan == ScanPhase::manual_hold);
    CHECK(count_of(environment, "key") == keys_linked + 1U); // one termination, once
    CHECK(action_of(after, Action::call).available);
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("A directed LQA call from a stopped scan ends its own link, and then the station stops", "[remote-ale-p2][engine][stopped-call][lqa-unlink]")
{
    Exchange x{false};
    auto& engine = x.station.engine;
    auto& environment = x.station.environment;
    REQUIRE(engine.view().scan == ScanPhase::stopped);
    x.call(true);
    CHECK(engine.view().scan == ScanPhase::manual_hold);
    x.link();
    CHECK(x.peer.has_peer_lqa_report()); // the acknowledgment carried this station's report
    REQUIRE(engine.view().peer_lqa.has_value());
    const auto keys_linked = count_of(environment, "key");
    CHECK(keys_linked == 2U); // the call and the acknowledgment

    // Linked, on the radio's frequency: nothing is keyed inside the frame gap, and the station is not stopped yet.
    x.advance(frame_gap - std::chrono::milliseconds{10});
    CHECK(engine.view().link == LinkPhase::linked);
    CHECK(engine.view().scan == ScanPhase::manual_hold);
    CHECK(count_of(environment, "key") == keys_linked);
    CHECK(count_of(environment, "end_scan") == 0U);

    // Past the gap the one termination goes out; when it has played and unkeyed
    // the link drops, and the station stops with the checked stop.
    x.advance(std::chrono::milliseconds{20});
    CHECK(count_of(environment, "key") == keys_linked + 1U);
    CHECK(count_of(environment, "unkey") == keys_linked + 1U);
    x.steps();
    const auto ended = engine.view();
    CHECK(ended.link == LinkPhase::idle);
    CHECK(ended.scan == ScanPhase::stopped);
    CHECK(engine.idle());
    CHECK(ended.exchange_id == 0U);
    CHECK(std::string_view{ended.detail.view()} == "Link ended after the LQA exchange.");
    CHECK(count_of(environment, "end_scan") == 1U);

    // The peer hears the core's ordinary termination and drops its link.
    REQUIRE(x.twin.terminate_link());
    static_cast<void>(x.peer.on_frame(heard(x.twin.outgoing()).frame, x.now_ms()));
    CHECK(x.peer.state() == Ale2GLinkState::idle);

    // One exchange, one ending: this station unlinked. The peer's report is in its record.
    {
        const auto& notices = x.station.recorder.notices;
        REQUIRE(notices.size() == 4U);
        CHECK(notices[0].outcome == ExchangeOutcome::request_sent);
        CHECK(notices[1].outcome == ExchangeOutcome::peer_report_received);
        CHECK(notices[2].outcome == ExchangeOutcome::linked);
        CHECK(notices[3].outcome == ExchangeOutcome::unlinked);
        CHECK(notices[3].end == ExchangeEnd::unlinked);
        CHECK(notices[3].lqa_requested);
        for (const auto& notice : notices)
        {
            CHECK(notice.exchange_id == notices[0].exchange_id);
        }
    }

    // Nothing more goes out, the station stays stopped, and it takes a new call.
    x.advance(std::chrono::seconds{10});
    const auto after = engine.view();
    CHECK(after.scan == ScanPhase::stopped);
    CHECK(count_of(environment, "key") == keys_linked + 1U); // one termination, once
    CHECK(x.station.recorder.notices.size() == 4U);
    CHECK(action_of(after, Action::call).available);
}

TEST_CASE("An ordinary call stays linked: only a directed LQA call ends itself", "[remote-ale-p2][engine][lqa-unlink]")
{
    Exchange x;
    x.call(false);
    x.link();
    const auto keys = count_of(x.station.environment, "key");
    x.advance(std::chrono::seconds{20}); // long past the LQA termination's window, inside the inactivity timeout
    CHECK(x.station.engine.view().link == LinkPhase::linked);
    CHECK(count_of(x.station.environment, "key") == keys);
    CHECK(action_of(x.station.engine.view(), Action::unlink).available);

    // The operator's Unlink ends it, and the scan moves on as it always has.
    REQUIRE(x.station.engine.perform(Action::unlink, x.station.engine.view().command_scope, {}, false, {}, 30U, 30U).status == CommandStatus::ok);
    x.steps();
    CHECK(x.station.engine.view().link == LinkPhase::idle);
    CHECK(x.station.engine.view().scan == ScanPhase::scanning);
    REQUIRE(x.station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("The station that answers a directed LQA call never originates the termination", "[remote-ale-p2][engine][lqa-unlink]")
{
    Station station;
    station.environment.complete_playback = true;
    station.hold_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure("K1ABC").is_ok());
    ::modem::m141::Ale2GLqaReport request{};
    request.report_requested = true;
    peer.set_lqa_report(request);
    const auto step = [&station](int count = 3)
    {
        for (int i = 0; i < count; ++i)
        {
            station.engine.step();
        }
    };

    // The peer's directed LQA call, our response, its acknowledgment.
    REQUIRE(peer.begin_call("KG7HF", 0U));
    static_cast<void>(peer.on_transmit_complete(0U));
    station.environment.incoming = heard(peer.outgoing());
    step();
    REQUIRE(station.engine.view().link == LinkPhase::waiting_ack);
    Ale2GLinkStation twin;
    REQUIRE(twin.configure("KG7HF").is_ok());
    REQUIRE(twin.on_frame(heard(peer.outgoing()).frame, 0U).action == Ale2GLinkAction::transmit);
    REQUIRE(peer.on_frame(heard(twin.outgoing()).frame, 0U).action == Ale2GLinkAction::transmit);
    station.environment.incoming = heard(peer.outgoing());
    REQUIRE(peer.on_transmit_complete(0U).action == Ale2GLinkAction::linked);
    step();
    REQUIRE(station.engine.view().link == LinkPhase::linked);
    const auto keys = count_of(station.environment, "key");
    CHECK(keys == 1U); // our response only

    // While the caller takes its time, the answering station sends nothing more.
    station.clock.time += std::chrono::seconds{20};
    step();
    CHECK(station.engine.view().link == LinkPhase::linked);
    CHECK(count_of(station.environment, "key") == keys);

    // The caller's termination ends the link here.
    REQUIRE(peer.terminate_link());
    station.environment.incoming = heard(peer.outgoing());
    step();
    CHECK(station.engine.view().link == LinkPhase::idle);
    CHECK(count_of(station.environment, "key") == keys);
    REQUIRE_FALSE(station.recorder.notices.empty());
    CHECK(station.recorder.notices.back().outcome == ExchangeOutcome::unlinked);
    CHECK(station.recorder.notices.back().end == ExchangeEnd::peer_closed);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

// The inactivity timeout (Twa) is the core's. These cases guard what the engine
// makes of it: its own ending, nothing keyed, and the station back where it was.
constexpr auto inactivity_timeout = std::chrono::milliseconds{::modem::m141::ale_wait_for_activity_ms};

TEST_CASE("A link with no ALE traffic ends at the inactivity timeout, and nothing is sent", "[remote-ale-p2][engine][link-timeout]")
{
    Exchange x;
    auto& engine = x.station.engine;
    auto& environment = x.station.environment;
    x.call(false);
    x.link();
    const auto keys = count_of(environment, "key");
    const auto notices_linked = x.station.recorder.notices.size();

    SECTION("at the timeout and not before")
    {
        x.advance(inactivity_timeout - std::chrono::milliseconds{10});
        CHECK(engine.view().link == LinkPhase::linked);
        CHECK(x.station.recorder.notices.size() == notices_linked);
        x.advance(std::chrono::milliseconds{20});
    }
    SECTION("the peer's ALE traffic on the link restarts it")
    {
        x.advance(std::chrono::seconds{20});
        REQUIRE(x.peer.send_linked_message("QSL"));
        environment.incoming = heard(x.peer.outgoing());
        x.steps();
        // Twenty seconds after the traffic the first timeout has long passed, and the link is up.
        x.advance(std::chrono::seconds{20});
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(inactivity_timeout - std::chrono::seconds{20} - std::chrono::milliseconds{10});
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(std::chrono::milliseconds{20});
    }
    SECTION("another station's frame on the channel does not")
    {
        x.advance(std::chrono::seconds{20});
        Ale2GLinkStation other;
        REQUIRE(other.configure("W1AW").is_ok());
        REQUIRE(other.begin_call("N0CALL", x.now_ms()));
        environment.incoming = heard(other.outgoing());
        x.steps();
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(inactivity_timeout - std::chrono::seconds{20} - std::chrono::milliseconds{10});
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(std::chrono::milliseconds{20});
    }

    // The link is over: one more fact of the same exchange, with its own ending.
    const auto ended = engine.view();
    CHECK(ended.link == LinkPhase::idle);
    CHECK(std::string_view{ended.detail.view()}.starts_with("Link ended: no ALE traffic within the inactivity timeout."));
    CHECK(count_of(environment, "key") == keys); // no termination, nothing else
    {
        const auto& notices = x.station.recorder.notices;
        REQUIRE_FALSE(notices.empty());
        CHECK(notices.back().outcome == ExchangeOutcome::unlinked);
        CHECK(notices.back().end == ExchangeEnd::inactivity);
        CHECK(notices.back().exchange_id == notices.front().exchange_id);
        CHECK(std::ranges::count_if(notices, [](const ExchangeNotice& notice) { return notice.end != ExchangeEnd::none; }) == 1);
    }
    CHECK(ended.exchange_id == 0U);

    // The channel the operator held for the call is still held, and the station can call again.
    x.advance(std::chrono::seconds{10});
    const auto after = engine.view();
    CHECK(after.scan == ScanPhase::manual_hold);
    CHECK(std::string_view{after.detail.view()} == "Link ended: no ALE traffic within the inactivity timeout.");
    CHECK(action_of(after, Action::call).available);
    CHECK(action_of(after, Action::scan_resume).available);
    CHECK(count_of(environment, "key") == keys);
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    CHECK(std::ranges::count_if(x.station.recorder.notices, [](const ExchangeNotice& notice) { return notice.end != ExchangeEnd::none; }) == 1);
}

TEST_CASE("After the inactivity timeout the station is where it was before the link", "[remote-ale-p2][engine][link-timeout][stopped-call]")
{
    SECTION("a scan that was running when the call came in goes on")
    {
        Station station;
        station.environment.complete_playback = true;
        station.environment.quiet_channel = true; // a scan that goes on needs the capture's verdict on its channel
        REQUIRE(station.engine.perform(Action::scan_start, 0U, {}, false, {}, 30U, 30U).status == CommandStatus::ok);
        station.engine.step(); // fence, prepare, tune
        station.clock.time += std::chrono::milliseconds{100};
        station.engine.step(); // settle, admit
        REQUIRE(station.engine.view().scan == ScanPhase::scanning);
        const auto step = [&station](int count = 3)
        {
            for (int i = 0; i < count; ++i)
            {
                station.engine.step();
            }
        };
        const auto now_ms = [&station] { return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(station.clock.time.time_since_epoch()).count()); };

        // The peer's call, this station's response, the peer's acknowledgment.
        Ale2GLinkStation peer;
        REQUIRE(peer.configure("K1ABC").is_ok());
        REQUIRE(peer.begin_call("KG7HF", now_ms()));
        static_cast<void>(peer.on_transmit_complete(now_ms()));
        station.environment.incoming = heard(peer.outgoing());
        step();
        REQUIRE(station.engine.view().link == LinkPhase::waiting_ack);
        Ale2GLinkStation twin;
        REQUIRE(twin.configure("KG7HF").is_ok());
        REQUIRE(twin.on_frame(heard(peer.outgoing()).frame, now_ms()).action == Ale2GLinkAction::transmit);
        REQUIRE(peer.on_frame(heard(twin.outgoing()).frame, now_ms()).action == Ale2GLinkAction::transmit);
        station.environment.incoming = heard(peer.outgoing());
        step();
        REQUIRE(station.engine.view().link == LinkPhase::linked);
        CHECK(station.engine.view().scan != ScanPhase::manual_hold); // the link freezes the scan; nobody held it
        const auto keys = count_of(station.environment, "key");

        station.clock.time += inactivity_timeout + std::chrono::milliseconds{10};
        step();
        const auto ended = station.engine.view();
        CHECK(ended.link == LinkPhase::idle);
        CHECK(ended.scan == ScanPhase::scanning);
        CHECK(std::string_view{ended.detail.view()} == "Link ended: no ALE traffic within the inactivity timeout. Scanning resumed.");
        CHECK(count_of(station.environment, "key") == keys);
        CHECK(count_of(station.environment, "end_scan") == 0U);
        REQUIRE_FALSE(station.recorder.notices.empty());
        CHECK(station.recorder.notices.back().end == ExchangeEnd::inactivity);
        CHECK(action_of(ended, Action::scan_hold).available);
        REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    }
    SECTION("a call made from a stopped scan leaves the station stopped")
    {
        Exchange x{false, 5U};
        auto& engine = x.station.engine;
        auto& environment = x.station.environment;
        REQUIRE(engine.view().scan == ScanPhase::stopped);
        x.call(false);
        x.link();
        CHECK(engine.view().scan == ScanPhase::manual_hold); // the call's own hold of the radio's frequency
        const auto keys = count_of(environment, "key");
        x.advance(std::chrono::seconds{5} - std::chrono::milliseconds{10});
        CHECK(engine.view().link == LinkPhase::linked);
        CHECK(count_of(environment, "end_scan") == 0U);
        x.advance(std::chrono::milliseconds{20});
        x.steps();
        const auto ended = engine.view();
        CHECK(ended.link == LinkPhase::idle);
        CHECK(ended.scan == ScanPhase::stopped);
        CHECK(engine.idle());
        CHECK(ended.exchange_id == 0U);
        CHECK(std::string_view{ended.detail.view()} == "Link ended: no ALE traffic within the inactivity timeout.");
        CHECK(count_of(environment, "end_scan") == 1U);
        CHECK(count_of(environment, "key") == keys); // no termination
        {
            const auto& notices = x.station.recorder.notices;
            REQUIRE_FALSE(notices.empty());
            CHECK(notices.back().outcome == ExchangeOutcome::unlinked);
            CHECK(notices.back().end == ExchangeEnd::inactivity);
            CHECK(std::ranges::count_if(notices, [](const ExchangeNotice& notice) { return notice.end != ExchangeEnd::none; }) == 1);
        }

        // It stays stopped, sends nothing later, and takes a new call.
        const auto notices = x.station.recorder.notices.size();
        x.advance(std::chrono::seconds{10});
        const auto after = engine.view();
        CHECK(after.scan == ScanPhase::stopped);
        CHECK(count_of(environment, "key") == keys);
        CHECK(x.station.recorder.notices.size() == notices);
        CHECK(action_of(after, Action::call).available);
    }
    SECTION("a directed LQA call from a stopped scan whose timeout passes inside the frame gap: one ending, no termination, stopped")
    {
        Exchange x{false, 1U};
        auto& engine = x.station.engine;
        auto& environment = x.station.environment;
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        x.advance(std::chrono::seconds{1} + std::chrono::milliseconds{10});
        x.steps();
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(engine.view().scan == ScanPhase::stopped);
        x.advance(frame_gap);
        x.advance(std::chrono::seconds{10});
        CHECK(engine.view().scan == ScanPhase::stopped);
        CHECK(engine.idle());
        CHECK(count_of(environment, "key") == keys);
        CHECK(count_of(environment, "end_scan") == 1U);
        const auto& notices = x.station.recorder.notices;
        CHECK(std::ranges::count_if(notices, [](const ExchangeNotice& notice) { return notice.end != ExchangeEnd::none; }) == 1);
        CHECK(notices.back().end == ExchangeEnd::inactivity);
        CHECK(notices.back().lqa_requested);
    }
}

TEST_CASE("The answering station leaves a link whose termination it never heard", "[remote-ale-p2][engine][link-timeout]")
{
    Station station;
    station.environment.complete_playback = true;
    station.hold_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure("K1ABC").is_ok());
    const auto step = [&station](int count = 3)
    {
        for (int i = 0; i < count; ++i)
        {
            station.engine.step();
        }
    };

    // The peer's call, this station's response, the peer's acknowledgment.
    REQUIRE(peer.begin_call("KG7HF", 0U));
    static_cast<void>(peer.on_transmit_complete(0U));
    station.environment.incoming = heard(peer.outgoing());
    step();
    REQUIRE(station.engine.view().link == LinkPhase::waiting_ack);
    Ale2GLinkStation twin;
    REQUIRE(twin.configure("KG7HF").is_ok());
    REQUIRE(twin.on_frame(heard(peer.outgoing()).frame, 0U).action == Ale2GLinkAction::transmit);
    REQUIRE(peer.on_frame(heard(twin.outgoing()).frame, 0U).action == Ale2GLinkAction::transmit);
    station.environment.incoming = heard(peer.outgoing());
    step();
    REQUIRE(station.engine.view().link == LinkPhase::linked);
    const auto keys = count_of(station.environment, "key");

    // The peer's termination is lost on the way. Without the timeout this
    // station would stay linked with no bound.
    station.clock.time += inactivity_timeout - std::chrono::milliseconds{10};
    step();
    CHECK(station.engine.view().link == LinkPhase::linked);
    station.clock.time += std::chrono::milliseconds{20};
    step();
    CHECK(station.engine.view().link == LinkPhase::idle);
    CHECK(count_of(station.environment, "key") == keys);
    REQUIRE_FALSE(station.recorder.notices.empty());
    CHECK(station.recorder.notices.back().outcome == ExchangeOutcome::unlinked);
    CHECK(station.recorder.notices.back().end == ExchangeEnd::inactivity);
    CHECK_FALSE(station.recorder.notices.back().local_origin);
    // The channel was held before the call came in, and it is held after the link.
    station.clock.time += std::chrono::seconds{10};
    step();
    CHECK(station.engine.view().scan == ScanPhase::manual_hold);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("The link runs on the timeout of the settings record", "[remote-ale-p2][engine][link-timeout]")
{
    SECTION("a short one ends the link at its own time")
    {
        Exchange x{5U};
        auto& engine = x.station.engine;
        CHECK(engine.settings().link_timeout_seconds == 5U);
        x.call(false);
        x.link();
        const auto keys = count_of(x.station.environment, "key");
        x.advance(std::chrono::seconds{5} - std::chrono::milliseconds{10});
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(std::chrono::milliseconds{20});
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(x.station.recorder.notices.back().end == ExchangeEnd::inactivity);
        CHECK(count_of(x.station.environment, "key") == keys);
        REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    }
    SECTION("the longest one, an hour")
    {
        Exchange x{max_link_timeout_seconds};
        auto& engine = x.station.engine;
        x.call(false);
        x.link();
        x.advance(std::chrono::seconds{30} + std::chrono::milliseconds{10}); // past the default
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(std::chrono::hours{1} - std::chrono::seconds{31});
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(std::chrono::seconds{1});
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(x.station.recorder.notices.back().end == ExchangeEnd::inactivity);
        REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    }
    SECTION("disabled, the link stays up until it is ended")
    {
        Exchange x{0U};
        auto& engine = x.station.engine;
        x.call(false);
        x.link();
        const auto keys = count_of(x.station.environment, "key");
        const auto notices = x.station.recorder.notices.size();
        x.advance(std::chrono::seconds{31});
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(std::chrono::hours{2});
        CHECK(engine.view().link == LinkPhase::linked);
        CHECK(x.station.recorder.notices.size() == notices);
        CHECK(count_of(x.station.environment, "key") == keys);
        // The operator's Unlink is what ends it.
        REQUIRE(engine.perform(Action::unlink, engine.view().command_scope, {}, false, {}, 30U, 30U).status == CommandStatus::ok);
        x.steps();
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(x.station.recorder.notices.back().end == ExchangeEnd::unlinked);
        REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    }
}

TEST_CASE("A schema 1 record is taken as the same record with the default link timeout", "[remote-ale-p2][engine][link-timeout]")
{
    Station station;
    auto earlier = one_channel_record();
    earlier.schema = settings_schema_without_link_timeout;
    REQUIRE(station.engine.apply(earlier).status == CommandStatus::ok);
    CHECK(station.engine.settings().schema == settings_schema);
    CHECK(station.engine.settings().link_timeout_seconds == default_link_timeout_seconds);
    CHECK(station.engine.settings() == one_channel_record());

    // It replaces a timeout the station held: a client from before the setting
    // sends the whole record, and the whole record is what is applied.
    auto longer = one_channel_record();
    longer.link_timeout_seconds = 600U;
    REQUIRE(station.engine.apply(longer).status == CommandStatus::ok);
    REQUIRE(station.engine.apply(earlier).status == CommandStatus::ok);
    CHECK(station.engine.settings().link_timeout_seconds == default_link_timeout_seconds);
    // A schema 1 record cannot carry another timeout.
    auto impossible = earlier;
    impossible.link_timeout_seconds = 600U;
    CHECK(station.engine.apply(impossible).status == CommandStatus::invalid);
    CHECK(station.engine.settings() == one_channel_record());

    // On a busy station it is still only the change it carries: here the TX preference.
    station.hold_channel();
    earlier.tx_preference = false;
    CHECK(station.engine.apply(earlier).status == CommandStatus::ok);
    CHECK_FALSE(station.engine.settings().tx_preference);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("The link timeout changes only on an idle station, and a link keeps the one it started with", "[remote-ale-p2][engine][link-timeout]")
{
    Exchange x; // the default, 30 s
    auto& engine = x.station.engine;
    x.call(false);
    x.link();
    const auto applied = engine.settings();
    const auto scope = engine.view().command_scope;

    auto shorter = applied;
    shorter.link_timeout_seconds = 5U;
    const auto refused = engine.apply(shorter);
    CHECK(refused.status == CommandStatus::busy);
    CHECK(std::string_view{refused.detail.view()} == "Stop the scan and exchange before changing the link timeout.");
    CHECK(engine.settings() == applied);
    CHECK(engine.view().command_scope == scope);
    auto disabled = applied;
    disabled.link_timeout_seconds = 0U;
    CHECK(engine.apply(disabled).status == CommandStatus::busy);
    // A value outside the range is invalid whatever the station is doing.
    auto wrong = applied;
    wrong.link_timeout_seconds = max_link_timeout_seconds + 1U;
    CHECK(engine.apply(wrong).status != CommandStatus::ok);
    CHECK(engine.settings() == applied);

    // The refused records left the running link on its 30 s.
    x.advance(std::chrono::seconds{6});
    CHECK(engine.view().link == LinkPhase::linked);
    x.advance(inactivity_timeout - std::chrono::seconds{6} + std::chrono::milliseconds{10});
    CHECK(engine.view().link == LinkPhase::idle);
    CHECK(x.station.recorder.notices.back().end == ExchangeEnd::inactivity);

    // Stopped, the station takes the new value, and its scope changes with the record.
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    x.steps();
    REQUIRE(engine.idle());
    REQUIRE(engine.apply(shorter).status == CommandStatus::ok);
    CHECK(engine.settings().link_timeout_seconds == 5U);
}

TEST_CASE("A short timeout that passes before the directed LQA termination ends the link once, with nothing sent", "[remote-ale-p2][engine][link-timeout][lqa-unlink]")
{
    SECTION("inside the frame gap")
    {
        Exchange x{1U};
        auto& engine = x.station.engine;
        auto& environment = x.station.environment;
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        x.advance(std::chrono::seconds{1} - std::chrono::milliseconds{10});
        CHECK(engine.view().link == LinkPhase::linked);
        x.advance(std::chrono::milliseconds{20});
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(std::string_view{engine.view().detail.view()}.starts_with("Link ended: no ALE traffic within the inactivity timeout."));
        // The termination's own time comes and goes: it is not sent to a link that is over.
        x.advance(frame_gap);
        x.advance(std::chrono::seconds{10});
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(count_of(environment, "key") == keys);
        const auto& notices = x.station.recorder.notices;
        CHECK(std::ranges::count_if(notices, [](const ExchangeNotice& notice) { return notice.end != ExchangeEnd::none; }) == 1);
        CHECK(notices.back().end == ExchangeEnd::inactivity);
        CHECK(notices.back().lqa_requested);
        REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    }
    SECTION("while the termination waits for receive to be admitted again")
    {
        Exchange x{4U};
        auto& engine = x.station.engine;
        auto& environment = x.station.environment;
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        environment.rx_wait = true; // the termination is due after the gap and cannot be keyed
        x.advance(frame_gap + std::chrono::milliseconds{10});
        CHECK(engine.view().link == LinkPhase::linked);
        CHECK(count_of(environment, "key") == keys);
        x.advance(std::chrono::seconds{4} - frame_gap);
        CHECK(engine.view().link == LinkPhase::idle);
        // Receive comes back inside the termination's bound. Nothing is keyed.
        environment.rx_wait = false;
        x.advance(std::chrono::seconds{1});
        x.advance(std::chrono::seconds{10});
        CHECK(count_of(environment, "key") == keys);
        const auto& notices = x.station.recorder.notices;
        CHECK(std::ranges::count_if(notices, [](const ExchangeNotice& notice) { return notice.end != ExchangeEnd::none; }) == 1);
        CHECK(notices.back().end == ExchangeEnd::inactivity);
        REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
    }
}

// ---------------------------------------------------------------------------
// The core answers a request for the version or the capabilities inside the
// handshake (A.5.6.6): in the response to a call, and in the acknowledgment of
// a response. The answers are the core's; the engine sets neither, so they are
// the core's defaults. The fake environment sees samples and not words, so
// these cases hold the size of the leg (the samples of exactly the frame a twin
// of the link builds from the same events), one key for it, and a link that
// still completes. What the answers say is held by the core's own tests.
// ---------------------------------------------------------------------------

namespace
{

constexpr std::size_t samples_per_word = ::modem::m141::ale_symbols_per_word * ::modem::m141::ale_samples_per_symbol;

// A frame from K1ABC to this station whose message section asks for the
// capabilities and the version, and for an LQA report when with_lqa is set.
::modem::m141::Ale2GFrame asking_frame(bool with_lqa)
{
    namespace m141 = ::modem::m141;
    m141::Ale2GFrame frame{};
    REQUIRE(frame.add_address(m141::Ale2GWordType::to, "KG7HF").is_ok());
    if (with_lqa)
    {
        m141::Ale2GLqaReport request{};
        request.report_requested = true;
        REQUIRE(frame.add_word(m141::ale_build_lqa_word(request)).is_ok());
    }
    REQUIRE(frame.add_word(m141::ale_build_capabilities_query_word()).is_ok());
    REQUIRE(frame.add_word(m141::ale_build_version_query_word(m141::Ale2GVersionQuery{})).is_ok());
    REQUIRE(frame.add_address(m141::Ale2GWordType::tis, "K1ABC").is_ok());
    return frame;
}

} // namespace

TEST_CASE("A call that asks for the capabilities and the version is answered in one response, keyed once", "[remote-ale-p2][engine][core-answers]")
{
    namespace m141 = ::modem::m141;
    Station station;
    station.environment.complete_playback = true;
    station.hold_channel();
    const auto step = [&station](int count = 3)
    {
        for (int i = 0; i < count; ++i)
        {
            station.engine.step();
        }
    };

    // The peer's side of an ordinary call, so it can take the response, and a
    // twin of this station's link for the frames the engine puts on the air.
    Ale2GLinkStation peer;
    REQUIRE(peer.configure("K1ABC").is_ok());
    REQUIRE(peer.begin_call("KG7HF", 0U));
    static_cast<void>(peer.on_transmit_complete(0U));
    Ale2GLinkStation twin;
    REQUIRE(twin.configure("KG7HF").is_ok());
    Ale2GLinkStation plain_twin;
    REQUIRE(plain_twin.configure("KG7HF").is_ok());
    REQUIRE(plain_twin.on_frame(heard(peer.outgoing()).frame, 0U).action == Ale2GLinkAction::transmit);
    const auto plain_words = plain_twin.outgoing().words().size();

    // What reaches this station is that call with the three requests in it.
    const auto call = asking_frame(true);
    REQUIRE(twin.on_frame(heard(call).frame, 0U).action == Ale2GLinkAction::transmit);
    const auto response_words = twin.outgoing().words().size();
    CHECK(response_words >= plain_words + 1U + m141::ale_capabilities_report_words + 6U); // the LQA word, the report, 17 characters
    CHECK(response_words <= m141::ale_max_frame_words);
    station.environment.incoming = heard(call);
    step();
    REQUIRE(station.engine.view().link == LinkPhase::waiting_ack);
    CHECK(count_of(station.environment, "key") == 1U);
    CHECK(count_of(station.environment, "unkey") == 1U);
    CHECK(station.environment.prepared_samples == response_words * samples_per_word); // the whole frame, in the station's own storage
    CHECK(station.environment.prepared_samples <= m141::ale_tx_max_samples);

    // The caller reads the answers from that frame, and its acknowledgment completes the link here.
    REQUIRE(peer.on_frame(heard(twin.outgoing()).frame, 0U).action == Ale2GLinkAction::transmit);
    CHECK(peer.has_peer_lqa_report());
    CHECK(peer.has_peer_capabilities());
    station.environment.incoming = heard(peer.outgoing());
    step();
    CHECK(station.engine.view().link == LinkPhase::linked);

    // An ordinary link from here: nothing more is sent.
    station.clock.time += std::chrono::seconds{3};
    step();
    CHECK(station.engine.view().link == LinkPhase::linked);
    CHECK(count_of(station.environment, "key") == 1U);
    REQUIRE(station.engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("A response that asks for the capabilities and the version is answered in one acknowledgment, keyed once", "[remote-ale-p2][engine][core-answers]")
{
    namespace m141 = ::modem::m141;
    Exchange x;
    auto& engine = x.station.engine;
    auto& environment = x.station.environment;
    x.call(false);
    CHECK(count_of(environment, "key") == 1U);
    const auto plain_words = x.peer.outgoing().words().size(); // the peer's plain response: the two addresses, as a plain acknowledgment has
    static_cast<void>(x.peer.on_transmit_complete(x.now_ms()));

    // What reaches this station is the peer's response with the two requests in it.
    const auto response = asking_frame(false);
    REQUIRE(x.twin.on_frame(heard(response).frame, x.now_ms()).action == Ale2GLinkAction::transmit);
    const auto acknowledgment_words = x.twin.outgoing().words().size();
    CHECK(acknowledgment_words >= plain_words + m141::ale_capabilities_report_words + 6U);
    CHECK(acknowledgment_words <= m141::ale_max_frame_words);
    environment.incoming = heard(response);
    x.steps();
    CHECK(engine.view().link == LinkPhase::linked);
    CHECK(count_of(environment, "key") == 2U); // the call and the acknowledgment
    CHECK(count_of(environment, "unkey") == 2U);
    CHECK(environment.prepared_samples == acknowledgment_words * samples_per_word);
    CHECK(environment.prepared_samples <= m141::ale_tx_max_samples);

    // The peer links on that frame and has the report.
    REQUIRE(x.peer.on_frame(heard(x.twin.outgoing()).frame, x.now_ms()).action == Ale2GLinkAction::linked);
    CHECK(x.peer.has_peer_capabilities());

    // An ordinary link from here: nothing more is sent.
    x.advance(std::chrono::seconds{3});
    CHECK(engine.view().link == LinkPhase::linked);
    CHECK(count_of(environment, "key") == 2U);
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

// The same two exchanges in the time the frames take on the air. A word lasts
// 392 ms (Trw), so the response with the three answers plays for more than 7 s,
// and so does the acknowledgment with two. The modem core's default reply
// window (ale_default_reply_window_ms, 5036 ms) is shorter. The core counts it
// to the END of a reply unless the waiting station's receiver reports the
// reply's words as they arrive (Ale2GLinkStation::note_reply_word, A.5.5.3.3):
// then a reply that started inside the window is waited for to its end.
//
// Two peers wait in each case, both on the core's default timing and both
// ticked every 10 ms through the whole frame. One is given each word of this
// station's frame once it has been on the air, as a receiver gives them: it
// waits for the end of the frame, reads the answers and links. The other is
// given no words, as a host whose receiver reports none: it gives up at the
// window, with the frame still on the air. No timeout is enlarged, in the test
// or in the engine. The two cases above deliver every frame at once and show
// none of this.
namespace
{

std::uint32_t now_ms(const Station& station) noexcept
{
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(station.clock.time.time_since_epoch()).count());
}

std::uint32_t on_air_ms(std::size_t words) noexcept
{
    return static_cast<std::uint32_t>(words) * ::modem::m141::ale_redundant_word_ms;
}

// Time passing on the station, 10 ms a turn, with the playback not finished
// and nothing heard. each_turn runs after every turn, with the time passed.
template <typename EachTurn> void pass(Station& station, std::uint32_t milliseconds, EachTurn each_turn)
{
    for (std::uint32_t elapsed = 0U; elapsed < milliseconds; elapsed += 10U)
    {
        station.clock.time += std::chrono::milliseconds{10};
        station.engine.step();
        each_turn(elapsed + 10U);
    }
}

// The end of a playback: the port reports it played out, and the engine unkeys.
void finish_playback(Station& station)
{
    station.environment.complete_playback = true;
    for (int i = 0; i < 3; ++i)
    {
        station.engine.step();
    }
    station.environment.complete_playback = false;
}

// A peer that waits for this station's frame, and what it did while it waited.
struct Waiting
{
    Ale2GLinkStation link{};
    bool receiver_reports_words{};
    std::size_t words_reported{};
    ::modem::m141::Ale2GLinkAbort reason{::modem::m141::Ale2GLinkAbort::none};
    std::uint32_t gave_up_ms{}; // after the end of its own frame

    // One turn of the peer, the frame having been on the air for on_air: its
    // receiver hands over each word that is complete, then its timer runs.
    void turn(std::span<const std::uint32_t> words, std::uint32_t on_air, std::uint32_t now, std::uint32_t since) noexcept
    {
        while (receiver_reports_words && words_reported < words.size() && on_air >= on_air_ms(words_reported + 1U))
        {
            static_cast<void>(link.note_reply_word(words[words_reported], now));
            ++words_reported;
        }

        const auto event = link.on_tick(now);
        if (event.action == Ale2GLinkAction::aborted && gave_up_ms == 0U)
        {
            reason = event.abort_reason;
            gave_up_ms = now - since;
        }
    }
};

} // namespace

TEST_CASE("A call that asks for the capabilities and the version links in the time the frames take on the air", "[remote-ale-p2][engine][core-answers]")
{
    namespace m141 = ::modem::m141;
    Station station;
    station.hold_channel();
    auto& engine = station.engine;
    auto& environment = station.environment;

    // Two callers have sent the same call and wait for the response, both on
    // the core's default windows, and a twin of this station's link gives the
    // frames the engine puts on the air.
    Waiting peer{};
    peer.receiver_reports_words = true;
    Waiting silent{};
    for (Waiting* caller : {&peer, &silent})
    {
        REQUIRE(caller->link.configure("K1ABC").is_ok());
        REQUIRE(caller->link.begin_call("KG7HF", now_ms(station)));
        static_cast<void>(caller->link.on_transmit_complete(now_ms(station)));
    }
    const auto call_end_ms = now_ms(station);
    Ale2GLinkStation twin;
    REQUIRE(twin.configure("KG7HF").is_ok());

    const auto call = asking_frame(true);
    REQUIRE(twin.on_frame(heard(call).frame, now_ms(station)).action == Ale2GLinkAction::transmit);
    const auto response_ms = on_air_ms(twin.outgoing().words().size());
    REQUIRE(response_ms > m141::ale_default_reply_window_ms); // or the case shows nothing
    environment.incoming = heard(call);
    engine.step();
    engine.step();
    engine.step();
    REQUIRE(engine.view().link == LinkPhase::responding);
    REQUIRE(environment.keyed);
    pass(station, response_ms,
         [&](std::uint32_t on_air)
         {
             REQUIRE(engine.view().link == LinkPhase::responding);
             peer.turn(twin.outgoing().words(), on_air, now_ms(station), call_end_ms);
             silent.turn(twin.outgoing().words(), on_air, now_ms(station), call_end_ms);
         });
    finish_playback(station);
    REQUIRE(engine.view().link == LinkPhase::waiting_ack);
    CHECK(count_of(environment, "key") == 1U);
    CHECK(count_of(environment, "unkey") == 1U);

    // The caller whose receiver reported the words is still waiting at the end
    // of the response, past the default window, and acknowledges.
    CHECK(peer.words_reported == twin.outgoing().words().size());
    CHECK(peer.reason == m141::Ale2GLinkAbort::none);
    REQUIRE(peer.link.state() == m141::Ale2GLinkState::awaiting_response);
    REQUIRE(peer.link.on_frame(heard(twin.outgoing()).frame, now_ms(station)).action == Ale2GLinkAction::transmit);
    CHECK(peer.link.has_peer_lqa_report());
    CHECK(peer.link.has_peer_capabilities());

    // The acknowledgment on the air. The station's own window for it began at
    // its unkey, and the acknowledgment is a short frame.
    pass(station, on_air_ms(peer.link.outgoing().words().size()), [&](std::uint32_t) { REQUIRE(engine.view().link == LinkPhase::waiting_ack); });
    const auto acknowledgment = heard(peer.link.outgoing());
    REQUIRE(peer.link.on_transmit_complete(now_ms(station)).action == Ale2GLinkAction::linked);
    environment.incoming = acknowledgment;
    engine.step();
    engine.step();
    engine.step();
    REQUIRE(engine.view().link == LinkPhase::linked);
    CHECK(count_of(environment, "key") == 1U);

    // The caller that was given no words gave up on the response before its
    // last word.
    CHECK(silent.words_reported == 0U);
    CHECK(silent.reason == m141::Ale2GLinkAbort::response_timeout);
    CHECK(silent.gave_up_ms >= m141::ale_default_reply_window_ms);
    CHECK(silent.gave_up_ms < response_ms);
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("A response that asks for the capabilities and the version links in the time the frames take on the air", "[remote-ale-p2][engine][core-answers]")
{
    namespace m141 = ::modem::m141;
    Station station;
    station.hold_channel();
    auto& engine = station.engine;
    auto& environment = station.environment;
    Waiting peer{};
    peer.receiver_reports_words = true;
    Waiting silent{};
    REQUIRE(peer.link.configure("K1ABC").is_ok());
    REQUIRE(silent.link.configure("K1ABC").is_ok());
    Ale2GLinkStation twin;
    REQUIRE(twin.configure("KG7HF").is_ok());

    // This station's call, for the time it is on the air.
    REQUIRE(twin.begin_call("K1ABC", now_ms(station)));
    REQUIRE(call_now(station).status == CommandStatus::ok);
    engine.step();
    engine.step();
    engine.step();
    REQUIRE(engine.view().link == LinkPhase::calling);
    REQUIRE(environment.keyed);
    pass(station, on_air_ms(twin.outgoing().words().size()), [&](std::uint32_t) { REQUIRE(engine.view().link == LinkPhase::calling); });
    finish_playback(station);
    REQUIRE(engine.view().link == LinkPhase::waiting_response);
    static_cast<void>(twin.on_transmit_complete(now_ms(station)));
    REQUIRE(peer.link.on_frame(heard(twin.outgoing()).frame, now_ms(station)).action == Ale2GLinkAction::transmit);
    REQUIRE(silent.link.on_frame(heard(twin.outgoing()).frame, now_ms(station)).action == Ale2GLinkAction::transmit);

    // The response with the two requests in it, on the air: the station waits
    // for it on its own response window, which a response of this length fits.
    const auto response = asking_frame(false);
    pass(station, on_air_ms(response.words().size()), [&](std::uint32_t) { REQUIRE(engine.view().link == LinkPhase::waiting_response); });
    static_cast<void>(peer.link.on_transmit_complete(now_ms(station)));
    static_cast<void>(silent.link.on_transmit_complete(now_ms(station)));
    const auto response_end_ms = now_ms(station);

    REQUIRE(twin.on_frame(heard(response).frame, now_ms(station)).action == Ale2GLinkAction::transmit);
    const auto acknowledgment_ms = on_air_ms(twin.outgoing().words().size());
    REQUIRE(acknowledgment_ms > m141::ale_default_reply_window_ms); // or the case shows nothing
    environment.incoming = heard(response);
    engine.step();
    engine.step();
    engine.step();
    REQUIRE(engine.view().link == LinkPhase::waiting_ack); // the acknowledgment on the air: the engine's name for the core's acknowledging
    REQUIRE(count_of(environment, "key") == 2U);
    pass(station, acknowledgment_ms,
         [&](std::uint32_t on_air)
         {
             REQUIRE(engine.view().link == LinkPhase::waiting_ack);
             peer.turn(twin.outgoing().words(), on_air, now_ms(station), response_end_ms);
             silent.turn(twin.outgoing().words(), on_air, now_ms(station), response_end_ms);
         });
    finish_playback(station);
    REQUIRE(engine.view().link == LinkPhase::linked);
    CHECK(count_of(environment, "key") == 2U); // the call and the acknowledgment
    CHECK(count_of(environment, "unkey") == 2U);

    // The peer whose receiver reported the words is still waiting at the end of
    // the acknowledgment, past the default window, and links.
    CHECK(peer.words_reported == twin.outgoing().words().size());
    CHECK(peer.reason == m141::Ale2GLinkAbort::none);
    REQUIRE(peer.link.state() == m141::Ale2GLinkState::awaiting_ack);
    REQUIRE(peer.link.on_frame(heard(twin.outgoing()).frame, now_ms(station)).action == Ale2GLinkAction::linked);
    CHECK(peer.link.has_peer_capabilities());

    // The peer that was given no words gave up on the acknowledgment before
    // its last word. This station is linked from its unkey and has no word of
    // that; toward such a peer the link ends on the inactivity timeout, with
    // nothing more keyed.
    CHECK(silent.words_reported == 0U);
    CHECK(silent.reason == m141::Ale2GLinkAbort::acknowledgment_timeout);
    CHECK(silent.gave_up_ms >= m141::ale_default_reply_window_ms);
    CHECK(silent.gave_up_ms < acknowledgment_ms);
    REQUIRE(turns_until(station, [&] { return engine.view().link == LinkPhase::idle; }, 320));
    CHECK(count_of(environment, "key") == 2U);
    REQUIRE_FALSE(station.recorder.notices.empty());
    CHECK(station.recorder.notices.back().end == ExchangeEnd::inactivity);
}

TEST_CASE("A directed LQA call that gets no response, or loses its termination, ends on the existing bounds", "[remote-ale-p2][engine][lqa-unlink]")
{
    Exchange x;
    auto& engine = x.station.engine;
    auto& environment = x.station.environment;

    SECTION("no response: the core's reply window, and no termination")
    {
        x.call(true);
        const auto keys = count_of(environment, "key");
        x.advance(std::chrono::seconds{120});
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(count_of(environment, "key") == keys);
        REQUIRE_FALSE(x.station.recorder.notices.empty());
        CHECK(x.station.recorder.notices.back().outcome == ExchangeOutcome::no_response);
    }

    SECTION("the termination's playback fails: the link is dropped here, once")
    {
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        environment.playback_fails = true;
        x.advance(frame_gap + std::chrono::milliseconds{10});
        CHECK(count_of(environment, "key") == keys + 1U);
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(x.station.recorder.notices.back().outcome == ExchangeOutcome::failed);
        environment.playback_fails = false;
        x.advance(std::chrono::seconds{20});
        CHECK(count_of(environment, "key") == keys + 1U); // not tried again
    }

    SECTION("receive is never admitted again: the wait is bounded and the link stays up")
    {
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        environment.rx_wait = true;
        x.advance(frame_gap + std::chrono::seconds{6});
        CHECK(engine.view().link == LinkPhase::linked);
        CHECK(std::string_view{engine.view().detail.view()} == "Linked. The LQA link could not be ended automatically; use Unlink.");
        environment.rx_wait = false;
        x.advance(std::chrono::seconds{20});
        CHECK(engine.view().link == LinkPhase::linked); // given up, not resumed behind the operator's back
        CHECK(count_of(environment, "key") == keys);
        CHECK(action_of(engine.view(), Action::unlink).available); // the operator's Unlink still ends it
    }

    SECTION("receive is admitted again inside the wait: the termination goes out then, late and once")
    {
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        environment.rx_wait = true;
        x.advance(frame_gap + std::chrono::seconds{2});
        CHECK(engine.view().link == LinkPhase::linked);
        CHECK(count_of(environment, "key") == keys);
        environment.rx_wait = false;
        x.advance(std::chrono::milliseconds{10});
        CHECK(count_of(environment, "key") == keys + 1U);
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(std::string_view{engine.view().detail.view()} == "Link ended after the LQA exchange.");
    }

    SECTION("the first ready turn comes after the bound: nothing is keyed on it")
    {
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        environment.rx_wait = true;
        x.advance(frame_gap + std::chrono::milliseconds{4'900}); // inside the gap plus the 5 s wait
        REQUIRE(engine.view().link == LinkPhase::linked);
        REQUIRE(std::string_view{engine.view().detail.view()} != "Linked. The LQA link could not be ended automatically; use Unlink.");

        // Receive is admitted again, and the next turn is the first one past
        // the bound: no turn ran in between to give up on a path not ready.
        environment.rx_wait = false;
        x.advance(std::chrono::milliseconds{200});
        CHECK(count_of(environment, "key") == keys);
        CHECK(engine.view().link == LinkPhase::linked);
        CHECK(std::string_view{engine.view().detail.view()} == "Linked. The LQA link could not be ended automatically; use Unlink.");
        x.advance(std::chrono::seconds{20});
        CHECK(count_of(environment, "key") == keys);
        CHECK(action_of(engine.view(), Action::unlink).available);
    }

    SECTION("the output is lost: the link is dropped here, as any link is, and nothing is keyed")
    {
        x.call(true);
        x.link();
        const auto keys = count_of(environment, "key");
        environment.output_usable = false;
        x.advance(frame_gap + std::chrono::seconds{6});
        CHECK(engine.view().link == LinkPhase::idle);
        environment.output_usable = true;
        x.advance(std::chrono::seconds{20});
        CHECK(count_of(environment, "key") == keys);
    }
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("A directed LQA call the peer answers without a report ends itself and says the report is missing", "[remote-ale-p2][engine][lqa-unlink]")
{
    Exchange x;
    auto& engine = x.station.engine;
    auto& environment = x.station.environment;
    x.call(true, true, false);
    x.link();
    CHECK_FALSE(engine.view().peer_lqa.has_value()); // nothing delivered, and nothing made up
    CHECK(std::string_view{engine.view().detail.view()} == "Linked. The peer sent no LQA report.");
    {
        const auto& notices = x.station.recorder.notices;
        REQUIRE(notices.size() == 2U);
        CHECK(notices[0].outcome == ExchangeOutcome::request_sent);
        CHECK(notices[1].outcome == ExchangeOutcome::linked); // no peer_report_received
        CHECK(notices[1].lqa_requested);
    }
    const auto keys = count_of(environment, "key");
    x.advance(frame_gap + std::chrono::milliseconds{10});
    CHECK(count_of(environment, "key") == keys + 1U);
    const auto ended = engine.view();
    CHECK(ended.link == LinkPhase::idle);
    CHECK(std::string_view{ended.detail.view()} == "Link ended. The peer sent no LQA report.");
    CHECK(ended.scan == ScanPhase::manual_hold);
    {
        const auto& notices = x.station.recorder.notices;
        REQUIRE(notices.size() == 3U);
        CHECK(notices[2].outcome == ExchangeOutcome::unlinked);
        CHECK(notices[2].lqa_requested); // the record shows a request and no report
    }
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

TEST_CASE("Whatever ends a directed LQA link first, one termination at most goes out", "[remote-ale-p2][engine][lqa-unlink]")
{
    Exchange x;
    auto& engine = x.station.engine;
    auto& environment = x.station.environment;
    x.call(true);
    x.link();
    const auto keys = count_of(environment, "key");
    std::size_t expected = keys;

    SECTION("the operator's Unlink inside the frame gap")
    {
        REQUIRE(engine.perform(Action::unlink, engine.view().command_scope, {}, false, {}, 30U, 30U).status == CommandStatus::ok);
        x.steps();
        CHECK(engine.view().link == LinkPhase::idle);
        expected = keys + 1U;
    }

    SECTION("the peer's own termination inside the frame gap")
    {
        REQUIRE(x.peer.terminate_link());
        environment.incoming = heard(x.peer.outgoing());
        x.steps();
        CHECK(engine.view().link == LinkPhase::idle);
        CHECK(x.station.recorder.notices.back().end == ExchangeEnd::peer_closed);
    }

    SECTION("TX disabled inside the frame gap")
    {
        engine.set_transmit_permission(false);
        x.steps();
        CHECK(engine.view().link == LinkPhase::idle);
        engine.set_transmit_permission(true);
    }

    x.advance(std::chrono::seconds{20});
    CHECK(engine.view().link == LinkPhase::idle);
    CHECK(count_of(environment, "key") == expected);
    REQUIRE(engine.stop(StopCause::operator_stop) == CommandStatus::ok);
}

} // namespace modem_test
