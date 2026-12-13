/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem/m141/modulation/ale_tx_render_host.hpp"
#include "shared/ale/receive_decoder.hpp"

#include "modem/m141/modulation/tone_synth.hpp"
#include "modem/m141/orderwire/ale_lqa.hpp"
#include "modem/m141/profiles/ale_2g_profile.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace modem_test
{
using namespace ::modem::m141;

TEST_CASE("ALE extended scanning calls keep the original wire suffix and decode after late join", "[ale-terminal][ale-p09]")
{
    using namespace ::modem_app;
    struct Capture final : AleObservationSink
    {
        Status publish(AleReceiveEpoch, const AleObservationView& observation) noexcept override
        {
            if (observation.kind == AleObservationKind::call && observation.frame != nullptr)
            {
                ++calls;
                exact_addresses = observation.origin_address == "KG7HF" && observation.destination_address == "KM4CZU";
                detail = *observation.frame;
            }
            return Status::success();
        }

        unsigned calls{};
        bool exact_addresses{};
        AleReceivedFrameDetails detail{};
    };

    constexpr std::size_t original_prefix = 12U;
    constexpr std::size_t samples_per_word = ale_samples_per_symbol * ale_symbols_per_word;
    constexpr std::string_view message = "HI PAUL@ 73";
    bool with_message{};
    SECTION("30 second directed LQA call") {}
    SECTION("35 second AMD call") { with_message = true; }
    Ale2GFrame frame{};
    if (with_message)
    {
        REQUIRE(ale_build_message(frame, "KM4CZU", "KG7HF", message, original_prefix, Ale2GWordType::tis).is_ok());
    }
    else
    {
        const auto lqa = ale_build_lqa_word({.report_requested = true});
        REQUIRE(ale_build_individual_call(frame, "KM4CZU", "KG7HF", original_prefix, Ale2GWordType::tis, lqa).is_ok());
    }
    CHECK_FALSE(::modem::m141::render_ale_scanning_call(frame, 0U, 30U));
    CHECK_FALSE(::modem::m141::render_ale_scanning_call(frame, frame.words().size(), 30U));
    CHECK_FALSE(::modem::m141::render_ale_scanning_call(frame, original_prefix + 2U, 30U));
    CHECK_FALSE(::modem::m141::render_ale_scanning_call(frame, original_prefix, 61U));

    const auto original = ::modem::m141::render_ale_playback(frame);
    const auto extended = ::modem::m141::render_ale_scanning_call(frame, original_prefix, with_message ? 35U : 30U);
    REQUIRE(original);
    REQUIRE(extended);
    const std::size_t prefix_words = with_message ? 90U : 77U;
    const auto samples = std::span{extended.value()};
    const auto added = (prefix_words - original_prefix) * samples_per_word;
    REQUIRE(samples.size() == added + original.value().size());
    CHECK(samples.size() == (with_message ? 100U : 84U) * samples_per_word);
    CHECK(std::ranges::equal(samples.subspan(added), original.value()));
    const auto first = std::span{original.value()}.first(samples_per_word);
    for (std::size_t offset = 0U; offset < added; offset += samples_per_word)
    {
        CHECK(std::ranges::equal(samples.subspan(offset, samples_per_word), first));
    }

    // The receiver lands after the old call would have finished. Give it just
    // the last eleven actual preamble words plus the original addressed tail.
    auto heard = samples.subspan((prefix_words - 11U) * samples_per_word);
    Capture capture;
    const auto decoder = std::make_unique<AleReceiveDecoder>();
    REQUIRE(decoder->open({1U, 1U}, capture).is_ok());
    while (!heard.empty())
    {
        const auto count = std::min(heard.size(), AleReceiveDecoder::maximum_input_samples);
        REQUIRE(decoder->process_audio(heard.first(count)).is_ok());
        heard = heard.subspan(count);
    }
    REQUIRE(decoder->finish().is_ok());
    REQUIRE(capture.calls == 1U);
    CHECK(capture.exact_addresses);
    CHECK(capture.detail.invites_response);
    REQUIRE(capture.detail.command_count == 1U);
    const auto& command = capture.detail.commands.front();
    CHECK(command.valid);
    if (with_message)
    {
        CHECK(command.kind == AleCommandKind::amd);
        CHECK(std::string_view{command.text.data()} == "HI PAUL@ 73 ");
        Ale2GFrame maximum{};
        REQUIRE(ale_build_message(maximum, "ABCDEFGHIJKLMNO", "PQRSTUVWXYZ0123", std::string(90U, 'A'),
                                  original_prefix, Ale2GWordType::tis).is_ok());
        const auto max_audio = ::modem::m141::render_ale_scanning_call(maximum, original_prefix, 60U);
        REQUIRE(max_audio);
        CHECK(max_audio.value().size() == (154U + 45U) * samples_per_word);
    }
    else
    {
        CHECK(command.kind == AleCommandKind::lqa);
        REQUIRE(command.peer_lqa);
        CHECK(command.peer_lqa->report_requested);
    }
}

} // namespace modem_test
