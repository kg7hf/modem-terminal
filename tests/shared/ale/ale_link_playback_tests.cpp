/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem/m141/modulation/ale_tx_render_host.hpp"
#include "shared/ale/link_playback.hpp"
#include "shared/ale/receive_decoder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <ratio>
#include <span>
#include <string_view>
#include <vector>

namespace modem_test
{
using namespace ::modem_app;
using namespace std::chrono_literals;

class PlaybackClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {time, {}}; }

    std::chrono::steady_clock::time_point time{};
};

enum class PlaybackStep
{
    prepare,
    confirm,
    mute,
    key,
    start_audio,
    unkey,
    close_audio,
    unmute
};

class FakePlaybackPort final : public AlePlaybackPort
{
public:
    [[nodiscard]] bool available() const noexcept override { return online; }
    [[nodiscard]] Status prepare(std::string_view name, std::span<const float> samples) noexcept override
    {
        steps.push_back(PlaybackStep::prepare);
        CHECK(name == "mock-playback");
        CHECK_FALSE(samples.empty());
        borrowed = samples;
        return prepare_outcome;
    }
    [[nodiscard]] Status confirm_channel(std::uint64_t frequency_hz) noexcept override
    {
        steps.push_back(PlaybackStep::confirm);
        CHECK(frequency_hz == 7'102'000U);
        return confirm_outcome;
    }
    [[nodiscard]] Status mute_receive(bool muted) noexcept override
    {
        steps.push_back(muted ? PlaybackStep::mute : PlaybackStep::unmute);
        return muted ? mute_outcome : resume_outcome;
    }
    [[nodiscard]] Status key(std::optional<std::uint32_t> budget = {}) noexcept override
    {
        key_budget = budget;
        steps.push_back(PlaybackStep::key);
        return key_outcome;
    }
    [[nodiscard]] bool key_expired() const noexcept override { return expired; }
    [[nodiscard]] bool radio_pending() const noexcept override { return pending_radio; }
    [[nodiscard]] Status play() noexcept override
    {
        steps.push_back(PlaybackStep::start_audio);
        CHECK_FALSE(borrowed.empty());
        return play_outcome;
    }
    [[nodiscard]] AlePlaybackProgress progress() const noexcept override { return reported; }
    [[nodiscard]] Status unkey() noexcept override
    {
        steps.push_back(PlaybackStep::unkey);
        return unkey_outcome;
    }
    [[nodiscard]] Status close() noexcept override
    {
        steps.push_back(PlaybackStep::close_audio);
        if (close_outcome.is_ok())
        {
            borrowed = {};
        }
        return close_outcome;
    }

    std::vector<PlaybackStep> steps{};
    std::span<const float> borrowed{};
    Status prepare_outcome{};
    Status confirm_outcome{};
    Status key_outcome{};
    Status play_outcome{};
    Status unkey_outcome{};
    Status close_outcome{};
    Status mute_outcome{};
    Status resume_outcome{};
    AlePlaybackProgress reported{};
    std::optional<std::uint32_t> key_budget{};
    bool online{true};
    bool expired{};
    bool pending_radio{};
};

static constexpr AleLinkChannelState channel{1U, 2U, true, true, true, true, true, 7'102'000U};
static constexpr AleLinkTransmissionToken token{channel.session, channel.channel_generation, 1U};
static constexpr Status failed_device{StatusCode::io_error, "Mock device failure"};
static constexpr std::size_t scanning_words = 12U;

[[nodiscard]] static ::modem::m141::Ale2GFrame individual_call()
{
    ::modem::m141::Ale2GFrame frame{};
    REQUIRE(::modem::m141::ale_build_individual_call(frame, "NORTH", "ALPHA", scanning_words, ::modem::m141::Ale2GWordType::tis).is_ok());
    return frame;
}

