/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/link_controller.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

namespace modem_test
{
using namespace ::modem_app;
using namespace ::modem::m141;
using ::modem::common::Status;
using ::modem::common::StatusCode;

class LinkTestOutput final : public AleLinkOutput
{
public:
    [[nodiscard]] Status start(AleLinkTransmissionToken ticket, const Ale2GFrame& outgoing, std::size_t scanning, std::optional<std::uint32_t> budget = {}) noexcept override
    {
        ++starts;
        token = ticket;
        frame = outgoing;
        scanning_words = scanning;
        preparation_budget = budget;
        owned = true; // Deliberately acquire even when start subsequently fails.
        return start_result;
    }

    [[nodiscard]] Status stop_and_drain() noexcept override
    {
        ++stops;
        if (stop_result.is_ok())
        {
            owned = false;
        }
        return stop_result;
    }

    AleLinkTransmissionToken token{};
    Ale2GFrame frame{};
    std::size_t scanning_words{};
    std::optional<std::uint32_t> preparation_budget{};
    std::size_t starts{};
    std::size_t stops{};
    Status start_result{};
    Status stop_result{};
    bool owned{};
};

struct LinkRig
{
    LinkTestOutput output{};
    AleLinkController controller{output};

    explicit LinkRig(std::string_view own = "NORTH")
    {
        REQUIRE(controller.configure(own, {100U, 100U, 2U}).is_ok());
        REQUIRE(controller.set_channel(channel()).is_ok());
    }

    ~LinkRig() noexcept
    {
        output.stop_result = {};
        static_cast<void>(controller.stop());
    }
    LinkRig(const LinkRig&) = delete;
    LinkRig& operator=(const LinkRig&) = delete;
    LinkRig(LinkRig&&) = delete;
    LinkRig& operator=(LinkRig&&) = delete;

    [[nodiscard]] static AleLinkChannelState channel() noexcept { return {1U, 7U, true, true, true, true, true, 14'346'000U}; }

