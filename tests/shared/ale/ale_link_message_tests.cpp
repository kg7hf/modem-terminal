/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST08B: an individual ALE call that carries an AMD text message, through the
// portable link controller. The expected frames come from the core's own
// builders; the controller under test never encodes AMD itself.
#include "shared/ale/link_controller.hpp"

#include "modem/m141/orderwire/ale_orderwire.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace modem_test_amd
{
using namespace ::modem_app;
using namespace ::modem::m141;
using ::modem::common::Status;
using ::modem::common::StatusCode;

constexpr std::size_t scanning_words = 2U;

class MessageTestOutput final : public AleLinkOutput
{
public:
    [[nodiscard]] Status start(AleLinkTransmissionToken ticket, const Ale2GFrame& outgoing, std::size_t scanning, std::optional<std::uint32_t> = {}) noexcept override
    {
        ++starts;
        token = ticket;
        frame = outgoing;
        scanning_count = scanning;
        owned = true;
        return Status::success();
    }

    [[nodiscard]] Status stop_and_drain() noexcept override
    {
        owned = false;
        return Status::success();
    }

    AleLinkTransmissionToken token{};
    Ale2GFrame frame{};
    std::size_t scanning_count{};
    std::size_t starts{};
    bool owned{};
};

[[nodiscard]] constexpr AleLinkChannelState permitted_channel() noexcept
{
    return {1U, 7U, true, true, true, true, true, 14'346'000U};
}

struct MessageRig
{
    MessageTestOutput output{};
    AleLinkController controller{output};

    explicit MessageRig(std::string_view own, AleLinkChannelState channel = permitted_channel())
    {
        REQUIRE(controller.configure(own, {100U, 100U, scanning_words}).is_ok());
        REQUIRE(controller.set_channel(channel).is_ok());
    }

    ~MessageRig() noexcept { static_cast<void>(controller.stop()); }
    MessageRig(const MessageRig&) = delete;
    MessageRig& operator=(const MessageRig&) = delete;
    MessageRig(MessageRig&&) = delete;
    MessageRig& operator=(MessageRig&&) = delete;

    void finish(std::uint32_t now_ms)
    {
        REQUIRE(output.owned);
        output.owned = false;
        REQUIRE(controller.on_transmit_complete(output.token, Status::success(), now_ms).is_ok());
    }
};

[[nodiscard]] Ale2GReceivedFrame assemble(const Ale2GFrame& frame)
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

void deliver(MessageRig& from, MessageRig& to, std::uint32_t now_ms)
{
    const auto frame = assemble(from.output.frame);
    from.finish(now_ms);
    REQUIRE(to.controller.on_frame(frame, 1U, 7U, now_ms).is_ok());
}

[[nodiscard]] bool same_words(const Ale2GFrame& left, const Ale2GFrame& right)
{
    return std::ranges::equal(left.words(), right.words());
}

// The frame the core builds for this message call, independent of the controller.
[[nodiscard]] Ale2GFrame expected_message(std::string_view to, std::string_view from, std::string_view text)
{
    Ale2GFrame frame;
    REQUIRE(ale_build_message(frame, to, from, text, scanning_words, Ale2GWordType::tis).is_ok());
    return frame;
}

TEST_CASE("A message call emits the core's AMD frame exactly", "[ale-terminal][standalone-st08b]")
{
    constexpr std::string_view text = "QSL 14346 KHZ, 73 DE NORTH";
    MessageRig north{"NORTH"};
    REQUIRE(north.controller.call_with_message("SOUTH", text, 1U).is_ok());
    REQUIRE(north.output.starts == 1U);
    CHECK(north.output.scanning_count == scanning_words);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::calling);
    CHECK(same_words(north.output.frame, expected_message("SOUTH", "NORTH", text)));
}

// AMD words fill a partial triplet with spaces. Compare to the dedicated
// AMD encoder so address filler cannot silently become message text.
TEST_CASE("A message call's last partial word is space-padded as AMD requires", "[ale-terminal][standalone-st08b]")
{
    constexpr std::string_view text = "HELLO";
    static_assert(text.size() % ale_characters_per_word != 0U);
    MessageRig north{"NORTH"};
    REQUIRE(north.controller.call_with_message("SOUTH", text, 1U).is_ok());
    std::array<std::uint32_t, 40U> amd{};
    const auto encoded = ale_encode_amd(text, amd);
    REQUIRE(encoded);
    const auto words = north.output.frame.words();
    const auto amd_words = std::span{amd}.first(encoded.value());
    CHECK(std::ranges::search(words, amd_words).begin() != words.end());
}