TEST_CASE("A transmission that does not fit the transmit storage is refused before any device is touched", "[ale-terminal][ale-p09]")
{
    using namespace ::modem::m141;
    FakePlaybackPort port;
    PlaybackClock clock;
    std::vector<float> samples(4000U);
    std::vector<std::uint8_t> symbols(10U);
    AleLinkPlayback playback{port, clock, ::modem::m141::AleTxStorage{samples, symbols}};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());

    const auto sounding = playback.start_sounding(token, Ale2GWordType::twas, "KG7HF", 20s);
    CHECK(sounding.code == StatusCode::buffer_too_small);
    REQUIRE(playback.configure_call_scan_time(30U).is_ok());
    const auto call = playback.start(token, individual_call(), scanning_words);
    CHECK(call.code == StatusCode::buffer_too_small);
    // The port saw nothing: no device was acquired, no channel confirmed, nothing keyed.
    CHECK(port.steps.empty());
    CHECK_FALSE(port.key_budget);
    CHECK(port.borrowed.empty());
    // Nothing is held, so the playback is clean and can be drained and reused.
    CHECK(playback.ready());
    REQUIRE(playback.stop_and_drain().is_ok());
    CHECK(port.steps.empty());
}

TEST_CASE("ALE manual sounding rounds up whole addresses and keeps one checked playback grant", "[ale-terminal][ale-p09]")
{
    using namespace ::modem::m141;
    FakePlaybackPort port;
    PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    CHECK(playback.start_sounding(token, Ale2GWordType::twas, "KG7HF", 4s).code == StatusCode::invalid_argument);
    CHECK(playback.start_sounding(token, Ale2GWordType::tis, "KG7HF", 61s).code == StatusCode::invalid_argument);
    CHECK(port.steps.empty());

    constexpr std::array targets{20s, 30s, 35s};
    constexpr std::array rendered_ms{20384U, 30576U, 35280U};
    for (std::size_t index = 0U; index < targets.size(); ++index)
    {
        CAPTURE(targets[index].count());
        REQUIRE(playback.start_sounding(token, Ale2GWordType::twas, "KG7HF", targets[index]).is_ok());
        CHECK(port.borrowed.size() == static_cast<std::size_t>(rendered_ms[index]) * 48U);
        CHECK_FALSE(port.key_budget);
        CHECK_FALSE(playback.poll_completion());
        REQUIRE(playback.stop_and_drain().is_ok());
        const std::vector expected{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::mute, PlaybackStep::key,
                                   PlaybackStep::start_audio, PlaybackStep::unkey, PlaybackStep::close_audio, PlaybackStep::unmute};
        CHECK(port.steps == expected);
        CHECK(port.borrowed.empty());
        port.steps.clear();
    }
}