    void finish(std::uint32_t now_ms)
    {
        REQUIRE(output.owned);
        output.owned = false;
        REQUIRE(controller.on_transmit_complete(output.token, Status::success(), now_ms).is_ok());
    }
};

[[nodiscard]] static Ale2GReceivedFrame assemble(const Ale2GFrame& frame)
{
    Ale2GFrameAssembler assembler;
    std::size_t symbol = ale_symbols_per_word;
    for (const auto word : frame.words())
    {
        Ale2GReceivedWord received{};
        received.word = word;
        received.symbol_index = symbol;
        REQUIRE_FALSE(assembler.add(received));
        symbol += ale_symbols_per_word;
    }
    REQUIRE(assembler.flush());
    return assembler.completed();
}

[[nodiscard]] static Ale2GReceivedFrame calling_frame(std::string_view to = "NORTH", std::string_view from = "SOUTH", bool invites = true)
{
    Ale2GFrame frame;
    REQUIRE(ale_build_individual_call(frame, to, from, ale_default_scanning_words, invites ? Ale2GWordType::tis : Ale2GWordType::twas).is_ok());
    return assemble(frame);
}

static void deliver(LinkRig& from, LinkRig& to, std::uint32_t now_ms, const Ale2GLqaReport& local = {})
{
    const auto frame = assemble(from.output.frame);
    from.finish(now_ms);
    REQUIRE(to.controller.on_frame(frame, 1U, 7U, now_ms, local).is_ok());
}

TEST_CASE("ALE controlled paired individual call links only after actual output completion and terminates both peers", "[ale-terminal][ale-p09]")
{
    LinkRig north{"NORTH"};
    LinkRig south{"SOUTH"};
    REQUIRE(south.controller.set_answer_enabled(true).is_ok());
    REQUIRE(north.controller.call("SOUTH", false, 1U).is_ok());
    CHECK(north.output.scanning_words == 2U);
    CHECK_FALSE(north.output.preparation_budget.has_value());
    REQUIRE(north.controller.tick(50'000U).is_ok());
    CHECK(north.controller.snapshot().state == Ale2GLinkState::calling);
    deliver(north, south, 50'001U);
    CHECK(south.controller.snapshot().state == Ale2GLinkState::responding);
    CHECK(south.output.preparation_budget == ale_tune_time_ms);
    deliver(south, north, 50'002U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::acknowledging);
    CHECK(north.output.preparation_budget == ale_tune_time_ms);
    CHECK_FALSE(north.controller.snapshot().state == Ale2GLinkState::linked);
    deliver(north, south, 50'003U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::linked);
    CHECK(south.controller.snapshot().state == Ale2GLinkState::linked);
    CHECK(std::string_view{north.controller.snapshot().peer.data()} == "SOUTH");
    REQUIRE(north.controller.terminate().is_ok());
    CHECK_FALSE(north.output.preparation_budget.has_value());
    CHECK(north.controller.snapshot().state == Ale2GLinkState::linked);
    deliver(north, south, 50'004U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::idle);
    CHECK(south.controller.snapshot().state == Ale2GLinkState::idle);
}

TEST_CASE("ALE linked AMD settles only its own checked transmission", "[ale-terminal][ale-p09]")
{
    LinkRig north{"NORTH"};
    LinkRig south{"SOUTH"};
    const auto link_peers = [&]
    {
        REQUIRE(north.controller.set_channel(LinkRig::channel()).is_ok());
        REQUIRE(south.controller.set_channel(LinkRig::channel()).is_ok());
        REQUIRE(south.controller.set_answer_enabled(true).is_ok());
        REQUIRE(north.controller.call("SOUTH", false, 1U).is_ok());
        deliver(north, south, 2U);
        deliver(south, north, 3U);
        deliver(north, south, 4U);
        REQUIRE(north.controller.snapshot().state == Ale2GLinkState::linked);
        REQUIRE(south.controller.snapshot().state == Ale2GLinkState::linked);
    };

    CHECK(north.controller.send_linked_message("SOUTH", "FIRST").code == StatusCode::unavailable);
    CHECK(north.output.starts == 0U);
    link_peers();
    CHECK(north.controller.send_linked_message("OTHER", "FIRST").code == StatusCode::unavailable);
    CHECK(north.controller.send_linked_message("SOUTH", "lower").code == StatusCode::invalid_argument);
    REQUIRE(north.controller.send_linked_message("SOUTH", "FIRST").is_ok());
    const auto cancelled = north.output.token;
    CHECK(north.output.scanning_words == 0U);
    CHECK(north.controller.snapshot().linked_message == AleLinkedMessageState::pending);
    CHECK(north.controller.send_linked_message("SOUTH", "BUSY").code == StatusCode::busy);
    CHECK(north.controller.terminate().code == StatusCode::busy);

    north.output.stop_result = {StatusCode::busy, "Unkey is still settling"};
    CHECK(north.controller.stop().code == StatusCode::busy);
    CHECK(north.controller.snapshot().linked_message == AleLinkedMessageState::cancelling);
    CHECK(north.controller.on_transmit_complete(cancelled, {}, 5U).code == StatusCode::unavailable);
    CHECK(north.controller.snapshot().pending_transmission == cancelled);
    north.output.stop_result = {};
    REQUIRE(north.controller.stop().is_ok());
    CHECK(north.controller.snapshot().linked_message == AleLinkedMessageState::cancelled);
    REQUIRE(south.controller.stop().is_ok());

    link_peers();
    REQUIRE(north.controller.send_linked_message("SOUTH", "SECOND").is_ok());
    const auto replacement = north.output.token;
    REQUIRE(replacement != cancelled);
    CHECK(north.controller.on_transmit_complete(cancelled, {}, 6U).code == StatusCode::unavailable);
    auto wrong_channel = replacement;
    ++wrong_channel.channel_generation;
    CHECK(north.controller.on_transmit_complete(wrong_channel, {}, 6U).code == StatusCode::unavailable);
    CHECK(north.controller.snapshot().pending_transmission == replacement);
    CHECK(north.controller.snapshot().linked_message == AleLinkedMessageState::pending);
    CHECK(assemble(north.output.frame).has_message);
    deliver(north, south, 7U);
    CHECK(north.controller.snapshot().linked_message == AleLinkedMessageState::transmitted);
    CHECK(north.controller.snapshot().protocol_event.action == Ale2GLinkAction::message_sent);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::linked);
    CHECK(south.controller.snapshot().state == Ale2GLinkState::linked);

    REQUIRE(north.controller.send_linked_message("SOUTH", "THIRD").is_ok());
    CHECK(north.controller.on_transmit_complete(north.output.token, {StatusCode::unavailable, "Output unavailable"}, 8U).code == StatusCode::unavailable);
    CHECK(north.controller.snapshot().linked_message == AleLinkedMessageState::failed);
    CHECK_FALSE(north.output.owned);
}

TEST_CASE("ALE directed LQA retains both measurement directions and sends the requested report in the acknowledgment", "[ale-terminal][ale-p09]")
{
    LinkRig north{"NORTH"};
    LinkRig south{"SOUTH"};
    REQUIRE(south.controller.set_answer_enabled(true).is_ok());
    REQUIRE(north.controller.call("SOUTH", true, 1U).is_ok());
    const Ale2GLqaReport south_receive{true, 4U, 12U, 2U};
    const Ale2GLqaReport north_receive{false, 2U, 10U, ale_lqa_mp_not_measured};
    deliver(north, south, 2U, south_receive);
    REQUIRE(south.controller.snapshot().peer_report.has_value());
    CHECK(south.controller.snapshot().peer_report->ber == ale_lqa_ber_no_measurement);
    CHECK(south.controller.snapshot().peer_report->sinad == ale_lqa_sinad_no_measurement);
    deliver(south, north, 3U, north_receive);
    const auto north_report = north.controller.snapshot();
    REQUIRE(north_report.peer_report.has_value());
    REQUIRE(north_report.local_receive_quality.has_value());
    CHECK(north_report.peer_report->report_requested);
    CHECK(north_report.peer_report->ber == 4U);
    CHECK(north_report.peer_report->sinad == 12U);
    CHECK(north_report.local_receive_quality->ber == 2U);
    CHECK(north_report.local_receive_quality->multipath == ale_lqa_mp_not_measured);
    deliver(north, south, 4U);
    REQUIRE(south.controller.snapshot().peer_report.has_value());
    CHECK(south.controller.snapshot().peer_report->ber == 2U);
    CHECK_FALSE(south.controller.snapshot().peer_report->report_requested);
    CHECK(south.controller.snapshot().state == Ale2GLinkState::linked);
    REQUIRE(north.controller.stop().is_ok());
    auto retuned = LinkRig::channel();
    ++retuned.channel_generation;
    retuned.confirmed_frequency_hz = 7'185'000U;
    REQUIRE(north.controller.set_channel(retuned).is_ok());
    CHECK_FALSE(north.controller.snapshot().peer_report.has_value());
    CHECK_FALSE(north.controller.snapshot().local_receive_quality.has_value());
    CHECK(north.controller.snapshot().peer.front() == '\0');
}

TEST_CASE("ALE transmit policy blocks replay unconfirmed and unpermitted channels before output", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    auto channel = LinkRig::channel();
    SECTION("Replay")
    {
        channel.live = false;
    }
    SECTION("No TX enable")
    {
        channel.tx_enabled = false;
    }
    SECTION("Receive-only channel")
    {
        channel.channel_tx_permitted = false;
    }
    SECTION("Radio unavailable")
    {
        channel.radio_ready = false;
    }
    SECTION("Output unavailable")
    {
        channel.output_ready = false;
    }
    SECTION("No confirmed frequency")
    {
        channel.confirmed_frequency_hz.reset();
    }
    SECTION("Zero confirmed frequency")
    {
        channel.confirmed_frequency_hz = 0U;
    }
    SECTION("No owner")
    {
        channel.session = 0U;
    }
    SECTION("No channel generation")
    {
        channel.channel_generation = 0U;
    }
    REQUIRE(rig.controller.set_channel(channel).is_ok());
    CHECK_FALSE(rig.controller.call("SOUTH", true, 0U).is_ok());
    CHECK_FALSE(rig.controller.set_answer_enabled(true).is_ok());
    static_cast<void>(rig.controller.on_frame(calling_frame(), channel.session, channel.channel_generation, 0U));
    CHECK(rig.output.starts == 0U);
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::idle);
}

TEST_CASE("ALE answer policy and address admission precede protocol reply construction", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    REQUIRE(rig.controller.on_frame(calling_frame(), 1U, 7U, 0U).is_ok());
    CHECK(rig.output.starts == 0U);
    REQUIRE(rig.controller.set_answer_enabled(true).is_ok());
    auto frame = calling_frame();
    SECTION("Foreign addressee")
    {
        frame = calling_frame("OTHER");
    }
    SECTION("No invitation")
    {
        frame = calling_frame("NORTH", "SOUTH", false);
    }
    SECTION("Group unsupported")
    {
        frame.group_call = true;
    }
    SECTION("AQC unsupported")
    {
        frame.aqc = true;
    }
    SECTION("Missing conclusion")
    {
        frame.concluded = false;
    }
    SECTION("Incomplete origin")
    {
        frame.elements.at(frame.element_count - 1U).chain_broken = true;
    }
    SECTION("Missing destination")
    {
        Ale2GFrame sounding;
        REQUIRE(sounding.add_address(Ale2GWordType::tis, "SOUTH").is_ok());
        frame = assemble(sounding);
    }
    SECTION("Answer disabled before next call")
    {
        REQUIRE(rig.controller.set_answer_enabled(false).is_ok());
    }
    REQUIRE(rig.controller.on_frame(frame, 1U, 7U, 0U).is_ok());
    CHECK(rig.output.starts == 0U);
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::idle);
}

TEST_CASE("ALE stale source channel and transmit tickets cannot revive a stopped exchange", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    REQUIRE(rig.controller.set_answer_enabled(true).is_ok());
    CHECK_FALSE(rig.controller.on_frame(calling_frame(), 2U, 7U, 0U).is_ok());
    CHECK_FALSE(rig.controller.on_frame(calling_frame(), 1U, 8U, 0U).is_ok());
    CHECK(rig.output.starts == 0U);
    REQUIRE(rig.controller.call("SOUTH", true, 0U).is_ok());
    const auto old_ticket = rig.output.token;
    REQUIRE(rig.controller.stop().is_ok());
    CHECK_FALSE(rig.output.owned);
    CHECK_FALSE(rig.controller.snapshot().answer_enabled);
    REQUIRE(rig.controller.set_channel(LinkRig::channel()).is_ok());
    REQUIRE(rig.controller.call("SOUTH", false, 0U).is_ok());
    CHECK(rig.output.token.sequence > old_ticket.sequence);
    CHECK_FALSE(rig.controller.on_transmit_complete(old_ticket, Status::success(), 1U).is_ok());
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::calling);
    rig.finish(2U);
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::awaiting_response);
}

TEST_CASE("ALE partial-start playback and cleanup failures remain faults and retain ownership until drained", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    constexpr Status playback_error{StatusCode::io_error, "mock playback failure"};
    constexpr Status unkey_error{StatusCode::io_error, "mock unkey failure"};
    SECTION("Partial start")
    {
        rig.output.start_result = playback_error;
        rig.output.stop_result = unkey_error;
        CHECK_FALSE(rig.controller.call("SOUTH", false, 0U).is_ok());
    }
    SECTION("Completion fault")
    {
        REQUIRE(rig.controller.call("SOUTH", false, 0U).is_ok());
        rig.output.stop_result = unkey_error;
        CHECK_FALSE(rig.controller.on_transmit_complete(rig.output.token, playback_error, 1U).is_ok());
    }
    SECTION("Stop fault")
    {
        REQUIRE(rig.controller.call("SOUTH", false, 0U).is_ok());
        rig.output.stop_result = unkey_error;
        CHECK_FALSE(rig.controller.stop().is_ok());
    }
    CHECK_FALSE(rig.controller.can_destroy());
    CHECK(rig.output.owned);
    CHECK_FALSE(rig.controller.snapshot().cleanup.is_ok());
    CHECK_FALSE(rig.controller.snapshot().outcome.is_ok());
    CHECK_FALSE(rig.controller.on_transmit_complete(rig.output.token, Status::success(), 2U).is_ok());
    CHECK_FALSE(rig.controller.can_destroy());
    rig.output.stop_result = {StatusCode::busy, "mock cleanup still draining"};
    CHECK(rig.controller.stop().code == StatusCode::busy);
    CHECK_FALSE(rig.controller.can_destroy());
    CHECK(rig.output.owned);
    rig.output.stop_result = {};
    REQUIRE(rig.controller.stop().is_ok());
    CHECK(rig.controller.can_destroy());
    CHECK_FALSE(rig.output.owned);
    CHECK_FALSE(rig.controller.snapshot().outcome.is_ok());
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::idle);
}

TEST_CASE("ALE permission loss drains the old output before accepting a replacement channel", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    REQUIRE(rig.controller.call("SOUTH", false, 0U).is_ok());
    auto next = LinkRig::channel();
    ++next.channel_generation;
    next.confirmed_frequency_hz = 7'185'000U;
    rig.output.stop_result = {StatusCode::io_error, "still keyed"};
    CHECK_FALSE(rig.controller.set_channel(next).is_ok());
    CHECK(rig.controller.snapshot().channel.channel_generation == 7U);
    CHECK_FALSE(rig.controller.can_destroy());
    rig.output.stop_result = {};
    REQUIRE(rig.controller.set_channel(next).is_ok());
    CHECK_FALSE(rig.output.owned);
    CHECK(rig.controller.snapshot().channel.channel_generation == 8U);
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::idle);
}

