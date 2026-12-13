/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem/m141/modulation/ale_tx_render_host.hpp"
#include "shared/ale/control_service.hpp"
#include "shared/ale/link_policy.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>

namespace modem_test
{
namespace
{

using namespace modem_app;
using namespace std::chrono_literals;

class MockClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {std::chrono::steady_clock::time_point{std::chrono::milliseconds{mMillis.load(std::memory_order_relaxed)}}, {}}; }
    void advance(std::chrono::milliseconds span) noexcept { mMillis.fetch_add(span.count(), std::memory_order_relaxed); }

private:
    std::atomic<std::int64_t> mMillis{1000};
};

class MockCapture final : public AleCaptureDevice
{
public:
    Status open(std::string_view, AleReceiveEpoch source, AleCaptureSink& sink) noexcept override
    {
        epoch = source;
        receiver = &sink;
        return Status::success();
    }

    Status start() noexcept override
    {
        if (stop_during_start != nullptr)
        {
            queued_stop.emplace(stop_during_start->submit(published_scope, {.action = AleControlAction::stop}));
            stop_during_start = nullptr;
        }
        return Status::success();
    }

    Status stop() noexcept override
    {
        if (stop_failures != 0U)
        {
            --stop_failures;
            return {StatusCode::io_error, "Mock capture still active"};
        }
        return Status::success();
    }

    Status close() noexcept override
    {
        receiver = nullptr;
        return Status::success();
    }

    [[nodiscard]] bool is_open() const noexcept override { return receiver != nullptr; }
    [[nodiscard]] std::uint32_t stream_errors() const noexcept override { return 0U; }

    Result<std::uint8_t> set_level(std::uint8_t percent) noexcept override
    {
        ++level_calls;
        return percent;
    }

    void samples(std::span<const float> data) const noexcept { receiver->on_capture_samples(epoch, data); }
    void gap() const noexcept { receiver->on_capture_gap(epoch, reported_capture_gap(480U)); }

    AleCaptureSink* receiver{};
    AleReceiveEpoch epoch{};
    AleControlService* stop_during_start{};
    AleControlScope published_scope{};
    std::optional<Result<AleControlTicket>> queued_stop{};
    unsigned stop_failures{};
    unsigned level_calls{};
};

struct RadioState
{
    std::uint64_t frequency{};
    unsigned tunes{};
    unsigned prepares{};
    unsigned destroyed{};
    bool complete{};
    bool unkey_fails{};
};

class MockRadioPorts final : public AleRadioPorts, private AleScanRadio, private AlePlaybackPort
{
public:
    explicit MockRadioPorts(RadioState& state) noexcept : mState{state} {}
    ~MockRadioPorts() override { ++mState.destroyed; }
    [[nodiscard]] AleScanRadio& scan_radio() noexcept override { return *this; }
    [[nodiscard]] AlePlaybackPort& playback() noexcept override { return *this; }
    [[nodiscard]] Status confirm_receive() noexcept override { return Status::success(); }

    [[nodiscard]] Status unkey() noexcept override { return mState.unkey_fails ? Status{StatusCode::io_error, "Mock radio release pending"} : Status::success(); }

private:
    [[nodiscard]] bool available() const noexcept override { return true; }
    [[nodiscard]] Result<AleConfirmedTune> tune_usb(std::uint64_t frequency_hz) noexcept override
    {
        ++mState.tunes;
        mState.frequency = frequency_hz;
        return AleConfirmedTune{frequency_hz, true};
    }

    [[nodiscard]] Status prepare(std::string_view, std::span<const float> samples) noexcept override
    {
        ++mState.prepares;
        mState.complete = false;
        return samples.empty() ? Status{StatusCode::invalid_argument, "Expected rendered samples"} : Status::success();
    }

    [[nodiscard]] Status confirm_channel(std::uint64_t frequency_hz) noexcept override
    {
        return frequency_hz == mState.frequency ? Status::success() : Status{StatusCode::io_error, "Mock tune mismatch"};
    }

