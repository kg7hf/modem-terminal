/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST08B: the AMD "call with message" modem capability proof. One real link
// origination carries operator text through the shared renderer into the REAL
// decoder, and the exact text comes back attributed to the real origin - the
// same Ale2GReceivedFrame the v5 protocol path transports. No manufactured
// frames, no DSP doubles; the word-level sections pin the validity rules the
// air cannot exercise deterministically.
#include "modem/m141/modulation/ale_tx_render_host.hpp"
#include "shared/ale/receive_decoder.hpp"

#include "modem/m141/link/link_station.hpp"
#include "modem/m141/orderwire/ale_orderwire.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using namespace modem_app;
using namespace ::modem::m141;

class ProofObservations final : public AleObservationSink
{
public:
    struct Seen
    {
        AleObservationKind kind{};
        std::string origin{};
        std::string destination{};
        AleReceivedFrameDetails details{};
    };

    [[nodiscard]] Status publish(AleReceiveEpoch, const AleObservationView& observation) noexcept override
    {
        Seen seen{};
        seen.kind = observation.kind;
        seen.origin.assign(observation.origin_address.begin(), observation.origin_address.end());
        seen.destination.assign(observation.destination_address.begin(), observation.destination_address.end());
        if (observation.frame != nullptr)
        {
            seen.details = *observation.frame;
        }
        all.push_back(seen);
        return Status::success();
    }

    std::vector<Seen> all{};
};

class ProofProtocol final : public AleProtocolFrameSink
{
public:
    void on_protocol_frame(const Ale2GReceivedFrame& frame, AleReceiveEpoch, AleSamplePosition, std::uint64_t, std::optional<AleLocalQuality>) noexcept override { frames.push_back(frame); }

    std::vector<Ale2GReceivedFrame> frames{};
};

// What the receiving host or peer does with a transported frame: find the
// orderwire element and read its text; attribution is the frame's own origin.
[[nodiscard]] std::optional<std::string_view> frame_amd_text(const Ale2GReceivedFrame& frame) noexcept
{
    for (const auto& element : frame.view())
    {
        if (element.type == Ale2GWordType::cmd && ale_is_amd_character(ale_word_character(element.lead_word, 0U)))
        {
            return element.view();
        }
    }
    return std::nullopt;
}

[[nodiscard]] const AleReceivedCommand* first_amd(const AleReceivedFrameDetails& details) noexcept
{
    for (std::size_t index = 0U; index < details.command_count; ++index)
    {
        if (details.commands.at(index).kind == AleCommandKind::amd)
        {
            return &details.commands.at(index);
        }
    }
    return nullptr;
}

// AMD encodes complete triplets, padding a partial final word with spaces.
// The received wire payload has no separate typed-length field.
[[nodiscard]] std::string wire_text(std::string_view text)
{
    std::string padded{text};
    while (padded.size() % 3U != 0U)
    {
        padded.push_back(' ');
    }
    return padded;
}

// Require exact wire bytes on both the display and station protocol paths.
TEST_CASE("a real call carries AMD text through render and decode with exact attribution", "[standalone-terminal][standalone-st08b]")
{
    constexpr std::string_view message = "HELLO PAUL 73";

    Ale2GLinkStation north{};
    REQUIRE(north.configure("NORTH").is_ok());
    const auto begun = north.begin_call("BRAVO", 1U, message);
    REQUIRE(begun.has_value());
    REQUIRE(begun.value().action == Ale2GLinkAction::transmit);

    const auto rendered = ::modem::m141::render_ale_playback(north.outgoing());
    REQUIRE(rendered.has_value());

    ProofObservations shown{};
    ProofProtocol protocol{};
    AleReceiveDecoder decoder{};
    REQUIRE(decoder.open({1U, 1U}, shown, 1U, &protocol).is_ok());

    std::size_t position = 0U;
    const auto& audio = rendered.value();
    while (position < audio.size())
    {
        const auto chunk = std::min<std::size_t>(AleReceiveDecoder::maximum_input_samples, audio.size() - position);
        REQUIRE(decoder.process_audio(std::span{audio}.subspan(position, chunk)).is_ok());
        position += chunk;
    }
    const std::vector<float> quiet(48000U);
    REQUIRE(decoder.process_audio(std::span{quiet}.first(4096U)).is_ok());
    for (std::size_t fed = 4096U; fed < quiet.size(); fed += 4096U)
    {
        REQUIRE(decoder.process_audio(std::span{quiet}.subspan(fed, std::min<std::size_t>(4096U, quiet.size() - fed))).is_ok());
    }
    REQUIRE(decoder.finish().is_ok());

    // The display observation: one complete call, exact text, marked valid.
    REQUIRE(shown.all.size() == 1U);
    const auto& call = shown.all.front();
    CHECK(call.kind == AleObservationKind::call);
    CHECK(std::string_view{call.origin.data()} == "NORTH");
    CHECK(std::string_view{call.destination.data()} == "BRAVO");
    CHECK(call.details.invites_response);
    const auto* amd = first_amd(call.details);
    REQUIRE(amd != nullptr);
    CHECK(amd->valid);
    CHECK(std::string_view{amd->text.data()} == wire_text(message));

    // The protocol transport: the SAME frame a station host receives carries
    // the text and the real source, with no extra decode machinery.
    REQUIRE(protocol.frames.size() == 1U);
    const auto& transported = protocol.frames.front();
    REQUIRE(transported.origin() != nullptr);
    CHECK(transported.origin()->view() == "NORTH");
    REQUIRE(transported.destination() != nullptr);
    CHECK(transported.destination()->view() == "BRAVO");
    const auto text = frame_amd_text(transported);
    REQUIRE(text.has_value());
    CHECK(*text == wire_text(message));
}