TEST_CASE("ALE long TWAS and TIS audio decode a complete fifteen-character sounding", "[ale-terminal][ale-p09]")
{
    using namespace ::modem::m141;

    struct SoundingCapture final : AleObservationSink
    {
        Status publish(AleReceiveEpoch, const AleObservationView& observation) noexcept override
        {
            if (observation.kind == AleObservationKind::sounding && observation.frame != nullptr)
            {
                ++soundings;
                origin_matches = observation.origin_address == "ABCDEFGHIJKLMNO";
                invites_response = observation.frame->invites_response;
            }
            return Status::success();
        }

        unsigned soundings{};
        bool origin_matches{};
        bool invites_response{};
    };

    for (const auto conclusion : {Ale2GWordType::twas, Ale2GWordType::tis})
    {
        CAPTURE(static_cast<unsigned>(conclusion));
        FakePlaybackPort port;
        PlaybackClock clock;
        ::modem::m141::AleHostTxStorage tx_storage;
        AleLinkPlayback playback{port, clock, tx_storage.view()};
        REQUIRE(playback.configure_device("mock-playback").is_ok());
        REQUIRE(playback.bind_channel(channel).is_ok());
        REQUIRE(playback.start_sounding(token, conclusion, "ABCDEFGHIJKLMNO", 35s).is_ok());
        REQUIRE(port.borrowed.size() == 35'280U * 48U);

        SoundingCapture capture;
        const auto decoder = std::make_unique<AleReceiveDecoder>();
        REQUIRE(decoder->open({1U, 1U}, capture).is_ok());
        auto samples = port.borrowed;
        while (!samples.empty())
        {
            const auto count = std::min(samples.size(), AleReceiveDecoder::maximum_input_samples);
            REQUIRE(decoder->process_audio(samples.first(count)).is_ok());
            samples = samples.subspan(count);
        }
        REQUIRE(decoder->finish().is_ok());
        CHECK(capture.soundings == 1U);
        CHECK(capture.origin_matches);
        CHECK(capture.invites_response == (conclusion == Ale2GWordType::tis));
        REQUIRE(playback.stop_and_drain().is_ok());
    }
}

TEST_CASE("ALE configured call scan time affects only the initial output and preserves checked cancellation", "[ale-terminal][ale-p09]")
{
    using namespace ::modem::m141;
    FakePlaybackPort port;
    PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    REQUIRE(playback.configure_call_scan_time(30U).is_ok());
    REQUIRE(playback.start(token, individual_call(), scanning_words).is_ok());
    CHECK(port.borrowed.size() == 83U * ale_symbols_per_word * ale_samples_per_symbol);
    CHECK(playback.configure_call_scan_time(35U).code == StatusCode::busy);
    CHECK_FALSE(playback.poll_completion());
    REQUIRE(playback.stop_and_drain().is_ok());
    const std::vector expected{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::mute, PlaybackStep::key,
                               PlaybackStep::start_audio, PlaybackStep::unkey, PlaybackStep::close_audio, PlaybackStep::unmute};
    CHECK(port.steps == expected);

    Ale2GFrame reply{};
    REQUIRE(ale_build_reply(reply, "ALPHA", "NORTH", Ale2GWordType::tis).is_ok());
    const auto reference = ::modem::m141::render_ale_playback(reply);
    REQUIRE(reference);
    REQUIRE(playback.start(token, reply, 0U, 900U).is_ok());
    CHECK(std::ranges::equal(port.borrowed, reference.value()));
    CHECK(port.key_budget == 900U);
    REQUIRE(playback.stop_and_drain().is_ok());
}

TEST_CASE("ALE playback deadline avoids floating rounding for a long message call and performs checked cleanup", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback", 0ms).is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    REQUIRE(playback.configure_call_scan_time(60U).is_ok());
    ::modem::m141::Ale2GFrame frame{};
    REQUIRE(::modem::m141::ale_build_message(frame, "NORTH", "ALPHA", "ABCDEFGHIJKLMNO", scanning_words, ::modem::m141::Ale2GWordType::tis).is_ok());
    REQUIRE(playback.start(token, frame, scanning_words).is_ok());
    // 165 words is a real long scan call with a five-word AMD. The old floating
    // expression rounded this exact 64,680 ms duration up to 64,681 ms.
    REQUIRE(port.borrowed.size() == 3'104'640U);
    port.reported = {1U, 0U, false}; // Output never reports completion.
    REQUIRE_FALSE(playback.poll_completion()); // Starts audio after key confirmation.
    using SampleTime = std::chrono::duration<std::int64_t, std::ratio<1, 48000>>;
    const auto duration = std::chrono::ceil<std::chrono::milliseconds>(SampleTime{static_cast<std::int64_t>(port.borrowed.size())});
    clock.time += duration + 5s - 1ms;
    CHECK_FALSE(playback.poll_completion());
    clock.time += 1ms;
    const auto completion = playback.poll_completion();
    REQUIRE(completion);
    CHECK(completion->token == token);
    CHECK(completion->outcome.code == StatusCode::io_error);
    CHECK(port.borrowed.empty());
    const std::vector finished{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::mute, PlaybackStep::key,
                              PlaybackStep::start_audio, PlaybackStep::unkey, PlaybackStep::close_audio, PlaybackStep::unmute};
    CHECK(port.steps == finished);
}

TEST_CASE("ALE playback settles after key and waits for the terminal buffer before unkey", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback", 80ms).is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    REQUIRE(playback.start(token, individual_call(), scanning_words, 1000U).is_ok());
    CHECK(port.key_budget == 920U);
    const std::vector initial{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::mute, PlaybackStep::key};
    CHECK(port.steps == initial);
    clock.time += 79ms;
    CHECK_FALSE(playback.poll_completion().has_value());
    CHECK(port.steps == initial);

    clock.time += 1ms;
    port.reported = {4U, 3U, false};
    CHECK_FALSE(playback.poll_completion().has_value());
    CHECK(port.steps.back() == PlaybackStep::start_audio);
    CHECK_FALSE(port.borrowed.empty());
    port.reported.completed_buffers = 4U;
    const auto complete = playback.poll_completion();
    REQUIRE(complete.has_value());
    CHECK(complete->token == token);
    CHECK(complete->outcome.is_ok());
    const std::vector finished{PlaybackStep::prepare,     PlaybackStep::confirm, PlaybackStep::mute,        PlaybackStep::key,
                               PlaybackStep::start_audio, PlaybackStep::unkey,   PlaybackStep::close_audio, PlaybackStep::unmute};
    CHECK(port.steps == finished);
    CHECK(port.borrowed.empty());
    CHECK_FALSE(playback.poll_completion().has_value());
}

TEST_CASE("ALE playback excludes unauthorized and unconfirmed transmission from keying", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    const PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    auto denied = channel;
    denied.channel_tx_permitted = false;
    REQUIRE(playback.bind_channel(denied).is_ok());
    CHECK(playback.start(token, individual_call(), scanning_words).code == StatusCode::unavailable);
    CHECK(port.steps.empty());
    REQUIRE(playback.bind_channel(channel).is_ok());
    port.confirm_outcome = {StatusCode::io_error, "Mock simplex or channel readback was not confirmed"};
    CHECK(playback.start(token, individual_call(), scanning_words).code == StatusCode::io_error);
    REQUIRE(playback.stop_and_drain().is_ok());
    const std::vector refused{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::close_audio};
    CHECK(port.steps == refused);
}

TEST_CASE("ALE partial playback preparation and key failures drain acquired resources", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    const PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    SECTION("Preparation retained a borrowed audio buffer")
    {
        port.prepare_outcome = failed_device;
        CHECK(playback.start(token, individual_call(), scanning_words).code == StatusCode::io_error);
        CHECK_FALSE(port.borrowed.empty());
        REQUIRE(playback.stop_and_drain().is_ok());
        const std::vector cleanup{PlaybackStep::prepare, PlaybackStep::close_audio};
        CHECK(port.steps == cleanup);
    }
    SECTION("Key failed without proving a return to receive")
    {
        port.key_outcome = failed_device;
        CHECK(playback.start(token, individual_call(), scanning_words).code == StatusCode::io_error);
        REQUIRE(playback.stop_and_drain().is_ok());
        const std::vector cleanup{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::mute, PlaybackStep::key, PlaybackStep::unkey, PlaybackStep::close_audio, PlaybackStep::unmute};
        CHECK(port.steps == cleanup);
    }
    SECTION("Capture retained its pre-TX stream")
    {
        port.mute_outcome = failed_device;
        CHECK(playback.start(token, individual_call(), scanning_words).code == StatusCode::io_error);
        REQUIRE(playback.stop_and_drain().is_ok());
        const std::vector cleanup{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::mute, PlaybackStep::close_audio, PlaybackStep::unmute};
        CHECK(port.steps == cleanup);
    }
    CHECK(port.borrowed.empty());
}

TEST_CASE("ALE playback failures report outcome only after cleanup attempts", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    REQUIRE(playback.start(token, individual_call(), scanning_words).is_ok());
    SECTION("Playback start")
    {
        port.play_outcome = failed_device;
    }
    SECTION("Audio failed")
    {
        port.reported.failed = true;
    }
    SECTION("Device expired")
    {
        port.expired = true;
    }
    SECTION("Playback never completed")
    {
        CHECK_FALSE(playback.poll_completion().has_value());
        clock.time += 1min;
    }
    const auto completed = playback.poll_completion();
    REQUIRE(completed.has_value());
    CHECK(completed->token == token);
    CHECK_FALSE(completed->outcome.is_ok());
    REQUIRE(port.steps.size() >= 3U);
    CHECK(port.steps.at(port.steps.size() - 3U) == PlaybackStep::unkey);
    CHECK(port.steps.at(port.steps.size() - 2U) == PlaybackStep::close_audio);
    CHECK(port.steps.back() == PlaybackStep::unmute);
}

TEST_CASE("ALE Stop during key settle retains faulted cleanup and retries without playing", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    const PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback", 80ms).is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    REQUIRE(playback.start(token, individual_call(), scanning_words).is_ok());
    SECTION("Unkey failed")
    {
        port.unkey_outcome = failed_device;
    }
    SECTION("Audio ownership was retained")
    {
        port.close_outcome = failed_device;
    }
    SECTION("Fresh receive capture could not restart")
    {
        port.resume_outcome = failed_device;
    }
    CHECK(playback.stop_and_drain().code == StatusCode::io_error);
    CHECK_FALSE(playback.poll_completion().has_value());
    CHECK(playback.bind_channel({}).code == StatusCode::busy);
    std::vector first_stop{PlaybackStep::prepare, PlaybackStep::confirm, PlaybackStep::mute, PlaybackStep::key, PlaybackStep::unkey};
    if (port.unkey_outcome.is_ok())
    {
        first_stop.push_back(PlaybackStep::close_audio);
    }
    else
    {
        CHECK_FALSE(port.borrowed.empty());
    }
    if (port.resume_outcome.is_ok())
    {
        CHECK(port.steps == first_stop);
    }
    else
    {
        CHECK(port.steps.back() == PlaybackStep::unmute);
    }
    port.unkey_outcome = Status::success();
    port.close_outcome = Status::success();
    port.resume_outcome = Status::success();
    REQUIRE(playback.stop_and_drain().is_ok());
    CHECK(port.steps.back() == PlaybackStep::unmute);
    REQUIRE(playback.bind_channel({}).is_ok());
}

TEST_CASE("ALE asynchronous radio preparation retains silent output until Stop confirms receive", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback", 80ms).is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    port.pending_radio = true;
    port.key_outcome = {StatusCode::busy, "Radio preparation is pending"};
    SECTION("Explicit Stop during unbounded manual preparation")
    {
        REQUIRE(playback.start(token, individual_call(), scanning_words).is_ok());
        const auto retained_samples = port.borrowed;
        REQUIRE_FALSE(retained_samples.empty());
        clock.time += 5s;
        CHECK_FALSE(playback.poll_completion().has_value());
        CHECK(std::ranges::count(port.steps, PlaybackStep::start_audio) == 0);

        port.unkey_outcome = {StatusCode::busy, "Radio cancellation is pending"};
        CHECK(playback.stop_and_drain().code == StatusCode::busy);
        CHECK_FALSE(playback.poll_completion().has_value());
        CHECK(playback.bind_channel({}).code == StatusCode::busy);
        CHECK(port.borrowed.data() == retained_samples.data());
        CHECK(port.borrowed.size() == retained_samples.size());
        CHECK(std::ranges::count(port.steps, PlaybackStep::close_audio) == 0);
        CHECK(std::ranges::count(port.steps, PlaybackStep::unmute) == 0);

        port.pending_radio = false;
        port.unkey_outcome = failed_device;
        CHECK(playback.stop_and_drain().code == StatusCode::io_error);
        // Even a late successful key result cannot start audio after Stop.
        port.key_outcome = Status::success();
        clock.time += 20s;
        CHECK_FALSE(playback.poll_completion().has_value());
        CHECK(port.borrowed.data() == retained_samples.data());
        CHECK(std::ranges::count(port.steps, PlaybackStep::start_audio) == 0);
        CHECK(std::ranges::count(port.steps, PlaybackStep::close_audio) == 0);
        CHECK(std::ranges::count(port.steps, PlaybackStep::unmute) == 0);

        port.unkey_outcome = Status::success();
        REQUIRE(playback.stop_and_drain().is_ok());
        CHECK(port.borrowed.empty());
        CHECK(std::ranges::count(port.steps, PlaybackStep::close_audio) == 1);
        CHECK(std::ranges::count(port.steps, PlaybackStep::unmute) == 1);
        REQUIRE(playback.stop_and_drain().is_ok());
        CHECK(std::ranges::count(port.steps, PlaybackStep::close_audio) == 1);
        CHECK_FALSE(playback.poll_completion().has_value());
        REQUIRE(playback.bind_channel({}).is_ok());
    }
    SECTION("Reply preparation expires without PCM and retains output through checked cancellation")
    {
        REQUIRE(playback.start(token, individual_call(), scanning_words, 1000U).is_ok());
        CHECK(port.key_budget == 920U);
        const auto retained_samples = port.borrowed;
        REQUIRE_FALSE(retained_samples.empty());
        clock.time += 999ms;
        CHECK_FALSE(playback.poll_completion().has_value());
        CHECK(port.key_budget == 920U); // Polling does not restart the deadline or change request identity.
        port.unkey_outcome = {StatusCode::busy, "Radio cancellation is pending"};
        clock.time += 1ms;
        CHECK_FALSE(playback.poll_completion().has_value());
        CHECK(port.borrowed.data() == retained_samples.data());
        CHECK(std::ranges::count(port.steps, PlaybackStep::start_audio) == 0);
        CHECK(std::ranges::count(port.steps, PlaybackStep::close_audio) == 0);
        CHECK(std::ranges::count(port.steps, PlaybackStep::unmute) == 0);
        port.pending_radio = false;
        port.unkey_outcome = Status::success();
        const auto complete = playback.poll_completion();
        REQUIRE(complete.has_value());
        CHECK(complete->token == token);
        CHECK(complete->outcome.code == StatusCode::timeout);
        CHECK(port.borrowed.empty());
        CHECK(std::ranges::count(port.steps, PlaybackStep::start_audio) == 0);
        CHECK(std::ranges::count(port.steps, PlaybackStep::close_audio) == 1);
        CHECK(std::ranges::count(port.steps, PlaybackStep::unmute) == 1);
        CHECK_FALSE(playback.poll_completion().has_value());
    }
}

TEST_CASE("ALE link does not advance after completed audio when playback still retains cleanup", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    const PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    AleLinkController controller{playback};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    REQUIRE(controller.configure("ALPHA").is_ok());
    REQUIRE(controller.set_channel(channel).is_ok());
    REQUIRE(controller.call("NORTH", false, 0U).is_ok());
    const auto before = controller.snapshot();
    REQUIRE(before.pending_transmission.has_value());
    CHECK_FALSE(playback.poll_completion().has_value());
    port.reported = {4U, 4U, false};
    SECTION("Radio and audio retained ownership")
    {
        port.unkey_outcome = failed_device;
        port.close_outcome = failed_device;
    }
    SECTION("Fresh receive capture failed after audio and radio released")
    {
        port.resume_outcome = failed_device;
    }
    const auto completion = playback.poll_completion();
    REQUIRE(completion.has_value());
    CHECK_FALSE(completion->outcome.is_ok());
    const auto failed = controller.on_transmit_complete(completion->token, completion->outcome, 4000U);
    CHECK_FALSE(failed.is_ok());
    const auto retained = controller.snapshot();
    CHECK(retained.state == before.state);
    CHECK(retained.pending_transmission == before.pending_transmission);
    CHECK_FALSE(retained.cleanup.is_ok());
    CHECK_FALSE(controller.can_destroy());
    CHECK(port.borrowed.empty() == port.close_outcome.is_ok());

    port.unkey_outcome = Status::success();
    port.close_outcome = Status::success();
    port.resume_outcome = Status::success();
    REQUIRE(controller.stop().is_ok());
    CHECK(controller.snapshot().state == ::modem::m141::Ale2GLinkState::idle);
    CHECK(controller.can_destroy());
    CHECK(port.borrowed.empty());
}

TEST_CASE("ALE Stop interrupts actual playing before the terminal buffer returns", "[ale-terminal][ale-p09]")
{
    FakePlaybackPort port;
    const PlaybackClock clock;
    ::modem::m141::AleHostTxStorage tx_storage;
    AleLinkPlayback playback{port, clock, tx_storage.view()};
    REQUIRE(playback.configure_device("mock-playback").is_ok());
    REQUIRE(playback.bind_channel(channel).is_ok());
    REQUIRE(playback.start(token, individual_call(), scanning_words).is_ok());
    port.reported = {4U, 2U, false};
    CHECK_FALSE(playback.poll_completion().has_value());
    CHECK(port.steps.back() == PlaybackStep::start_audio);
    REQUIRE(playback.stop_and_drain().is_ok());
    const std::vector cancelled{PlaybackStep::prepare,     PlaybackStep::confirm, PlaybackStep::mute,        PlaybackStep::key,
                                PlaybackStep::start_audio, PlaybackStep::unkey,   PlaybackStep::close_audio, PlaybackStep::unmute};
    CHECK(port.steps == cancelled);
    CHECK(port.borrowed.empty());
    CHECK_FALSE(playback.poll_completion().has_value());
}

} // namespace modem_test