    // Allow delayed callback data to model an RX observation queued in the
    // same control turn as output completion. No audio or radio is opened.
    [[nodiscard]] Status mute_receive(bool) noexcept override { return Status::success(); }
    [[nodiscard]] Status key(std::optional<std::uint32_t> = {}) noexcept override { return Status::success(); }
    [[nodiscard]] bool key_expired() const noexcept override { return false; }
    [[nodiscard]] Status play() noexcept override { return Status::success(); }
    [[nodiscard]] AlePlaybackProgress progress() const noexcept override { return {1U, mState.complete ? 1U : 0U, false}; }
    [[nodiscard]] Status close() noexcept override { return Status::success(); }

    RadioState& mState;
};

class MockRadioFactory final : public AleRadioFactory
{
public:
    [[nodiscard]] Result<std::unique_ptr<AleRadioPorts>> create(AleLiveInput& input, std::string_view) noexcept override
    {
        if (null_provider)
        {
            return std::unique_ptr<AleRadioPorts>{};
        }
        capture = &input;
        return std::unique_ptr<AleRadioPorts>{std::make_unique<MockRadioPorts>(state)};
    }

    RadioState state{};
    AleLiveInput* capture{};
    bool null_provider{};
};

class ProfileFile
{
public:
    explicit ProfileFile(std::string_view suffix)
        : mPath{std::filesystem::temp_directory_path() /
                (std::string{"modem-st02-"} + std::string{suffix} + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".conf")}
    {
    }

    ~ProfileFile()
    {
        std::error_code error;
        static_cast<void>(std::filesystem::remove(mPath, error));
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return mPath; }

private:
    std::filesystem::path mPath;
};

AleStationProfile mock_profile()
{
    return {.name = "ST02 mock",
            .own_address = "NORTH",
            .source_kind = AleSourceKind::live,
            .input_identity = "capture",
            .radio_identity = "radio",
            .channels = {{"A", "First", 7'102'000U, AleChannelMode::usb, true, true}, {"B", "Second", 14'109'000U}},
            .scan_lists = {{"LIST", "Scan", {"A", "B"}, 200U}},
            .selected_scan_list_id = "LIST",
            .selected_channel_id = "A"};
}

AleControlUpdate perform(AleControlService& service, AleControlCommand command, StatusCode expected = StatusCode::ok)
{
    const auto action = command.action;
    const auto ticket = service.submit(service.scope(), std::move(command));
    REQUIRE(ticket);
    service.step();
    auto update = service.collect();
    const auto& outcome = action == AleControlAction::stop ? update.stop_result : update.ordinary_result;
    REQUIRE(outcome);
    CHECK(outcome->ticket == ticket.value());
    CHECK(outcome->error.code == expected);
    return update;
}