TEST_CASE("A message call links with an answering peer", "[ale-terminal][standalone-st08b]")
{
    MessageRig north{"NORTH"};
    MessageRig south{"SOUTH"};
    REQUIRE(south.controller.set_answer_enabled(true).is_ok());
    REQUIRE(north.controller.call_with_message("SOUTH", "HELLO", 1U).is_ok());
    deliver(north, south, 50'001U);
    CHECK(south.controller.snapshot().state == Ale2GLinkState::responding);
    deliver(south, north, 50'002U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::acknowledging);
    deliver(north, south, 50'003U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::linked);
    CHECK(south.controller.snapshot().state == Ale2GLinkState::linked);
    CHECK(std::string_view{north.controller.snapshot().peer.data()} == "SOUTH");
    CHECK_FALSE(north.controller.snapshot().peer_report);
}

TEST_CASE("Message text outside 1 to 90 AMD characters is refused before any output", "[ale-terminal][standalone-st08b]")
{
    MessageRig north{"NORTH"};
    const std::string ninety_one(91U, 'A');
    for (const std::string_view text : {std::string_view{}, std::string_view{ninety_one}, std::string_view{"hello"}, std::string_view{"A`B"},
                                        std::string_view{"TAB\tHERE"}, std::string_view{"DEL\x7F"}, std::string_view{"\xC3\xA9T\xC3\xA9"}})
    {
        const auto refused = north.controller.call_with_message("SOUTH", text, 1U);
        CHECK(refused.code == StatusCode::invalid_argument);
    }
    CHECK(north.output.starts == 0U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::idle);

    // The bounds themselves are sent exactly, never cut or converted.
    const std::string ninety(90U, '_');
    REQUIRE(north.controller.call_with_message("SOUTH", ninety, 1U).is_ok());
    CHECK(same_words(north.output.frame, expected_message("SOUTH", "NORTH", ninety)));
    REQUIRE(north.controller.stop().is_ok());
    REQUIRE(north.controller.set_channel(permitted_channel()).is_ok());
    REQUIRE(north.controller.call_with_message("SOUTH", " ", 2U).is_ok());
    CHECK(same_words(north.output.frame, expected_message("SOUTH", "NORTH", " ")));
}

TEST_CASE("A message call to an invalid peer is refused before any output", "[ale-terminal][standalone-st08b]")
{
    MessageRig north{"NORTH"};
    for (const std::string_view peer : {std::string_view{}, std::string_view{"south"}, std::string_view{"NORTH"}, std::string_view{"SOUTHSOUTHSOUTH1"},
                                        std::string_view{"SO UTH"}})
    {
        CHECK(north.controller.call_with_message(peer, "HELLO", 1U).code == StatusCode::invalid_argument);
    }
    CHECK(north.output.starts == 0U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::idle);
}

TEST_CASE("No message call transmits without permission or while an exchange runs", "[ale-terminal][standalone-st08b]")
{
    auto disarmed = permitted_channel();
    disarmed.tx_enabled = false;
    MessageRig north{"NORTH", disarmed};
    CHECK(north.controller.call_with_message("SOUTH", "HELLO", 1U).code == StatusCode::unavailable);
    auto unconfirmed = permitted_channel();
    unconfirmed.confirmed_frequency_hz.reset();
    REQUIRE(north.controller.set_channel(unconfirmed).is_ok());
    CHECK(north.controller.call_with_message("SOUTH", "HELLO", 1U).code == StatusCode::unavailable);
    CHECK(north.output.starts == 0U);
    CHECK(north.controller.snapshot().state == Ale2GLinkState::idle);

    REQUIRE(north.controller.set_channel(permitted_channel()).is_ok());
    REQUIRE(north.controller.call_with_message("SOUTH", "FIRST", 1U).is_ok());
    const auto first = north.output.frame;
    CHECK(north.controller.call_with_message("WEST", "SECOND", 2U).code == StatusCode::busy);
    CHECK(north.controller.call("WEST", false, 2U).code == StatusCode::busy);
    CHECK(north.output.starts == 1U);
    CHECK(same_words(north.output.frame, first));
}

TEST_CASE("A message call never inherits an earlier directed LQA request", "[ale-terminal][standalone-st08b]")
{
    MessageRig north{"NORTH"};
    REQUIRE(north.controller.call("SOUTH", true, 1U).is_ok());
    REQUIRE(north.controller.stop().is_ok());
    REQUIRE(north.controller.set_channel(permitted_channel()).is_ok());

    // The core refuses a message plus an LQA request; this succeeds only
    // because the earlier request was deliberately cleared.
    REQUIRE(north.controller.call_with_message("SOUTH", "NO LQA HERE", 2U).is_ok());
    CHECK(same_words(north.output.frame, expected_message("SOUTH", "NORTH", "NO LQA HERE")));
    REQUIRE(north.controller.stop().is_ok());
    REQUIRE(north.controller.set_channel(permitted_channel()).is_ok());

    // And the plain directed-LQA call still works afterwards.
    REQUIRE(north.controller.call("SOUTH", true, 3U).is_ok());
    Ale2GFrame lqa_call;
    Ale2GLqaReport request{};
    request.report_requested = true;
    REQUIRE(ale_build_individual_call(lqa_call, "SOUTH", "NORTH", scanning_words, Ale2GWordType::tis, ale_build_lqa_word(request)).is_ok());
    CHECK(same_words(north.output.frame, lqa_call));
}

} // namespace modem_test_amd