TEST_CASE("ALE protocol timeout starts after drain and works across tick wrap", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    constexpr auto near_wrap = std::numeric_limits<std::uint32_t>::max() - 49U;
    REQUIRE(rig.controller.call("SOUTH", false, near_wrap).is_ok());
    REQUIRE(rig.controller.tick(500U).is_ok());
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::calling);
    rig.finish(near_wrap);
    REQUIRE(rig.controller.tick(49U).is_ok());
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::awaiting_response);
    CHECK(rig.controller.tick(50U).code == StatusCode::timeout);
    CHECK(rig.controller.snapshot().protocol_event.abort_reason == Ale2GLinkAbort::response_timeout);
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::idle);
    CHECK(rig.output.starts == 1U);
    REQUIRE(rig.controller.tick(100U).is_ok());
    CHECK(rig.controller.snapshot().protocol_event.abort_reason == Ale2GLinkAbort::response_timeout);
    CHECK(rig.controller.snapshot().outcome.code == StatusCode::timeout);
}

TEST_CASE("ALE foreign LQA cannot overwrite a directed exchange and malformed requests never transmit", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    CHECK_FALSE(rig.controller.call("north", false, 0U).is_ok());
    CHECK_FALSE(rig.controller.call("NORTH", false, 0U).is_ok());
    CHECK_FALSE(rig.controller.call("@@?", false, 0U).is_ok());
    CHECK_FALSE(rig.controller.call("SOUTH", true, 0U, {false, 32U, 0U, 0U}).is_ok());
    CHECK(rig.output.starts == 0U);
    REQUIRE(rig.controller.call("SOUTH", true, 0U).is_ok());
    rig.finish(1U);
    Ale2GFrame foreign;
    REQUIRE(ale_build_reply(foreign, "NORTH", "OTHER", Ale2GWordType::tis, ale_build_lqa_word({true, 1U, 2U, 3U})).is_ok());
    REQUIRE(rig.controller.on_frame(assemble(foreign), 1U, 7U, 2U).is_ok());
    CHECK_FALSE(rig.controller.snapshot().peer_report.has_value());
    CHECK(rig.output.starts == 1U);
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::awaiting_response);
}

