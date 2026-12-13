/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/receive_decoder.hpp"

#include "modem/m141/modulation/tone_synth.hpp"
#include "modem/m141/orderwire/ale_lqa.hpp"
#include "modem/m141/orderwire/ale_orderwire.hpp"
#include "modem/m141/words/ale_frame.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <random>
#include <span>
#include <string_view>
#include <vector>

namespace modem_test
{
using namespace ::modem_app;
using namespace ::modem::m141;

class FrameCapture final : public AleObservationSink
{
public:
    struct Entry
    {
        AleObservationKind kind{};
        AleSamplePosition position{};
        AleAddressText origin{};
        AleAddressText destination{};
        AleReceivedFrameDetails detail{};
    };

    [[nodiscard]] Status publish(AleReceiveEpoch, const AleObservationView& observation) noexcept override
    {
        if (count == frames.size())
        {
            return {StatusCode::internal_error, "Test capture overflow"};
        }

        auto& frame = frames.at(count++);
        frame.kind = observation.kind;
        frame.position = observation.position;
        std::ranges::copy(observation.origin_address, frame.origin.begin());
        std::ranges::copy(observation.destination_address, frame.destination.begin());
        if (observation.frame != nullptr)
        {
            frame.detail = *observation.frame;
        }

        return Status::success();
    }

    std::array<Entry, 4U> frames{};
    std::size_t count{};
};

class WordFeeder
{
public:
    explicit WordFeeder(AleReceiveFramer& framer) noexcept : mFramer{framer} {}

    void word(std::uint32_t word, std::uint8_t vote_disagreements = 0U,
              std::optional<Ale2GToneSnr> tone_snr = {}) noexcept
    {
        Ale2GReceivedWord accepted{};
        accepted.word = word;
        accepted.symbol_index = mNextSymbol;
        accepted.vote_disagreements = vote_disagreements;
        accepted.tone_snr = tone_snr;
        mFramer.accept_word(accepted, {1U, mNextSymbol * ale_samples_per_symbol});
        mNextSymbol += ale_symbols_per_word;
    }