TEST_CASE("ALE reserved Stop spans an in-flight Start and retains the failed inner Stop", "[standalone-terminal][standalone-st02]")
{
    MockClock clock;
    MockCapture device;
    const ProfileFile file{"stop"};
    AleControlService service{clock, file.path(), false, &device};
    auto group_profile = mock_profile();
    group_profile.scan_lists.front().group_policy = AleScanListPolicy{false, false};
    static_cast<void>(perform(service, {.action = AleControlAction::apply, .profile = group_profile}, StatusCode::unavailable));
    CHECK_FALSE(std::filesystem::exists(file.path()));
    static_cast<void>(perform(service, {.action = AleControlAction::apply, .profile = mock_profile()}));

    device.published_scope = service.scope();
    device.stop_during_start = &service;
    device.stop_failures = 2U;
    const auto listen = service.submit(device.published_scope, {.action = AleControlAction::listen});
    REQUIRE(listen);
    service.step(); // Fake capture submits Stop from inside Start.
    REQUIRE(device.queued_stop);
    REQUIRE(*device.queued_stop);
    service.step(); // Stop still targets this owner after Start publishes the new epoch.

    auto update = service.collect();
    REQUIRE(update.ordinary_result);
    REQUIRE(update.stop_result);
    CHECK(update.ordinary_result->ticket == listen.value());
    CHECK(update.ordinary_result->error.code == StatusCode::ok);
    CHECK(update.stop_result->ticket == device.queued_stop->value());
    CHECK(update.stop_result->error.code == StatusCode::io_error);
    CHECK(update.snapshot.stop_required);
    CHECK(device.is_open());
    const auto inner_stop = update.snapshot.receive.session.stop_request;
    CHECK(inner_stop.request != 0U);
    const auto blocked = service.submit(update.snapshot.scope, {.action = AleControlAction::listen});
    REQUIRE_FALSE(blocked);
    CHECK(blocked.error().code == StatusCode::busy);

    update = perform(service, {.action = AleControlAction::stop}, StatusCode::io_error);
    CHECK(update.snapshot.receive.session.stop_request == inner_stop);
    update = perform(service, {.action = AleControlAction::stop});
    CHECK_FALSE(update.snapshot.stop_required);
    CHECK_FALSE(device.is_open());

    static_cast<void>(perform(service, {.action = AleControlAction::listen}));
    device.stop_failures = 1U;
    update = perform(service, {.action = AleControlAction::restart}, StatusCode::io_error);
    CHECK(update.snapshot.stop_required);
    const auto refused_level = service.submit(update.snapshot.scope, {.action = AleControlAction::set_level, .receive_level = 35U});
    REQUIRE_FALSE(refused_level);
    CHECK(refused_level.error().code == StatusCode::busy);
    static_cast<void>(perform(service, {.action = AleControlAction::stop}));
    static_cast<void>(perform(service, {.action = AleControlAction::listen}));
    const auto scope = service.scope();
    const auto level = service.submit(scope, {.action = AleControlAction::set_level, .receive_level = 35U});
    REQUIRE(level);
    REQUIRE(service.submit(scope, {.action = AleControlAction::stop}));
    service.step();
    service.step();
    update = service.collect();
    REQUIRE(update.ordinary_result);
    REQUIRE(update.stop_result);
    CHECK(update.ordinary_result->ticket == level.value());
    CHECK(update.ordinary_result->error.code == StatusCode::invalid_argument);
    CHECK(update.stop_result->error.code == StatusCode::ok);
    CHECK(device.level_calls == 0U);
    CHECK_FALSE(device.is_open());
    CHECK(service.shutdown().code == StatusCode::ok);

    AleControlService replay{clock};
    const auto queued = replay.submit(replay.scope(), {.action = AleControlAction::restore});
    REQUIRE(queued);
    const AleReceiveProfileDraft draft{"ABC", AleSourceKind::replay, "recording", "A"};
    CHECK(replay.prepare_replay("unused.wav", draft, AleReplayPacing::accelerated).code == StatusCode::busy);
    CHECK(replay.shutdown().code == StatusCode::ok);
    const auto cancelled = replay.collect();
    REQUIRE(cancelled.ordinary_result);
    CHECK(cancelled.ordinary_result->ticket == queued.value());
    CHECK(replay.prepare_replay("unused.wav", draft, AleReplayPacing::accelerated).code == StatusCode::unavailable);
}