TEST_CASE("ALE disabling answer prevents retransmission for a repeated call without rejecting its final acknowledgment", "[ale-terminal][ale-p09]")
{
    LinkRig rig;
    REQUIRE(rig.controller.set_answer_enabled(true).is_ok());
    const auto call = calling_frame();
    REQUIRE(rig.controller.on_frame(call, 1U, 7U, 1U).is_ok());
    CHECK(rig.output.preparation_budget == ale_tune_time_ms);
    rig.finish(2U);
    REQUIRE(rig.controller.on_frame(call, 1U, 7U, 3U).is_ok());
    REQUIRE(rig.output.starts == 2U);
    CHECK(rig.output.preparation_budget == ale_tune_time_ms);
    rig.finish(4U);
    REQUIRE(rig.controller.set_answer_enabled(false).is_ok());
    REQUIRE(rig.controller.on_frame(call, 1U, 7U, 5U).is_ok());
    CHECK(rig.output.starts == 2U);
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::awaiting_ack);
    Ale2GFrame acknowledgment;
    auto conclusion = Ale2GWordType::twas;
    SECTION("TWAS acknowledgment") {}
    SECTION("ION2G TIS acknowledgment")
    {
        conclusion = Ale2GWordType::tis;
    }
    REQUIRE(ale_build_reply(acknowledgment, "NORTH", "SOUTH", conclusion).is_ok());
    REQUIRE(rig.controller.on_frame(assemble(acknowledgment), 1U, 7U, 6U).is_ok());
    CHECK(rig.controller.snapshot().state == Ale2GLinkState::linked);
    CHECK(rig.output.starts == 2U);
}