    // A word the receiver did not accept: its word period passes with nothing delivered.
    void lost_word() noexcept { mNextSymbol += ale_symbols_per_word; }

private:
    AleReceiveFramer& mFramer;
    std::size_t mNextSymbol{ale_symbols_per_word};
};

TEST_CASE("ALE word observations preserve full addresses and typed AMD and LQA", "[ale-terminal][ale-p01]")
{
    FrameCapture capture;
    AleReceiveFramer framer;
    framer.bind({1U, 1U}, capture);
    WordFeeder feed{framer};
    feed.word(ale_pack_word(Ale2GWordType::to, 'F', 'O', 'R'), 2U);
    feed.word(ale_pack_word(Ale2GWordType::data, 'E', 'I', 'G'), 2U);
    feed.word(ale_pack_word(Ale2GWordType::rep, 'N', '@', '@'), 2U);
    std::array<std::uint32_t, 2U> amd{};
    const auto encoded = ale_encode_amd("AB@CD@", amd);
    REQUIRE(encoded.has_value());
    REQUIRE(encoded.value() == amd.size());
    for (const auto word : amd)
    {
        feed.word(word, 2U);
    }

    const auto report_word = ale_build_lqa_word({.report_requested = true, .ber = 7U});
    feed.word(report_word, 2U);
    const auto unsupported = ale_pack_word(Ale2GWordType::cmd, 'v', 'c', 'q');
    feed.word(unsupported, 2U);
    feed.word(ale_pack_word(Ale2GWordType::tis, 'N', 'O', 'R'), 2U);
    feed.word(ale_pack_word(Ale2GWordType::data, 'T', 'H', '@'), 2U);
    framer.flush();

    REQUIRE(framer.status().is_ok());
    REQUIRE(capture.count == 1U);
    const auto& frame = capture.frames.front();
    CHECK(frame.kind == AleObservationKind::call);
    CHECK(std::string_view{frame.origin.data()} == "NORTH");
    CHECK(std::string_view{frame.destination.data()} == "FOREIGN");
    CHECK(frame.detail.conclusion == AleConclusion::tis);
    CHECK(frame.detail.invites_response);
    CHECK(frame.detail.origin_complete);
    CHECK(frame.detail.destination_complete);
    REQUIRE(frame.detail.local_quality.has_value());
    CHECK(frame.detail.local_quality->mean_vote_disagreements == 2U);
    CHECK(frame.detail.local_quality->word_count == 9U);
    REQUIRE(frame.detail.command_count == 3U);
    const auto& message = frame.detail.commands.at(0U);
    CHECK(message.kind == AleCommandKind::amd);
    CHECK(message.valid);
    CHECK(std::string_view{message.text.data()} == "AB@CD@");
    const auto& report = frame.detail.commands.at(1U);
    CHECK(report.kind == AleCommandKind::lqa);
    CHECK(report.valid);
    CHECK(report.raw_word == report_word);
    REQUIRE(report.peer_lqa.has_value());
    CHECK(report.peer_lqa->report_requested);
    CHECK(report.peer_lqa->ber_code == 7U);
    CHECK_FALSE(report.peer_lqa->sinad_db.has_value());
    CHECK_FALSE(report.peer_lqa->multipath_ms.has_value());
    const auto& unknown = frame.detail.commands.at(2U);
    CHECK(unknown.kind == AleCommandKind::unknown);
    CHECK_FALSE(unknown.valid);
    CHECK(unknown.raw_word == unsupported);
}

TEST_CASE("ALE frame estimates SNR from symbol-weighted linear powers", "[ale-terminal][ale-p01]")
{
    FrameCapture capture;
    AleReceiveFramer framer;
    framer.bind({1U, 1U}, capture);
    WordFeeder feed{framer};
    const auto lead = ale_pack_word(Ale2GWordType::twas, 'K', 'G', '7');
    const auto tail = ale_pack_word(Ale2GWordType::data, 'H', 'F', '@');
    feed.word(lead, 2U, Ale2GToneSnr{.signal_plus_noise_power = 3.0, .noise_power = 1.0, .signal_symbols = 10U, .baseline_symbols = 64U});
    feed.word(tail, 4U, Ale2GToneSnr{.signal_plus_noise_power = 1.05, .noise_power = 1.0, .signal_symbols = 40U, .baseline_symbols = 32U});
    framer.flush();

    REQUIRE(capture.count == 1U);
    const auto& heard = capture.frames[0].detail;
    REQUIRE(heard.estimated_snr);
    // (10 * (3 - 1) + 40 * (1.05 - 1)) / (10 * 1 + 40 * 1).
    CHECK(heard.estimated_snr->db == Catch::Approx(10.0 * std::log10(22.0 / 50.0)));
    CHECK(heard.estimated_snr->db < 0.0);
    CHECK(heard.estimated_snr->signal_symbols == 50U);
    CHECK(heard.estimated_snr->minimum_baseline_symbols == 32U);
    REQUIRE(heard.local_quality);
    CHECK(heard.local_quality->mean_vote_disagreements == 3U);

    // A gain change retires measurement evidence even if the assembler keeps
    // a partly received address and completes that address after the change.
    feed.word(lead, 4U, Ale2GToneSnr{.signal_plus_noise_power = 3.0, .noise_power = 1.0, .signal_symbols = 10U, .baseline_symbols = 64U});
    framer.invalidate_snr_baseline();
    feed.word(tail, 6U);
    framer.flush();
    REQUIRE(capture.count == 2U);
    CHECK(capture.frames[1].kind == AleObservationKind::sounding);
    CHECK(std::string_view{capture.frames[1].origin.data()} == "KG7HF");
    CHECK_FALSE(capture.frames[1].detail.estimated_snr.has_value());
    REQUIRE(capture.frames[1].detail.local_quality);
    CHECK(capture.frames[1].detail.local_quality->mean_vote_disagreements == 5U);
}

TEST_CASE("ALE sounding and incomplete chain remain distinct across a capture gap", "[ale-terminal][ale-p01]")
{
    FrameCapture capture;
    AleReceiveFramer framer;
    framer.bind({1U, 1U}, capture);
    WordFeeder feed{framer};
    feed.word(ale_pack_word(Ale2GWordType::twas, 'K', 'G', '7'));
    feed.word(ale_pack_word(Ale2GWordType::data, 'H', 'F', '@'));
    framer.flush();
    feed.word(ale_pack_word(Ale2GWordType::to, 'A', 'B', 'C'));
    // The DATA word between TO and REP is lost, so REP arrives one word period late.
    // A REP directly after TO, with no word period missing, is not a broken chain: it
    // leads the next member of a group call (A.5.5.4.3.2).
    feed.lost_word();
    feed.word(ale_pack_word(Ale2GWordType::rep, 'D', 'E', 'F'));
    feed.word(ale_pack_word(Ale2GWordType::tis, 'K', 'G', '7'));
    constexpr AleSamplePosition next{2U, 0U};
    framer.discontinuity(next);

    REQUIRE(framer.status().is_ok());
    REQUIRE(capture.count == 3U);
    const auto& sounding = capture.frames.at(0U);
    CHECK(sounding.kind == AleObservationKind::sounding);
    CHECK(sounding.detail.conclusion == AleConclusion::twas);
    CHECK(std::string_view{sounding.origin.data()} == "KG7HF");
    CHECK_FALSE(sounding.detail.invites_response);
    const auto& partial = capture.frames.at(1U);
    CHECK(partial.kind == AleObservationKind::partial_frame);
    CHECK(partial.detail.chain_broken);
    CHECK_FALSE(partial.detail.destination_complete);
    CHECK(std::string_view{partial.destination.data()} == "ABC");
    const auto& gap = capture.frames.at(2U);
    CHECK(gap.kind == AleObservationKind::discontinuity);
    CHECK(gap.position.segment == next.segment);
}

TEST_CASE("ALE decoder reports capture segment boundaries before accepting new samples", "[ale-terminal][ale-p01]")
{
    FrameCapture capture;
    AleReceiveDecoder decoder;
    constexpr std::array<float, 137U> initial{};
    CHECK(decoder.process_audio(initial).code == StatusCode::unavailable);
    REQUIRE(decoder.open({3U, 2U}, capture).is_ok());
    REQUIRE(decoder.process_audio(initial).is_ok());
    CHECK(decoder.notify_gap({1U, 136U}).code == StatusCode::invalid_argument);
    REQUIRE(decoder.notify_gap({1U, 500U}).is_ok());
    REQUIRE(decoder.process_audio(initial).is_ok());
    REQUIRE(decoder.notify_gap({2U, 0U}).is_ok());
    REQUIRE(decoder.process_audio(initial).is_ok());
    REQUIRE(decoder.finish().is_ok());
    REQUIRE(capture.count == 2U);
    CHECK(capture.frames.at(0U).kind == AleObservationKind::discontinuity);
    CHECK(capture.frames.at(0U).position.sample_index == 500U);
    CHECK(capture.frames.at(1U).kind == AleObservationKind::discontinuity);
    CHECK(capture.frames.at(1U).position.segment == 2U);
}

// ============================================================================
// Short-turnaround receive (the 530 ms unlink after a linked AMD). The peer's
// captured failure: a station transmitted its linked AMD (TIS), then its
// unlink termination (TWAS) only 530 ms later. The receiver's word tracker
// needs three empty word slots (1176 ms) to drop a stale lock, so the
// termination's leading words were consumed at the stale phase and the frame
// never reached the protocol sink - the peer stayed linked. The framer's
// silence flush of intact addressed AMD ending in TIS releases the receive
// alignment, so the termination is acquired from its own start. The 1690 ms
// spacing is the paced control that always worked and must keep working.
// ============================================================================

class ProtocolCapture final : public AleProtocolFrameSink
{
public:
    // The peer's own posture: a recovered reply that lost only its leading
    // repeat is validated by the link layer, not dropped here.
    [[nodiscard]] bool accept_recovered_leading_repeat() const noexcept override { return true; }