void feed_frame(AleLiveInput& input, MockCapture& device, const modem::m141::Ale2GFrame& frame)
{
    const auto audio = ::modem::m141::render_ale_playback(frame);
    REQUIRE(audio);
    REQUIRE(device.is_open());
    const auto before = input.live_snapshot().processed_samples;
    constexpr auto block = AleLiveInput::maximum_capture_samples;
    constexpr auto margin = 4U * block;
    const auto samples = std::span{audio.value()};
    constexpr std::array<float, block> silence{};
    auto offset = std::size_t{};
    const auto deadline = std::chrono::steady_clock::now() + 3s;

    auto drain = [&](std::uint64_t target)
    {
        for (;;)
        {
            const auto snapshot = input.live_snapshot();
            REQUIRE(snapshot.dropped_blocks == 0U);
            if (snapshot.processed_samples >= target)
            {
                return;
            }
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
    };
    while (offset < samples.size())
    {
        const auto amount = std::min(block, samples.size() - offset);
        device.samples(samples.subspan(offset, amount));
        offset += amount;
        if (offset > margin)
        {
            drain(before + offset - margin);
        }
    }
    // Live capture has no EOF to finish the assembler.
    constexpr auto tail = (modem::m141::ale_symbols_per_word * modem::m141::ale_samples_per_symbol / block) + 2U;
    for (std::size_t i = 0U; i < tail; ++i)
    {
        device.samples(silence);
        offset += block;
        if (offset > margin)
        {
            drain(before + offset - margin);
        }
    }
    drain(before + offset);
}

TEST_CASE("ALE retires playback before queued RX and freezes the scan through the exchange", "[standalone-terminal][standalone-st02]")
{
    using namespace modem::m141;

    MockClock clock;
    MockCapture device;
    MockRadioFactory factory;
    const ProfileFile file{"link"};
    AleControlService service{clock, file.path(), false, &device, &factory};
    static_cast<void>(perform(service, {.action = AleControlAction::apply, .profile = mock_profile()}));
    factory.null_provider = true;
    CHECK_FALSE(perform(service, {.action = AleControlAction::start_scan}, StatusCode::internal_error).snapshot.radio_owned);
    factory.null_provider = false;

    static_cast<void>(perform(service, {.action = AleControlAction::start_scan}));
    clock.advance(100ms);
    service.step();
    auto update = service.collect();
    REQUIRE(update.snapshot.scan.phase == AleScanPhase::scanning);
    const auto capture_tag = update.snapshot.scan.capture_tag;
    REQUIRE(capture_tag != 0U);
    CHECK(perform(service, {.action = AleControlAction::hold_scan}).snapshot.scan.phase == AleScanPhase::manual_hold);
    // No samples have reached the decoder yet. A long hold must not spend
    // the resumed scan's time to receive its first fresh verdict.
    clock.advance(AleScanCoordinator::missing_verdict_timeout + 1ms);
    update = perform(service, {.action = AleControlAction::resume_scan});
    REQUIRE(update.snapshot.scan.phase == AleScanPhase::scanning);
    CHECK(update.snapshot.scan.capture_tag == capture_tag);
    CHECK(factory.state.tunes == 1U);
    static_cast<void>(perform(service, {.action = AleControlAction::arm_link, .output_device = {'m', 'o', 'c', 'k'}}));
    static_cast<void>(perform(service, {.action = AleControlAction::toggle_answer}));

    Ale2GFrame call;
    REQUIRE(ale_build_individual_call(call, "NORTH", "SOUTH", ale_default_scanning_words, Ale2GWordType::tis).is_ok());
    REQUIRE(factory.capture != nullptr);
    feed_frame(*factory.capture, device, call);
    service.step();
    update = service.collect();
    REQUIRE(update.snapshot.link.link.state == Ale2GLinkState::responding);
    REQUIRE(update.snapshot.link.link.pending_transmission);
    CHECK(update.snapshot.scan.phase == AleScanPhase::manual_hold);

    clock.advance(650ms);
    service.step();
    CHECK(factory.state.tunes == 1U);

    Ale2GFrame acknowledgment;
    REQUIRE(ale_build_reply(acknowledgment, "NORTH", "SOUTH", Ale2GWordType::twas).is_ok());
    device.gap();
    feed_frame(*factory.capture, device, acknowledgment);
    update = service.collect();
    REQUIRE(update.snapshot.link.link.state == Ale2GLinkState::responding);
    REQUIRE(update.snapshot.link.link.pending_transmission);
    factory.state.complete = true;
    service.step(); // Output completion and the raw ACK are ready in this turn.
    update = service.collect();
    CHECK(update.snapshot.link.link.state == Ale2GLinkState::linked);
    CHECK(update.snapshot.scan.capture_tag == capture_tag);
    CHECK(factory.state.prepares == 1U);
    CHECK(factory.state.tunes == 1U);

    factory.state.unkey_fails = true;
    CHECK(perform(service, {.action = AleControlAction::stop}, StatusCode::io_error).snapshot.radio_owned);
    CHECK(factory.state.destroyed == 0U);
    factory.state.unkey_fails = false;
    CHECK_FALSE(perform(service, {.action = AleControlAction::stop}).snapshot.radio_owned);
    CHECK(factory.state.destroyed == 1U);
    CHECK(service.shutdown().code == StatusCode::ok);
}

TEST_CASE("A recovered leading repeat only completes the exact expected ALE exchange", "[standalone-terminal][standalone-st02]")
{
    using namespace ::modem::m141;

    auto receive_after_first_word = [](const Ale2GFrame& frame)
    {
        Ale2GFrameAssembler receiver;
        std::size_t symbol = ale_symbols_per_word;
        for (const auto word : frame.words().subspan(1U))
        {
            symbol += ale_symbols_per_word;
            REQUIRE_FALSE(receiver.add(Ale2GReceivedWord{.word = word, .symbol_index = symbol}));
        }
        REQUIRE(receiver.flush());
        REQUIRE(receiver.completed().acquired_mid_chain);
        return receiver.completed();
    };

    Ale2GFrame sent;
    REQUIRE(ale_build_reply(sent, "NORTH", "BRAVO", Ale2GWordType::tis, ale_build_lqa_word({})).is_ok());
    const auto reply = receive_after_first_word(sent);
    CHECK(recovered_ale_reply_matches(reply, "NORTH", "BRAVO", Ale2GLinkState::awaiting_response));
    CHECK_FALSE(recovered_ale_reply_matches(reply, "NORTH", "OTHER", Ale2GLinkState::awaiting_response));
    CHECK_FALSE(recovered_ale_reply_matches(reply, "NORTH", "BRAVO", Ale2GLinkState::idle));

    auto conflicting = reply;
    REQUIRE(conflicting.element_count < conflicting.elements.size());
    std::move_backward(conflicting.elements.begin(), conflicting.elements.begin() + conflicting.element_count,
                       conflicting.elements.begin() + conflicting.element_count + 1U);
    std::ranges::copy(std::string_view{"OTHER"}, conflicting.elements.front().text.begin());
    conflicting.elements.front().length = 5U;
    ++conflicting.element_count;
    CHECK_FALSE(recovered_ale_reply_matches(conflicting, "NORTH", "BRAVO", Ale2GLinkState::awaiting_response));

    REQUIRE(ale_build_reply(sent, "BRAVO", "NORTH", Ale2GWordType::twas).is_ok());
    const auto ack = receive_after_first_word(sent);
    CHECK(recovered_ale_reply_matches(ack, "BRAVO", "NORTH", Ale2GLinkState::awaiting_ack));
    CHECK_FALSE(recovered_ale_reply_matches(ack, "BRAVO", "NORTH", Ale2GLinkState::awaiting_response));

    // The core encodes termination with the ACK shape and no message section.
    CHECK(recovered_ale_reply_matches(ack, "BRAVO", "NORTH", Ale2GLinkState::linked));
    CHECK_FALSE(recovered_ale_reply_matches(ack, "BRAVO", "OTHER", Ale2GLinkState::linked));
    CHECK_FALSE(recovered_ale_reply_matches(reply, "NORTH", "BRAVO", Ale2GLinkState::linked));
    REQUIRE(ale_build_reply(sent, "BRAVO", "NORTH", Ale2GWordType::twas, ale_build_lqa_word({})).is_ok());
    CHECK_FALSE(recovered_ale_reply_matches(receive_after_first_word(sent), "BRAVO", "NORTH", Ale2GLinkState::linked));
}

} // namespace
} // namespace modem_test