// THE LAYERING FACT the frozen contract rests on, pinned deliberately: the
// core origination seam is VERBATIM-PERMISSIVE ("a caller may send any
// controller-specific orderwire", ale_frame.hpp) - so the 1..90 and
// 0x20..0x5F gate MUST live in the shared call_with_message service, and
// ale_amd_text_valid is the exact validator it calls. Validation failure
// occurs before output or protocol-state mutation, per the contract.
TEST_CASE("the AMD validator gates what the permissive core seam will not", "[standalone-terminal][standalone-st08b]")
{
    SECTION("the validator enforces the frozen bounds")
    {
        CHECK(ale_amd_text_valid(std::string(ale_amd_max_characters, 'M')));
        CHECK_FALSE(ale_amd_text_valid(std::string(ale_amd_max_characters + 1U, 'M')));
        CHECK_FALSE(ale_amd_text_valid("BAD\tTAB"));  // below 0x20
        CHECK_FALSE(ale_amd_text_valid("lowercase")); // above 0x5F
        CHECK(ale_amd_text_valid(" !09@AZ_"));        // the subset's edges
    }

    SECTION("the core seam alone accepts what the service must refuse")
    {
        Ale2GLinkStation north{};
        REQUIRE(north.configure("NORTH").is_ok());
        const auto begun = north.begin_call("BRAVO", 1U, std::string_view{"lowercase"});
        CHECK(begun.has_value()); // permissive BY DESIGN: the gate is above
    }

    SECTION("the 90-character maximum originates")
    {
        Ale2GLinkStation north{};
        REQUIRE(north.configure("NORTH").is_ok());
        const auto begun = north.begin_call("BRAVO", 1U, std::string(ale_amd_max_characters, 'M'));
        REQUIRE(begun.has_value());
        CHECK(begun.value().action == Ale2GLinkAction::transmit);
        CHECK(north.outgoing().word_count() != 0U);
    }
}

TEST_CASE("orderwire truncation is caught by chain shape, never by a length field", "[standalone-terminal][standalone-st08b]")
{
    const auto run = [](auto&& mutate_words)
    {
        ProofObservations shown{};
        AleReceiveFramer framer{};
        framer.bind({1U, 1U}, shown);

        std::array<std::uint32_t, 4U> encoded{};
        const auto words = ale_encode_amd("HELLO WORLD", encoded);
        REQUIRE(words.has_value());
        REQUIRE(words.value() == 4U);
        std::vector<std::uint32_t> sequence{ale_pack_word(Ale2GWordType::to, 'B', 'R', 'A'), ale_pack_word(Ale2GWordType::data, 'V', 'O', '@')};
        mutate_words(encoded, words.value(), sequence);
        sequence.push_back(ale_pack_word(Ale2GWordType::tis, 'N', 'O', 'R'));
        sequence.push_back(ale_pack_word(Ale2GWordType::data, 'T', 'H', '@'));

        std::size_t symbol = ale_symbols_per_word;
        for (const auto word : sequence)
        {
            Ale2GReceivedWord accepted{};
            accepted.word = word;
            accepted.symbol_index = symbol;
            framer.accept_word(accepted, {1U, symbol * ale_samples_per_symbol});
            symbol += ale_symbols_per_word;
        }
        framer.flush();

        REQUIRE(framer.status().is_ok());
        REQUIRE(shown.all.size() == 1U);
        const auto* amd = first_amd(shown.all.front().details);
        REQUIRE(amd != nullptr);
        return std::string{std::string_view{amd->text.data()}} + (amd->valid ? "|valid" : "|invalid");
    };

    SECTION("a loss that makes DATA follow DATA breaks the chain and drops validity")
    {
        // Table A-VIII: DATA cannot follow itself. Losing the REP between two
        // DATA words is the one word-granularity loss the chain shape itself
        // betrays; the assembler marks the element broken and validity drops.
        const auto result = run(
            [](const auto& encoded, std::size_t count, auto& sequence)
            {
                for (std::size_t index = 0U; index < count; ++index)
                {
                    if (index != 2U) // the REP between the two DATA words never arrives
                    {
                        sequence.push_back(encoded.at(index));
                    }
                }
            });
        CHECK(result.ends_with("|invalid"));
    }

    SECTION("a lost FINAL continuation is a shorter message, by protocol design")
    {
        // AMD carries no length field: a chain cut at a word boundary is a
        // legal shorter chain, so the receiver CANNOT flag it. The frozen
        // contract's honesty rule rests on this - a handshake is not a read
        // receipt, and text integrity beyond chain shape is the operator's
        // judgment. Pinned so nobody later mistakes it for a decoder hole.
        const auto result = run(
            [](const auto& encoded, std::size_t count, auto& sequence)
            {
                for (std::size_t index = 0U; index + 1U < count; ++index)
                {
                    sequence.push_back(encoded.at(index));
                }
            });
        CHECK(result == "HELLO WOR|valid");
    }
}

} // namespace