    void on_protocol_frame(const Ale2GReceivedFrame& frame, AleReceiveEpoch, AleSamplePosition, std::uint64_t, std::optional<AleLocalQuality>) noexcept override
    {
        if (count < frames.size())
        {
            frames.at(count) = frame;
        }
        ++count;
    }

    std::array<Ale2GReceivedFrame, 8U> frames{};
    std::size_t count{};
};

// A tolerant sink for whole-session replays: observations beyond the small
// FrameCapture window are counted, never an error.
class ObservationCounter final : public AleObservationSink
{
public:
    [[nodiscard]] Status publish(AleReceiveEpoch, const AleObservationView&) noexcept override
    {
        ++count;
        return Status::success();
    }
    std::size_t count{};
};

[[nodiscard]] static std::vector<float> rendered_burst(const Ale2GFrame& frame)
{
    std::vector<std::uint8_t> symbols(frame.symbol_count(), 0U);
    const auto encoded = ale_encode_frame(frame, symbols);
    REQUIRE(encoded.has_value());
    std::vector<float> audio(encoded.value() * ale_samples_per_symbol, 0.0F);
    REQUIRE(ale_render_symbols(std::span{symbols}.first(encoded.value()), ale_default_amplitude, audio).has_value());
    return audio;
}

// Live-sized blocks, as the native capture path delivers them.
static void feed_decoder(AleReceiveDecoder& decoder, std::span<const float> samples)
{
    while (!samples.empty())
    {
        const auto take = std::min<std::size_t>(samples.size(), 480U);
        REQUIRE(decoder.process_audio(samples.first(take)).is_ok());
        samples = samples.subspan(take);
    }
}

struct ExchangeDeliveries
{
    std::size_t messages{};     // TIS frames carrying the AMD, addressed BRAVO
    std::size_t terminations{}; // TWAS frames addressed BRAVO from NORTH
    std::size_t others{};
};

[[nodiscard]] static ExchangeDeliveries count_deliveries(const ProtocolCapture& protocol)
{
    ExchangeDeliveries counted{};
    for (std::size_t index = 0U; index < std::min(protocol.count, protocol.frames.size()); ++index)
    {
        const auto& frame = protocol.frames.at(index);
        const auto* origin = frame.origin();
        const auto* destination = frame.destination();
        const bool addressed = origin != nullptr && origin->view() == "NORTH" && destination != nullptr && destination->view() == "BRAVO";
        if (addressed && origin->type == Ale2GWordType::tis && frame.has_message)
        {
            ++counted.messages;
        }
        else if (addressed && origin->type == Ale2GWordType::twas)
        {
            ++counted.terminations;
        }
        else
        {
            ++counted.others;
        }
    }
    return counted;
}

[[nodiscard]] static ExchangeDeliveries exchange_with_turnaround(std::size_t quiet_ms)
{
    FrameCapture capture;
    ProtocolCapture protocol;
    AleReceiveDecoder decoder;
    REQUIRE(decoder.open({1U, 1U}, capture, 1U, &protocol).is_ok());

    Ale2GFrame message{};
    REQUIRE(ale_build_reply_message(message, "BRAVO", "NORTH", "LINKED HELLO", Ale2GWordType::tis).is_ok());
    Ale2GFrame termination{};
    REQUIRE(ale_build_reply(termination, "BRAVO", "NORTH", Ale2GWordType::twas).is_ok());

    feed_decoder(decoder, rendered_burst(message));
    const std::vector<float> gap(quiet_ms * (AleReceiveDecoder::sample_rate_hz / 1000U), 0.0F);
    feed_decoder(decoder, gap);
    feed_decoder(decoder, rendered_burst(termination));
    const std::vector<float> drain(2U * AleReceiveDecoder::sample_rate_hz, 0.0F);
    feed_decoder(decoder, drain);
    REQUIRE(decoder.finish().is_ok());
    return count_deliveries(protocol);
}

TEST_CASE("A short-turnaround termination after a linked AMD reaches the protocol sink", "[ale-terminal][ale-p01]")
{
    // The measured real spacing that failed, then the paced control.
    for (const std::size_t quiet_ms : {std::size_t{530U}, std::size_t{1690U}})
    {
        const auto delivered = exchange_with_turnaround(quiet_ms);
        INFO("quiet_ms=" << quiet_ms);
        CHECK(delivered.messages == 1U);
        CHECK(delivered.terminations == 1U);
        CHECK(delivered.others == 0U);
    }
}

TEST_CASE("A conclusion-chain fade never costs a deliverable protocol frame", "[ale-terminal][ale-p01]")
{
    // The conclusion lead arrives before a fade swallows the rest of the
    // long origin chain. This ordinary reply keeps the tracker alignment.
    // The provider still delivers the short origin it heard once.
    FrameCapture capture;
    ProtocolCapture protocol;
    AleReceiveDecoder decoder;
    REQUIRE(decoder.open({1U, 1U}, capture, 1U, &protocol).is_ok());

    Ale2GFrame reply{};
    REQUIRE(ale_build_reply(reply, "BRAVO", "NORTHSTATION1", Ale2GWordType::twas).is_ok());
    auto audio = rendered_burst(reply);
    // Fade: silence from two words after the conclusion section's start to
    // the end of the burst. The origin chain "NORTHSTATION1" is five words;
    // its first two survive, the rest are swallowed on the air.
    constexpr std::size_t word_samples = ale_symbols_per_word * ale_samples_per_symbol;
    const std::size_t origin_words = 5U;
    const std::size_t fade_start = audio.size() - ((origin_words - 2U) * word_samples);
    std::fill(audio.begin() + static_cast<std::ptrdiff_t>(fade_start), audio.end(), 0.0F);

    feed_decoder(decoder, audio);
    const std::vector<float> drain(2U * AleReceiveDecoder::sample_rate_hz, 0.0F);
    feed_decoder(decoder, drain);
    REQUIRE(decoder.finish().is_ok());

    // Exactly one protocol delivery: the early-flushed frame with the short
    // origin it honestly received. Never a second deliverable frame, and
    // never zero - the fade must not cost the frame that already arrived.
    REQUIRE(protocol.count == 1U);
    const auto* origin = protocol.frames.front().origin();
    REQUIRE(origin != nullptr);
    CHECK(origin->type == Ale2GWordType::twas);
    CHECK(std::string_view{"NORTHSTATION1"}.starts_with(origin->view()));
}

TEST_CASE("A faded continuation inside a repeated sounding keeps the later clean repetition", "[ale-terminal][ale-p01]")
{
    // The receiver keeps tracker alignment for a sounding. A one-word
    // fade can flush an earlier repetition while a later whole chain is
    // still coming. Preserve the first confirmed identity; the final isolated
    // 12-character chain has no fill or following lead to confirm its end.
    FrameCapture capture;
    ProtocolCapture protocol;
    AleReceiveDecoder decoder;
    REQUIRE(decoder.open({1U, 1U}, capture, 1U, &protocol).is_ok());

    Ale2GFrame sounding{};
    REQUIRE(ale_build_sounding(sounding, Ale2GWordType::twas, "KG7HFSTATION", 3U).is_ok());
    auto audio = rendered_burst(sounding);
    constexpr std::size_t word_samples = ale_symbols_per_word * ale_samples_per_symbol;
    REQUIRE(audio.size() == 12U * word_samples); // three four-word chain repetitions
    // One missed conclusion continuation: the second repetition's first DATA
    // word fades on the air; the third repetition is CLEAN.
    std::fill(audio.begin() + static_cast<std::ptrdiff_t>(5U * word_samples), audio.begin() + static_cast<std::ptrdiff_t>(6U * word_samples), 0.0F);

    feed_decoder(decoder, audio);
    const std::vector<float> drain(2U * AleReceiveDecoder::sample_rate_hz, 0.0F);
    feed_decoder(decoder, drain);
    REQUIRE(decoder.finish().is_ok());

    std::size_t complete_identities = 0U;
    for (std::size_t index = 0U; index < std::min(capture.count, capture.frames.size()); ++index)
    {
        const auto& entry = capture.frames.at(index);
        if (entry.detail.conclusion == AleConclusion::twas && entry.detail.origin_complete && std::string_view{entry.origin.data()} == "KG7HFSTATION")
        {
            ++complete_identities;
        }
    }
    CHECK(complete_identities == 1U);
    REQUIRE(capture.count == 2U);
    CHECK(capture.frames[0].kind == AleObservationKind::sounding);
    CHECK(capture.frames[0].detail.origin_complete);
    CHECK(capture.frames[1].kind == AleObservationKind::partial_frame);
    CHECK(std::string_view{capture.frames[1].origin.data()} == "KG7HFSTATION");
    CHECK_FALSE(capture.frames[1].detail.origin_complete);
    CHECK(protocol.count == 1U);
}

TEST_CASE("A sounding with its final continuation faded stays partial in the terminal", "[ale-terminal][ale-p01]")
{
    for (const auto type : {Ale2GWordType::tis, Ale2GWordType::twas})
    {
        CAPTURE(static_cast<unsigned>(type));
        FrameCapture capture;
        ProtocolCapture protocol;
        AleReceiveDecoder decoder;
        REQUIRE(decoder.open({1U, 1U}, capture, 1U, &protocol).is_ok());
        Ale2GFrame sounding{};
        REQUIRE(ale_build_sounding(sounding, type, "N4TCW", 1U).is_ok());
        auto audio = rendered_burst(sounding);
        constexpr std::size_t word_samples = ale_symbols_per_word * ale_samples_per_symbol;
        REQUIRE(audio.size() == 2U * word_samples);
        std::fill(audio.begin() + static_cast<std::ptrdiff_t>(word_samples), audio.end(), 0.0F);
        feed_decoder(decoder, audio);
        const std::vector<float> drain(2U * AleReceiveDecoder::sample_rate_hz, 0.0F);
        feed_decoder(decoder, drain);
        REQUIRE(decoder.finish().is_ok());
        REQUIRE(capture.count == 1U);
        CHECK(capture.frames[0].kind == AleObservationKind::partial_frame);
        CHECK(std::string_view{capture.frames[0].origin.data()} == "N4T");
        CHECK_FALSE(capture.frames[0].detail.origin_complete);
        CHECK(protocol.count == 0U);
    }
}

// Per-channel noise baseline: deterministic white noise at a channel's own
// level, and a repeated sounding entered after its start, the way a scan
// lands on a sounding already in progress.
[[nodiscard]] static std::vector<float> channel_noise(std::size_t samples, float rms, std::uint32_t seed)
{
    std::mt19937 generator{seed};
    std::normal_distribution<float> normal{0.0F, rms};
    std::vector<float> audio(samples);
    for (auto& sample : audio)
    {
        sample = normal(generator);
    }
    return audio;
}

[[nodiscard]] static std::vector<float> sounding_in_progress(float amplitude_scale, float noise_rms, std::uint32_t seed)
{
    Ale2GFrame sounding{};
    REQUIRE(ale_build_sounding(sounding, Ale2GWordType::twas, "KG7HFSTATION", 3U).is_ok());
    auto burst = rendered_burst(sounding);
    constexpr std::size_t word_samples = ale_symbols_per_word * ale_samples_per_symbol;
    // The scan lands one word into the transmission: no quiet of its own before the words.
    burst.erase(burst.begin(), burst.begin() + static_cast<std::ptrdiff_t>(word_samples));
    auto audio = channel_noise(burst.size() + 2U * AleReceiveDecoder::sample_rate_hz, noise_rms, seed);
    for (std::size_t index = 0U; index < burst.size(); ++index)
    {
        audio[index] += burst[index] * amplitude_scale;
    }
    return audio;
}

[[nodiscard]] static std::optional<AleEstimatedSnr> sounding_snr(const FrameCapture& capture)
{
    for (std::size_t index = 0U; index < std::min(capture.count, capture.frames.size()); ++index)
    {
        const auto& entry = capture.frames.at(index);
        if (entry.detail.conclusion == AleConclusion::twas && entry.detail.estimated_snr)
        {
            return entry.detail.estimated_snr;
        }
    }
    return std::nullopt;
}

TEST_CASE("A sounding entered mid-burst is measured against its own channel's earlier quiet", "[ale-terminal][ale-baseline-cache]")
{
    constexpr float quiet_a = 0.02F;
    constexpr float quiet_b = 0.08F; // a noisier channel B: 12 dB more noise
    const auto quiet = static_cast<std::size_t>(3U * AleReceiveDecoder::sample_rate_hz);
    for (const float amplitude : {1.0F, 0.2F}) // a strong burst and a weak one that never dominates
    {
        INFO("burst amplitude scale " << amplitude);
        // Learn A, visit B, return to A while A's sounding is in progress.
        FrameCapture capture;
        AleReceiveDecoder decoder;
        REQUIRE(decoder.open({1U, 1U}, capture).is_ok());
        feed_decoder(decoder, channel_noise(quiet, quiet_a, 1U));
        Ale2GToneSnrBaselineSeed seed_a{};
        REQUIRE(decoder.export_snr_baseline(seed_a));
        REQUIRE(decoder.notify_gap({2U, quiet}).is_ok());
        feed_decoder(decoder, channel_noise(quiet, quiet_b, 2U));
        Ale2GToneSnrBaselineSeed seed_b{};
        REQUIRE(decoder.export_snr_baseline(seed_b));
        CHECK(seed_b.mean_block_power > 8.0 * seed_a.mean_block_power); // each channel its own quiet
        REQUIRE(decoder.notify_gap({3U, 2U * quiet}).is_ok());
        REQUIRE(decoder.import_snr_baseline(seed_a));
        Ale2GToneSnrBaselineSeed nothing_new{};
        CHECK_FALSE(decoder.export_snr_baseline(nothing_new)); // a seed is never re-exported as this visit's quiet
        feed_decoder(decoder, sounding_in_progress(amplitude, quiet_a, 3U));
        REQUIRE(decoder.finish().is_ok());
        const auto seeded = sounding_snr(capture);

        // Before: the same landing with nothing cached carries no SN at all.
        FrameCapture bare_capture;
        AleReceiveDecoder bare;
        REQUIRE(bare.open({1U, 1U}, bare_capture).is_ok());
        feed_decoder(bare, sounding_in_progress(amplitude, quiet_a, 3U));
        REQUIRE(bare.finish().is_ok());
        CHECK_FALSE(sounding_snr(bare_capture).has_value());

        // Reference: the same burst after this visit's own quiet.
        FrameCapture live_capture;
        AleReceiveDecoder live;
        REQUIRE(live.open({1U, 1U}, live_capture).is_ok());
        feed_decoder(live, channel_noise(quiet, quiet_a, 1U));
        feed_decoder(live, sounding_in_progress(amplitude, quiet_a, 3U));
        REQUIRE(live.finish().is_ok());
        const auto reference = sounding_snr(live_capture);

        REQUIRE(seeded.has_value());
        CHECK(seeded->minimum_baseline_symbols >= 32U); // the seed's quiet evidence
        if (reference)
        {
            CHECK(std::abs(seeded->db - reference->db) < 1.5);
        }
    }
}

TEST_CASE("A baseline from another channel's noise would misstate SN: the cache keeps them apart", "[ale-terminal][ale-baseline-cache]")
{
    // The reason for exact keying: B's quiet imported on A reads A's burst
    // about 12 dB low.
    const auto quiet = static_cast<std::size_t>(3U * AleReceiveDecoder::sample_rate_hz);
    FrameCapture capture_a;
    FrameCapture capture_wrong;
    AleReceiveDecoder learn;
    REQUIRE(learn.open({1U, 1U}, capture_a).is_ok());
    feed_decoder(learn, channel_noise(quiet, 0.02F, 1U));
    Ale2GToneSnrBaselineSeed seed_a{};
    REQUIRE(learn.export_snr_baseline(seed_a));
    REQUIRE(learn.notify_gap({2U, quiet}).is_ok());
    feed_decoder(learn, channel_noise(quiet, 0.08F, 2U));
    Ale2GToneSnrBaselineSeed seed_b{};
    REQUIRE(learn.export_snr_baseline(seed_b));

    AleReceiveDecoder right;
    REQUIRE(right.open({1U, 1U}, capture_a).is_ok());
    REQUIRE(right.import_snr_baseline(seed_a));
    feed_decoder(right, sounding_in_progress(1.0F, 0.02F, 3U));
    REQUIRE(right.finish().is_ok());
    AleReceiveDecoder wrong;
    REQUIRE(wrong.open({1U, 1U}, capture_wrong).is_ok());
    REQUIRE(wrong.import_snr_baseline(seed_b));
    feed_decoder(wrong, sounding_in_progress(1.0F, 0.02F, 3U));
    REQUIRE(wrong.finish().is_ok());
    const auto measured = sounding_snr(capture_a);
    const auto mixed = sounding_snr(capture_wrong);
    REQUIRE(measured.has_value());
    REQUIRE(mixed.has_value());
    CHECK(measured->db - mixed->db > 8.0);
}

TEST_CASE("The retained 530 ms linked-AMD capture replays whole", "[.short-turnaround-replay][ale-terminal]")
{
    // The unchanged failing waveform (the station's transmitted audio as the
    // software peer decoded it - the fake provider's *.out.pcm - raw 16-bit
    // little-endian mono 48 kHz): call with AMD, acknowledgment, linked AMD,
    // then the unlink 530 ms later. Hidden behind the environment path like
    // the independent ION2G case.
    const auto* path = std::getenv("TERMINAL_ALE_SHORT_TURNAROUND_PCM");
    REQUIRE(path != nullptr);
    std::ifstream raw{path, std::ios::binary};
    REQUIRE(raw.is_open());

    ObservationCounter capture;
    ProtocolCapture protocol;
    AleReceiveDecoder decoder;
    REQUIRE(decoder.open({1U, 1U}, capture, 1U, &protocol).is_ok());

    std::array<char, 480U * 2U> bytes{};
    std::array<float, 480U> samples{};
    while (raw)
    {
        raw.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        const auto count = static_cast<std::size_t>(raw.gcount());
        REQUIRE(count % 2U == 0U);
        const auto sample_count = count / 2U;
        for (std::size_t sample = 0U; sample < sample_count; ++sample)
        {
            const auto low = std::bit_cast<unsigned char>(bytes.at(sample * 2U));
            const auto high = std::bit_cast<unsigned char>(bytes.at(sample * 2U + 1U));
            const auto packed = static_cast<std::uint16_t>(low + high * 256U);
            samples.at(sample) = static_cast<float>(std::bit_cast<std::int16_t>(packed)) / 32768.0F;
        }
        REQUIRE(decoder.process_audio(std::span{samples}.first(sample_count)).is_ok());
    }
    REQUIRE(decoder.finish().is_ok());

    // BOTH TWAS frames from NORTH to BRAVO must arrive as deliverable
    // protocol frames: the acknowledgment (after a long response window) and
    // the unlink termination transmitted only 530 ms after the linked AMD.
    // The second is the failure under test; the first is the in-capture
    // control that always worked.
    std::size_t twas_frames = 0U;
    for (std::size_t index = 0U; index < std::min(protocol.count, protocol.frames.size()); ++index)
    {
        const auto& frame = protocol.frames.at(index);
        const auto* origin = frame.origin();
        const auto* destination = frame.destination();
        if (origin != nullptr && origin->type == Ale2GWordType::twas && origin->view() == "NORTH" && destination != nullptr && destination->view() == "BRAVO")
        {
            ++twas_frames;
        }
    }
    CHECK(twas_frames == 2U);
}

class TestClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {}; }
};