TEST_CASE("ALE cancelled or failed termination cannot retire the next call", "[ale-terminal][ale-p09]")
{
    LinkRig north{"NORTH"};
    LinkRig south{"SOUTH"};
    REQUIRE(south.controller.set_answer_enabled(true).is_ok());
    REQUIRE(north.controller.call("SOUTH", false, 1U).is_ok());
    deliver(north, south, 2U);
    deliver(south, north, 3U);
    deliver(north, south, 4U);
    SECTION("Stop during termination")
    {
        REQUIRE(north.controller.terminate().is_ok());
        REQUIRE(north.controller.stop().is_ok());
    }
    SECTION("Failed termination start")
    {
        north.output.start_result = {StatusCode::io_error, "cannot start termination"};
        CHECK_FALSE(north.controller.terminate().is_ok());
        north.output.start_result = {};
    }
    REQUIRE(north.controller.set_channel(LinkRig::channel()).is_ok());
    REQUIRE(north.controller.call("OTHER", false, 5U).is_ok());
    north.finish(6U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::awaiting_response);
}

TEST_CASE("ALE Stop drains each handshake transmission and ignores its delayed completion", "[ale-terminal][ale-p09]")
{
    for (const auto stage : {Ale2GLinkState::calling, Ale2GLinkState::responding, Ale2GLinkState::acknowledging})
    {
        CAPTURE(stage);
        LinkRig north{"NORTH"};
        LinkRig south{"SOUTH"};
        REQUIRE(south.controller.set_answer_enabled(true).is_ok());
        REQUIRE(north.controller.call("SOUTH", true, 1U).is_ok());
        if (stage != Ale2GLinkState::calling)
        {
            deliver(north, south, 2U);
        }
        if (stage == Ale2GLinkState::acknowledging)
        {
            deliver(south, north, 3U);
        }
        auto& active = stage == Ale2GLinkState::responding ? south : north;
        const auto ticket = active.output.token;
        REQUIRE(active.controller.snapshot().state == stage);
        REQUIRE(active.controller.stop().is_ok());
        CHECK(active.controller.can_destroy());
        CHECK_FALSE(active.output.owned);
        CHECK(active.output.stops == 1U);
        CHECK_FALSE(active.controller.on_transmit_complete(ticket, Status::success(), 4U).is_ok());
        CHECK(active.controller.snapshot().state == Ale2GLinkState::idle);
        REQUIRE(active.controller.tick(1'000U).is_ok());
        CHECK(active.controller.snapshot().state == Ale2GLinkState::idle);
    }
}

} // namespace modem_test