class SampleInput final : public AleReceiveInput
{
public:
    [[nodiscard]] Status decoder_status() const noexcept override { return Status::success(); }
    [[nodiscard]] Status start(const AleReceiveProfile&, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept override { return decoder.open(epoch, sink); }
    [[nodiscard]] Status stop_and_drain() noexcept override { return decoder.finish(); }

    AleReceiveDecoder decoder{};
};

[[nodiscard]] static AleReceiveObservation recorded_call(const char* path, std::size_t chunk_size)
{
    static constexpr std::size_t pcm_bytes_per_sample = 2U;
    static constexpr std::uint32_t pcm_byte_radix = 256U;
    static constexpr float pcm_full_scale = 32768.0F;
    std::ifstream raw{path, std::ios::binary};
    REQUIRE(raw.is_open());
    SampleInput input;
    const TestClock clock;
    AleReceiveService service{input, clock};
    REQUIRE(service.apply_profile({"ABC", AleSourceKind::replay, "ION2G vector", "lab", 28'312'500U}).has_value());
    const auto started = service.start(1U);
    REQUIRE(started.has_value());
    CHECK(service.snapshot().capabilities.decoder.is_ok());

    std::array<char, AleReceiveDecoder::maximum_input_samples * pcm_bytes_per_sample> bytes{};
    std::array<float, AleReceiveDecoder::maximum_input_samples> samples{};
    std::size_t sample_total = 0U;
    while (raw)
    {
        raw.read(bytes.data(), static_cast<std::streamsize>(chunk_size * pcm_bytes_per_sample));
        const auto count = static_cast<std::size_t>(raw.gcount());
        REQUIRE(count % pcm_bytes_per_sample == 0U);
        const auto sample_count = count / pcm_bytes_per_sample;
        for (std::size_t sample = 0U; sample < sample_count; ++sample)
        {
            const auto offset = sample * pcm_bytes_per_sample;
            const auto low = std::bit_cast<unsigned char>(bytes.at(offset));
            const auto high = std::bit_cast<unsigned char>(bytes.at(offset + 1U));
            const auto packed = static_cast<std::uint16_t>(low + high * pcm_byte_radix);
            samples.at(sample) = static_cast<float>(std::bit_cast<std::int16_t>(packed)) / pcm_full_scale;
        }

        REQUIRE(input.decoder.process_audio(std::span{samples}.first(sample_count)).is_ok());
        sample_total += sample_count;
    }

    CHECK(sample_total == 912'000U);
    CHECK(raw.eof());
    REQUIRE(service.stop({started.value().session, 2U}).has_value());
    CHECK(service.can_destroy());
    CHECK(service.snapshot().dropped_observations == 0U);
    const auto event = service.poll_observation();
    REQUIRE(event.has_value());
    CHECK(service.poll_observation().error().code == StatusCode::unavailable);
    return event.value();
}

TEST_CASE("ALE decodes the independent ION2G recording with invariant observation positions", "[.independent][ale-terminal][ale-p01]")
{
    const auto* path = std::getenv("MODEM_ALE_ION2G_VECTOR");
    REQUIRE(path != nullptr);
    const auto large = recorded_call(path, AleReceiveDecoder::maximum_input_samples);
    const auto small = recorded_call(path, 137U);
    CHECK(large.kind == AleObservationKind::call);
    CHECK(large.origin == AleObservationOrigin::decoded);
    CHECK(std::string_view{large.origin_address.data()} == "KG7HF");
    CHECK(std::string_view{large.destination_address.data()} == "ABC");
    CHECK_FALSE(large.confirmed_frequency_hz.has_value());
    REQUIRE(large.frame.has_value());
    REQUIRE(small.frame.has_value());
    CHECK(large.frame->conclusion == AleConclusion::tis);
    REQUIRE(large.frame->command_count == 2U);
    CHECK(large.frame->commands.at(0U).raw_word == 0xDDB1F1U);
    CHECK(large.frame->commands.at(0U).kind == AleCommandKind::unknown);
    const auto& lqa = large.frame->commands.at(1U);
    CHECK(lqa.raw_word == 0xD87FFFU);
    CHECK(lqa.kind == AleCommandKind::lqa);
    REQUIRE(lqa.peer_lqa.has_value());
    CHECK(lqa.peer_lqa->report_requested);
    CHECK_FALSE(lqa.peer_lqa->ber_code.has_value());
    CHECK_FALSE(lqa.peer_lqa->sinad_db.has_value());
    CHECK(small.kind == large.kind);
    CHECK(small.position.sample_index == large.position.sample_index);
    CHECK(small.frame->first_sample == large.frame->first_sample);
    CHECK(small.frame->raw_words == large.frame->raw_words);
    CHECK(small.origin_address == large.origin_address);
    CHECK(small.destination_address == large.destination_address);
}

} // namespace modem_test
