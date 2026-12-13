/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST03B: drive the actual loaded ALE replay provider through the coordinated
// C++ module contract only (same toolchain and shared runtime as the host).
// ST08A adds the live station path: fenced channel context, the full protocol
// FIFO and scan activity, stimulated with core-rendered frames - no second
// decoder and no fabricated signals.
#include "terminal/module.hpp"

#include "modem/m141/modulation/ale_tx_render_host.hpp"
#include "shared/ale/protocol_observation.hpp"
#include "shared/ale/receive_decoder.hpp"

#include "modem/m141/modulation/tone_synth.hpp"
#include "modem/m141/words/ale_frame.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace
{

namespace mt = modem_app::terminal;

constexpr mt::SessionStamp test_stamp{7001U, 3U};
constexpr std::size_t block_frames = 480U;
constexpr std::uint64_t expected_call_sample = 899712U;
constexpr std::uint64_t expected_eof_frame = 912000U;

#if defined(_WIN32)
using LibraryHandle = HMODULE;
LibraryHandle open_library(const std::filesystem::path& path) noexcept
{
    return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}
mt::ModuleFactory find_factory(LibraryHandle handle) noexcept
{
    return std::bit_cast<mt::ModuleFactory>(GetProcAddress(handle, mt::module_factory_symbol));
}
#else
using LibraryHandle = void*;
LibraryHandle open_library(const std::filesystem::path& path) noexcept
{
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}
mt::ModuleFactory find_factory(LibraryHandle handle) noexcept
{
    return std::bit_cast<mt::ModuleFactory>(dlsym(handle, mt::module_factory_symbol));
}
#endif

[[nodiscard]] std::filesystem::path module_path()
{
    const auto* configured = std::getenv("TERMINAL_ST03_ALE_MODULE");
    REQUIRE(configured != nullptr);
    return std::filesystem::path{configured};
}

// The retained independent input is required: absent input fails, never skips.
[[nodiscard]] std::filesystem::path required_wav()
{
    const auto* configured = std::getenv("TERMINAL_ST03_ION2G_WAV");
    REQUIRE(configured != nullptr);
    REQUIRE(*configured != '\0');
    const std::filesystem::path path{configured};
    REQUIRE(std::filesystem::exists(path));
    return path;
}

struct Provider
{
    mt::ModuleFactory factory{};
    mt::Module* module{};
    mt::AleReceive* replay{};

    Provider()
    {
        auto* library = open_library(module_path());
        REQUIRE(library != nullptr);
        factory = find_factory(library);
        REQUIRE(factory != nullptr);
    }

    void create()
    {
        module = factory({test_stamp});
        REQUIRE(module != nullptr);
        const auto views = module->roles();
        CHECK(views.audio == nullptr);
        replay = views.ale_receive;
        REQUIRE(replay != nullptr);
    }

    void close()
    {
        REQUIRE(module->request_stop() == mt::ModuleStatus::ok);
        REQUIRE(module->drain() == mt::ModuleStatus::ok);
        REQUIRE(module->Release() == mt::ModuleStatus::ok);
        module = nullptr;
        replay = nullptr;
    }
};

[[nodiscard]] mt::AleRxProfile valid_profile() noexcept
{
    return {"ABC", "ion2g-call-48000-mono.wav", "CH1", 7102000U, mt::AudioSourceKind::file, {test_stamp, 1U, 1U}};
}

// Strict canonical reader for the retained independent input: PCM16 mono 48 kHz.
[[nodiscard]] std::vector<std::int16_t> read_wav(const std::filesystem::path& path)
{
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    const auto read_bytes = [&file](void* target, std::size_t bytes) {
        file.read(static_cast<char*>(target), static_cast<std::streamsize>(bytes));
        REQUIRE(file.gcount() == static_cast<std::streamsize>(bytes));
    };
    std::array<char, 4U> tag{};
    std::uint32_t riff_bytes{};
    read_bytes(tag.data(), tag.size());
    REQUIRE(std::string_view{tag.data(), 4U} == "RIFF");
    read_bytes(&riff_bytes, sizeof(riff_bytes));
    read_bytes(tag.data(), tag.size());
    REQUIRE(std::string_view{tag.data(), 4U} == "WAVE");
    bool format_seen = false;
    std::vector<std::int16_t> samples{};
    while (file.peek() != std::ifstream::traits_type::eof())
    {
        std::uint32_t chunk_bytes{};
        read_bytes(tag.data(), tag.size());
        read_bytes(&chunk_bytes, sizeof(chunk_bytes));
        const std::string_view chunk{tag.data(), 4U};
        if (chunk == "fmt ")
        {
            REQUIRE(chunk_bytes >= 16U);
            std::array<std::uint8_t, 16U> format{};
            read_bytes(format.data(), format.size());
            const auto word = [&format](std::size_t offset) { return static_cast<std::uint32_t>(format.at(offset)) | (static_cast<std::uint32_t>(format.at(offset + 1U)) << 8U); };
            REQUIRE(word(0U) == 1U);                           // PCM
            REQUIRE(word(2U) == 1U);                           // mono
            REQUIRE((word(4U) | (word(6U) << 16U)) == mt::file_audio_rate_hz);
            REQUIRE(word(14U) == 16U);                         // bits per sample
            file.seekg(static_cast<std::streamoff>(chunk_bytes - 16U), std::ios::cur);
            format_seen = true;
        }
        else if (chunk == "data")
        {
            REQUIRE(format_seen);
            REQUIRE(chunk_bytes % 2U == 0U);
            samples.resize(chunk_bytes / 2U);
            read_bytes(samples.data(), chunk_bytes);
        }
        else
        {
            file.seekg(static_cast<std::streamoff>(chunk_bytes + (chunk_bytes % 2U)), std::ios::cur);
        }
    }
    REQUIRE_FALSE(samples.empty());
    return samples;
}

void drain_observations(Provider& provider, std::vector<mt::AleRxObservation>& collected)
{
    while (true)
    {
        auto polled = provider.replay->poll();
        REQUIRE(polled.has_value());
        if (!polled->has_value())
        {
            return;
        }
        collected.push_back(**polled);
    }
}

mt::ModuleStatus submit(Provider& provider, std::uint64_t first_frame, std::span<const std::int16_t> pcm)
{
    const auto source = valid_profile().source;
    return provider.replay->submit({source, mt::replay_pcm16_format, first_frame, static_cast<std::uint32_t>(pcm.size())}, std::as_bytes(pcm));
}

void feed(Provider& provider, const std::vector<std::int16_t>& samples, std::vector<mt::AleRxObservation>& collected)
{
    std::size_t position = 0U;
    while (position < samples.size())
    {
        const auto frames = std::min(block_frames, samples.size() - position);
        const auto consumed = submit(provider, position, std::span{samples.data() + position, frames});
        if (consumed == mt::ModuleStatus::busy)
        {
            drain_observations(provider, collected);
            continue;
        }
        REQUIRE(consumed == mt::ModuleStatus::ok);
        position += frames;
    }
}

[[nodiscard]] std::string_view text_of(const std::array<char, 16U>& address) noexcept
{
    return std::string_view{address.data()};
}

TEST_CASE("factory is inert and validates the session stamp", "[standalone-terminal][standalone-st03]")
{
    Provider provider{};
    CHECK(provider.factory({mt::SessionStamp{0U, 3U}}) == nullptr);
    CHECK(provider.factory({mt::SessionStamp{7001U, 0U}}) == nullptr);

    provider.create();
    // A never-started root still requires checked RequestStop -> Drain -> Release.
    CHECK(provider.module->drain() == mt::ModuleStatus::invalid);
    CHECK(provider.module->Release() == mt::ModuleStatus::busy);
    CHECK(submit(provider, 0U, std::array<std::int16_t, 1U>{}) == mt::ModuleStatus::invalid);
    REQUIRE(provider.module->request_stop() == mt::ModuleStatus::ok);
    REQUIRE(provider.module->request_stop() == mt::ModuleStatus::ok);
    REQUIRE(provider.module->drain() == mt::ModuleStatus::ok);
    const auto diagnostic = provider.module->diagnostic();
    CHECK_FALSE(diagnostic.discarded_observations.has_value());
    const auto polled = provider.replay->poll();
    REQUIRE_FALSE(polled.has_value());
    CHECK(polled.error() == mt::ModuleStatus::invalid);
    REQUIRE(provider.module->Release() == mt::ModuleStatus::ok);
}

TEST_CASE("apply_profile is created-only and validated", "[standalone-terminal][standalone-st03]")
{
    Provider provider{};
    provider.create();
    const auto good = valid_profile();

    CHECK(provider.module->start() == mt::ModuleStatus::unavailable); // never-applied Start
    auto rejected = [&provider](mt::AleRxProfile profile) { REQUIRE(provider.replay->apply_profile(profile) == mt::ModuleStatus::invalid); };
    rejected({"", good.input_identity, good.channel_identity, good.declared_frequency_hz});
    rejected({"abc", good.input_identity, good.channel_identity, good.declared_frequency_hz});
    rejected({"ADDRESSTOOLONGXX", good.input_identity, good.channel_identity, good.declared_frequency_hz});
    rejected({good.own_address, "", good.channel_identity, good.declared_frequency_hz});
    rejected({good.own_address, good.input_identity, "", good.declared_frequency_hz});
    rejected({good.own_address, good.input_identity, good.channel_identity, 0U}); // engaged zero frequency

    REQUIRE(provider.replay->apply_profile(good) == mt::ModuleStatus::ok);
    REQUIRE(provider.replay->apply_profile(good) == mt::ModuleStatus::ok); // still created
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);
    REQUIRE(provider.replay->apply_profile(good) == mt::ModuleStatus::invalid);
    provider.close();
}

TEST_CASE("streaming validation, stale scope, EOF and shutdown", "[standalone-terminal][standalone-st03]")
{
    Provider provider{};
    provider.create();
    REQUIRE(provider.replay->apply_profile(valid_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);

    std::array<std::int16_t, block_frames> silence{};
    std::vector<std::int16_t> oversized(mt::replay_block_max_frames + 1U);
    const auto source = valid_profile().source;
    CHECK(submit(provider, 0U, {}) == mt::ModuleStatus::invalid);
    CHECK(submit(provider, 0U, oversized) == mt::ModuleStatus::invalid);
    CHECK(provider.replay->submit({source, {}, 0U, 1U}, std::as_bytes(std::span{silence}.first(1U))) == mt::ModuleStatus::invalid);
    CHECK(provider.replay->submit({source, mt::replay_pcm16_format, 0U, 2U}, std::as_bytes(std::span{silence}.first(1U))) == mt::ModuleStatus::invalid);
    CHECK(submit(provider, 5U, silence) == mt::ModuleStatus::stale);
    CHECK(provider.replay->submit({source, mt::replay_pcm16_format, 0U, 1U}, std::as_bytes(std::span{silence}.first(1U)),
                                 mt::ale_unadjusted_input_level - 1U) == mt::ModuleStatus::invalid); // file bytes are unchanged

    // A zero-frame finish is rejected and leaves the stream ready to consume.
    CHECK(provider.replay->finish(0U) == mt::ModuleStatus::invalid);
    REQUIRE(submit(provider, 0U, silence) == mt::ModuleStatus::ok);
    REQUIRE(submit(provider, block_frames, silence) == mt::ModuleStatus::ok);
    CHECK(submit(provider, 0U, silence) == mt::ModuleStatus::stale); // consumed block replay

    const auto empty = provider.replay->poll();
    REQUIRE(empty.has_value());
    CHECK_FALSE(empty->has_value());

    auto progress = provider.replay->progress();
    CHECK(progress.phase == mt::AleRxPhase::streaming);
    CHECK(progress.fault == mt::ModuleStatus::ok);
    CHECK(progress.processed_frames == 2U * block_frames);
    CHECK(progress.dropped_observations == 0U);

    CHECK(provider.replay->finish(block_frames) == mt::ModuleStatus::stale);
    REQUIRE(provider.replay->finish(2U * block_frames) == mt::ModuleStatus::ok);
    REQUIRE(provider.replay->finish(2U * block_frames) == mt::ModuleStatus::ok); // duplicate exact
    CHECK(provider.replay->finish(block_frames) == mt::ModuleStatus::stale);
    CHECK(submit(provider, 2U * block_frames, silence) == mt::ModuleStatus::invalid);
    progress = provider.replay->progress();
    CHECK(progress.phase == mt::AleRxPhase::eof);

    provider.close();
}

TEST_CASE("decodes the independent ION2G call with retained identity", "[standalone-terminal][standalone-st03]")
{
    const auto samples = read_wav(required_wav());
    REQUIRE(samples.size() == expected_eof_frame);

    Provider provider{};
    provider.create();
    REQUIRE(provider.replay->apply_profile(valid_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);

    std::vector<mt::AleRxObservation> collected{};
    feed(provider, samples, collected);
    while (provider.replay->finish(expected_eof_frame) == mt::ModuleStatus::busy)
    {
        drain_observations(provider, collected);
    }
    drain_observations(provider, collected);

    const auto progress = provider.replay->progress();
    CHECK(progress.phase == mt::AleRxPhase::eof);
    CHECK(progress.processed_frames == expected_eof_frame);
    CHECK(progress.dropped_observations == 0U);

    REQUIRE_FALSE(collected.empty());
    for (std::size_t index = 1U; index < collected.size(); ++index)
    {
        CHECK(collected.at(index).sequence > collected.at(index - 1U).sequence);
    }
    std::vector<const mt::AleRxObservation*> calls{};
    for (const auto& observation : collected)
    {
        if (observation.kind == mt::AleRxObservationKind::call)
        {
            calls.push_back(&observation);
        }
    }
    REQUIRE(calls.size() == 1U);
    const auto& call = *calls.front();
    CHECK(text_of(call.origin_address) == "KG7HF");
    CHECK(text_of(call.destination_address) == "ABC");
    CHECK(text_of(call.own_address) == "ABC");
    CHECK(call.sample_index == expected_call_sample);
    CHECK(call.segment == 1U);
    CHECK(call.session == test_stamp);
    REQUIRE(call.frame.has_value());
    CHECK(call.frame->origin_complete);
    CHECK(call.declared_frequency_hz == std::optional<std::uint64_t>{7102000U});
    CHECK_FALSE(call.confirmed_frequency_hz.has_value());
    CHECK(call.capture_tag == 0U);
    CHECK_FALSE(call.observed_utc_unix_milliseconds.has_value());
    CHECK(std::string_view{call.input_identity.data()} == "ion2g-call-48000-mono.wav");
    CHECK(std::string_view{call.channel_identity.data()} == "CH1");

    const auto diagnostic = provider.module->diagnostic();
    provider.close();
    CHECK_FALSE(diagnostic.discarded_observations.has_value());
}

TEST_CASE("cancellation discards unread copies and restart is a fresh root", "[standalone-terminal][standalone-st03]")
{
    const auto samples = read_wav(required_wav());

    Provider provider{};
    provider.create();
    REQUIRE(provider.replay->apply_profile(valid_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);

    // Feed without ever polling: the decoded copies stay unread, whether they
    // publish while streaming (next consume is busy) or at the finish flush.
    std::size_t position = 0U;
    bool pending_before_eof = false;
    while (position < samples.size())
    {
        const auto frames = std::min(block_frames, samples.size() - position);
        const auto consumed = submit(provider, position, std::span{samples.data() + position, frames});
        if (consumed == mt::ModuleStatus::busy)
        {
            pending_before_eof = true;
            break;
        }
        REQUIRE(consumed == mt::ModuleStatus::ok);
        position += frames;
    }
    if (!pending_before_eof)
    {
        REQUIRE(provider.replay->finish(samples.size()) == mt::ModuleStatus::ok);
    }

    // Cancel with the copies unread: drain discards them; the copied count is
    // diagnostic only and never gates cleanup.
    REQUIRE(provider.module->request_stop() == mt::ModuleStatus::ok);
    REQUIRE(provider.module->drain() == mt::ModuleStatus::ok);
    const auto diagnostic = provider.module->diagnostic();
    REQUIRE(diagnostic.discarded_observations.has_value());
    CHECK(*diagnostic.discarded_observations >= 1U);
    REQUIRE(provider.module->Release() == mt::ModuleStatus::ok);
    provider.module = nullptr;
    provider.replay = nullptr;

    // A fresh root starts at frame zero with no stale observations.
    provider.create();
    REQUIRE(provider.replay->apply_profile(valid_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);
    const auto polled = provider.replay->poll();
    REQUIRE(polled.has_value());
    CHECK_FALSE(polled->has_value());
    std::array<std::int16_t, block_frames> silence{};
    REQUIRE(submit(provider, 0U, silence) == mt::ModuleStatus::ok);
    provider.close();
}

// ST08A live station path ---------------------------------------------------

[[nodiscard]] mt::AleRxProfile live_profile() noexcept
{
    return {"ABC", "fixture-capture", "CH0", std::nullopt, mt::AudioSourceKind::device, {test_stamp, 2U, 1U}};
}

[[nodiscard]] mt::AleStationRxContext station_context(std::uint64_t generation, std::uint64_t next_frame, std::string_view identity, std::uint64_t frequency_hz)
{
    mt::AleStationRxContext context{};
    context.generation = generation;
    context.next_frame = next_frame;
    REQUIRE(identity.size() < context.channel_identity.size());
    std::ranges::copy(identity, context.channel_identity.begin());
    context.confirmed_frequency_hz = frequency_hz;
    return context;
}

[[nodiscard]] std::vector<std::int16_t> to_pcm16(std::span<const float> samples)
{
    std::vector<std::int16_t> pcm(samples.size());
    for (std::size_t index = 0U; index < samples.size(); ++index)
    {
        const float clamped = std::clamp(samples[index], -1.0F, 1.0F);
        pcm[index] = static_cast<std::int16_t>(clamped * 32767.0F);
    }
    return pcm;
}

[[nodiscard]] std::vector<std::int16_t> render_call(std::string_view destination, std::string_view origin)
{
    ::modem::m141::Ale2GFrame frame{};
    // The single-channel normative scanning-call length keeps the render short.
    REQUIRE(::modem::m141::ale_build_individual_call(frame, destination, origin, ::modem::m141::ale_scanning_call_words_for_channels(1U), ::modem::m141::Ale2GWordType::tis).is_ok());
    const auto rendered = ::modem::m141::render_ale_playback(frame);
    REQUIRE(rendered.has_value());
    return to_pcm16(rendered.value());
}

[[nodiscard]] std::vector<std::int16_t> render_sounding(std::string_view origin, std::size_t repeats)
{
    ::modem::m141::Ale2GFrame frame{};
    REQUIRE(::modem::m141::ale_build_sounding(frame, ::modem::m141::Ale2GWordType::twas, origin, repeats).is_ok());
    const auto rendered = ::modem::m141::render_ale_playback(frame);
    REQUIRE(rendered.has_value());

    // The air gives a sounding a keying lead the receiver settles on before the
    // one chain-head word arrives; the campaign harness keys the same tone.
    constexpr std::uint8_t vox_tribit = 6U; // 1750 Hz
    constexpr std::size_t vox_symbols = 64U;
    std::vector<float> keyed(vox_symbols * ::modem::m141::ale_samples_per_symbol);
    for (std::size_t symbol = 0U; symbol < vox_symbols; ++symbol)
    {
        REQUIRE(::modem::m141::ale_render_symbol(vox_tribit, ::modem::m141::ale_default_amplitude,
                                                 std::span{keyed}.subspan(symbol * ::modem::m141::ale_samples_per_symbol, ::modem::m141::ale_samples_per_symbol))
                    .is_ok());
    }
    keyed.insert(keyed.end(), rendered.value().begin(), rendered.value().end());
    return to_pcm16(keyed);
}

// Word-level double for the shared framer's recovery seam: deterministic,
// no audio, no loaded DLL. The loaded case below proves the provider's
// opt-in end to end.
class ProtocolCapture final : public modem_app::AleProtocolFrameSink
{
public:
    explicit ProtocolCapture(bool recovered) noexcept : mRecovered{recovered} {}

    void on_protocol_frame(const ::modem::m141::Ale2GReceivedFrame& frame, modem_app::AleReceiveEpoch, modem_app::AleSamplePosition, std::uint64_t,
                           std::optional<modem_app::AleLocalQuality>) noexcept override
    {
        ++count;
        last_mid_chain = frame.acquired_mid_chain;
        last_concluded = frame.concluded;
    }

    [[nodiscard]] bool accept_recovered_leading_repeat() const noexcept override { return mRecovered; }

    std::size_t count{};
    bool last_mid_chain{};
    bool last_concluded{};

private:
    bool mRecovered{};
};

class ObservationCapture final : public modem_app::AleObservationSink
{
public:
    [[nodiscard]] modem_app::Status publish(modem_app::AleReceiveEpoch, const modem_app::AleObservationView& observation) noexcept override
    {
        ++count;
        last_kind = observation.kind;
        if (observation.frame != nullptr)
        {
            last_mid_chain = observation.frame->acquired_mid_chain;
            last_origin_complete = observation.frame->origin_complete;
            last_destination_complete = observation.frame->destination_complete;
        }
        return modem_app::Status::success();
    }

    std::size_t count{};
    modem_app::AleObservationKind last_kind{};
    bool last_mid_chain{};
    bool last_origin_complete{};
    bool last_destination_complete{};
};

void feed_words(modem_app::AleReceiveFramer& framer, std::span<const std::uint32_t> words)
{
    std::size_t symbol = ::modem::m141::ale_symbols_per_word;
    for (const auto word : words)
    {
        ::modem::m141::Ale2GReceivedWord accepted{};
        accepted.word = word;
        accepted.symbol_index = symbol;
        framer.accept_word(accepted, {1U, symbol * ::modem::m141::ale_samples_per_symbol});
        symbol += ::modem::m141::ale_symbols_per_word;
    }
    framer.flush();
}

// The exact captured failure at word level: the reply's first destination word
// is lost, the orphan continuation arrives, then the repeated whole
// destination and the concluding origin.
TEST_CASE("recovered leading-repeat reply reaches only an opted-in protocol sink", "[standalone-terminal][standalone-st08a]")
{
    using ::modem::m141::Ale2GWordType;
    using ::modem::m141::ale_pack_word;
    const std::array<std::uint32_t, 5U> cut_reply{
        ale_pack_word(Ale2GWordType::data, 'T', 'H', '@'), // orphan: the first TO copy is lost
        ale_pack_word(Ale2GWordType::to, 'N', 'O', 'R'),   ale_pack_word(Ale2GWordType::data, 'T', 'H', '@'),
        ale_pack_word(Ale2GWordType::tis, 'B', 'R', 'A'),  ale_pack_word(Ale2GWordType::data, 'V', 'O', '@'),
    };

    SECTION("default sink never sees the recovery and the display stays partial")
    {
        ObservationCapture shown{};
        ProtocolCapture protocol{false};
        modem_app::AleReceiveFramer framer;
        framer.bind({1U, 1U}, shown, &protocol);
        feed_words(framer, cut_reply);

        REQUIRE(framer.status().is_ok());
        CHECK(protocol.count == 0U);
        REQUIRE(shown.count == 1U);
        CHECK(shown.last_kind == modem_app::AleObservationKind::partial_frame);
        CHECK(shown.last_mid_chain);
        CHECK(shown.last_origin_complete);
        CHECK(shown.last_destination_complete);
    }

    SECTION("opted-in sink receives the recovery with the frame's own flags")
    {
        ObservationCapture shown{};
        ProtocolCapture protocol{true};
        modem_app::AleReceiveFramer framer;
        framer.bind({1U, 1U}, shown, &protocol);
        feed_words(framer, cut_reply);

        REQUIRE(framer.status().is_ok());
        REQUIRE(protocol.count == 1U);
        CHECK(protocol.last_mid_chain);
        CHECK(protocol.last_concluded);
        REQUIRE(shown.count == 1U);
        CHECK(shown.last_kind == modem_app::AleObservationKind::partial_frame); // display unchanged
    }

    // A sounding is one identity repeated, so joining it mid-chain drops only an orphan
    // continuation: the core (modem-core-full#265) judges it a complete sounding, for any sink.
    // A call joined the same way stays partial (the sections above).
    SECTION("a sounding joined mid-chain is a complete sounding, opted in or not")
    {
        const std::array<std::uint32_t, 3U> cut_sounding{
            ale_pack_word(Ale2GWordType::data, 'H', 'F', '@'),
            ale_pack_word(Ale2GWordType::twas, 'K', 'G', '7'),
            ale_pack_word(Ale2GWordType::data, 'H', 'F', '@'),
        };
        for (const bool opted_in : {false, true})
        {
            ObservationCapture shown{};
            ProtocolCapture protocol{opted_in};
            modem_app::AleReceiveFramer framer;
            framer.bind({1U, 1U}, shown, &protocol);
            feed_words(framer, cut_sounding);

            REQUIRE(framer.status().is_ok());
            CHECK(protocol.count == 1U);
            REQUIRE(shown.count == 1U);
            CHECK(shown.last_kind == modem_app::AleObservationKind::sounding);
            CHECK(shown.last_mid_chain);
        }
    }

    SECTION("a complete frame still reaches a default sink as before")
    {
        ObservationCapture shown{};
        ProtocolCapture protocol{false};
        modem_app::AleReceiveFramer framer;
        framer.bind({1U, 1U}, shown, &protocol);
        feed_words(framer, std::span{cut_reply}.subspan(1U)); // nothing lost

        REQUIRE(framer.status().is_ok());
        REQUIRE(protocol.count == 1U);
        CHECK_FALSE(protocol.last_mid_chain);
        REQUIRE(shown.count == 1U);
        CHECK(shown.last_kind == modem_app::AleObservationKind::call);
    }
}

// A reply with its first redundant word cut away, behind the campaign's
// proven 16 ms keying lead: the doubled destination carries the addresses, so
// the frame concludes intact however acquisition lands.
[[nodiscard]] std::vector<std::int16_t> render_cut_reply(std::string_view destination, std::string_view origin)
{
    ::modem::m141::Ale2GFrame frame{};
    REQUIRE(::modem::m141::ale_build_reply(frame, destination, origin, ::modem::m141::Ale2GWordType::tis).is_ok());
    const auto rendered = ::modem::m141::render_ale_playback(frame);
    REQUIRE(rendered.has_value());
    constexpr std::size_t word_samples = ::modem::m141::ale_symbols_per_word * ::modem::m141::ale_samples_per_symbol;
    REQUIRE(rendered.value().size() > word_samples);

    constexpr std::uint8_t vox_tribit = 6U;
    constexpr std::size_t vox_symbols = 2U; // 16 ms, the proven campaign default
    std::vector<float> keyed(vox_symbols * ::modem::m141::ale_samples_per_symbol);
    for (std::size_t symbol = 0U; symbol < vox_symbols; ++symbol)
    {
        REQUIRE(::modem::m141::ale_render_symbol(vox_tribit, ::modem::m141::ale_default_amplitude,
                                                 std::span{keyed}.subspan(symbol * ::modem::m141::ale_samples_per_symbol, ::modem::m141::ale_samples_per_symbol))
                    .is_ok());
    }
    keyed.insert(keyed.end(), rendered.value().begin() + static_cast<std::ptrdiff_t>(word_samples), rendered.value().end());
    return to_pcm16(keyed);
}

struct LiveHarness
{
    Provider& provider;
    std::vector<mt::AleRxObservation> observations{};
    std::vector<modem_app::AleProtocolObservation> protocol{};

    void drain()
    {
        drain_observations(provider, observations);
        modem_app::AleProtocolObservation copy{};
        while (provider.replay->poll_protocol(copy) == mt::ModuleStatus::ok)
        {
            protocol.push_back(copy);
        }
    }

    // Live admission answers busy while the bounded worker queue is full; a
    // host keeps draining and retries, which is exactly what the test does.
    void feed(std::uint64_t base_frame, std::span<const std::int16_t> samples,
              std::uint32_t input_level = mt::ale_unadjusted_input_level)
    {
        std::size_t position = 0U;
        while (position < samples.size())
        {
            const auto frames = std::min(block_frames, samples.size() - position);
            const auto source = live_profile().source;
            const auto consumed =
                provider.replay->submit({source, mt::replay_pcm16_format, base_frame + position, static_cast<std::uint32_t>(frames)},
                                        std::as_bytes(std::span{samples.data() + position, frames}), input_level);
            if (consumed == mt::ModuleStatus::busy)
            {
                drain();
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
                continue;
            }
            REQUIRE(consumed == mt::ModuleStatus::ok);
            position += frames;
        }
    }

    // This bounded final burst leaves both display and protocol copies unread,
    // so the test can inspect original receive context after a later fence.
    void feed_keeping_copies(std::uint64_t base_frame, std::span<const std::int16_t> samples)
    {
        std::size_t position = 0U;
        while (position < samples.size())
        {
            const auto frames = std::min(block_frames, samples.size() - position);
            const auto source = live_profile().source;
            const auto consumed =
                provider.replay->submit({source, mt::replay_pcm16_format, base_frame + position, static_cast<std::uint32_t>(frames)}, std::as_bytes(std::span{samples.data() + position, frames}));
            if (consumed == mt::ModuleStatus::busy)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
                continue;
            }
            REQUIRE(consumed == mt::ModuleStatus::ok);
            position += frames;
        }
    }

    // Wait on activity alone; both bounded observation queues stay unread.
    [[nodiscard]] bool settle_keeping_copies(std::uint64_t through_frame)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto activity = provider.replay->station_activity();
            REQUIRE(activity.has_value());
            if (activity->through_frame == through_frame)
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return false;
    }

    // Wait for the asynchronous worker, draining so no bounded queue can clog.
    template <typename Predicate> [[nodiscard]] bool settle(Predicate&& done)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (std::chrono::steady_clock::now() < deadline)
        {
            drain();
            const auto activity = provider.replay->station_activity();
            REQUIRE(activity.has_value());
            if (done(activity.value()))
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return false;
    }
};

TEST_CASE("station operations are live-only, fenced in order and validated", "[standalone-terminal][standalone-st08a]")
{
    Provider provider{};
    provider.create();

    // The replay root rejects every station operation.
    REQUIRE(provider.replay->apply_profile(valid_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);
    modem_app::AleProtocolObservation copy{};
    CHECK(provider.replay->fence_channel(station_context(1U, 0U, "CH1", 7102000U)) == mt::ModuleStatus::invalid);
    CHECK(provider.replay->poll_protocol(copy) == mt::ModuleStatus::invalid);
    CHECK_FALSE(provider.replay->station_activity().has_value());
    provider.close();

    // A live root gates and orders them.
    provider.create();
    REQUIRE(provider.replay->apply_profile(live_profile()) == mt::ModuleStatus::ok);
    CHECK(provider.replay->fence_channel(station_context(1U, 0U, "CH1", 7102000U)) == mt::ModuleStatus::invalid); // not started
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);

    CHECK(provider.replay->fence_channel(mt::AleStationRxContext{}) == mt::ModuleStatus::invalid);       // zero generation, empty identity
    CHECK(provider.replay->fence_channel(station_context(1U, 0U, "", 0U)) == mt::ModuleStatus::invalid); // empty identity
    REQUIRE(provider.replay->fence_channel(station_context(3U, 0U, "CH1", 7102000U)) == mt::ModuleStatus::ok);
    CHECK(provider.replay->fence_channel(station_context(3U, 0U, "CH1", 7102000U)) == mt::ModuleStatus::invalid); // not increasing
    CHECK(provider.replay->fence_channel(station_context(2U, 0U, "CH1", 7102000U)) == mt::ModuleStatus::invalid); // going backward

    CHECK(provider.replay->poll_protocol(copy) == mt::ModuleStatus::empty);

    LiveHarness harness{provider};
    REQUIRE(harness.settle([](const mt::AleStationRxActivity& activity) { return activity.generation == 3U; }));
    const auto activity = provider.replay->station_activity();
    REQUIRE(activity.has_value());
    CHECK(activity->through_frame == 0U);
    CHECK_FALSE(activity->last_word_end.has_value());

    provider.close();
}

TEST_CASE("fenced context tags protocol frames and a cut frame never crosses the fence", "[standalone-terminal][standalone-st08a]")
{
    const auto live_start_utc = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    Provider provider{};
    provider.create();
    REQUIRE(provider.replay->apply_profile(live_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);
    LiveHarness harness{provider};

    REQUIRE(provider.replay->fence_channel(station_context(1U, 0U, "CH1", 7102000U)) == mt::ModuleStatus::ok);

    // Half a call, a retune fence, then the rest: the old partial is flushed
    // behind the fence and the mid-chain remainder never becomes a frame.
    const auto call = render_call("ABC", "KG7HF");
    const auto half = (call.size() / 2U / block_frames) * block_frames;
    harness.feed(0U, std::span{call}.first(half));
    REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.generation == 1U && activity.through_frame == half && activity.last_word_end.has_value(); }));

    // Across the fence, the old channel's word evidence is gone WITH the old
    // generation in one coherent snapshot: silence after the retune must show
    // generation two with no word end, never the old word under the new scope.
    const std::vector<std::int16_t> quiet(48000U);
    REQUIRE(provider.replay->fence_channel(station_context(2U, half, "CH2", 7185000U)) == mt::ModuleStatus::ok);
    CHECK(provider.replay->submit({live_profile().source, mt::replay_pcm16_format, 0U, static_cast<std::uint32_t>(block_frames)}, std::as_bytes(std::span{call}.first(block_frames))) ==
          mt::ModuleStatus::stale); // old-context frame index
    harness.feed(half, quiet);
    REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.generation == 2U && activity.through_frame == half + quiet.size(); }));
    {
        const auto fenced = provider.replay->station_activity();
        REQUIRE(fenced.has_value());
        CHECK_FALSE(fenced->last_word_end.has_value());
    }
    harness.feed(half + quiet.size(), std::span{call}.subspan(half));
    const auto remainder_through = quiet.size() + call.size();
    REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.generation == 2U && activity.through_frame == remainder_through; }));
    harness.drain();
    CHECK(harness.protocol.empty()); // neither cut half concluded a frame

    // A whole call inside the fenced context pops with that generation. The
    // capture break separates it from the open mid-chain partial, exactly as
    // the host reports a real discontinuity; the fence generation is untouched.
    // A concluded frame closes on the one-word silence window, so the call
    // carries a second of quiet behind it, as the air would.
    REQUIRE(provider.replay->gap({live_profile().source, remainder_through, std::nullopt, {}}) == mt::ModuleStatus::ok);
    harness.feed(remainder_through, call);
    harness.feed(remainder_through + call.size(), quiet);
    const auto call_through = remainder_through + call.size() + quiet.size();
    REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.through_frame == call_through && activity.last_word_end.has_value(); }));
    harness.drain();
    REQUIRE(harness.protocol.size() == 1U);
    const auto& observation = harness.protocol.front();
    CHECK(observation.channel_generation == 2U);
    REQUIRE(observation.frame.origin() != nullptr);
    CHECK(observation.frame.origin()->view() == "KG7HF");
    REQUIRE(observation.frame.destination() != nullptr);
    CHECK(observation.frame.destination()->view() == "ABC");
    CHECK(observation.frame.concluded);
    CHECK(observation.local_quality.has_value());
    CHECK(observation.reception_end.sample_index <= remainder_through + call.size());

    // A TWAS sounding is a complete protocol frame in the same fenced context.
    const auto sounding = render_sounding("KG7HF", 3U);
    harness.feed(call_through, sounding);
    harness.feed(call_through + sounding.size(), quiet);
    REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.through_frame == call_through + sounding.size() + quiet.size(); }));
    harness.drain();
    REQUIRE(harness.protocol.size() == 2U);
    CHECK(harness.protocol.back().channel_generation == 2U);
    CHECK(harness.protocol.back().frame.is_sounding());

    // A copy still queued from the old scope retires at the next fence
    // admission: the backlog can neither answer under the new generation nor
    // latch a loss, and it stays visible as a discarded count.
    const auto retire_base = call_through + sounding.size() + quiet.size();
    harness.feed_keeping_copies(retire_base, call);
    harness.feed_keeping_copies(retire_base + call.size(), quiet);
    REQUIRE(harness.settle_keeping_copies(retire_base + call.size() + quiet.size()));
    const auto published_by_utc = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    REQUIRE(provider.replay->fence_channel(station_context(3U, 0U, "CH3", 7102000U)) == mt::ModuleStatus::ok);
    REQUIRE(harness.settle_keeping_copies(0U));
    REQUIRE(provider.replay->station_activity()->generation == 3U);
    modem_app::AleProtocolObservation retired{};
    CHECK(provider.replay->poll_protocol(retired) == mt::ModuleStatus::empty);

    // Display history survives the control fence with the RF context and UTC
    // captured at publication, not the channel current when poll() is called.
    std::vector<mt::AleRxObservation> retained{};
    drain_observations(provider, retained);
    const auto heard = std::ranges::find_if(retained, [](const auto& item) { return item.kind == mt::AleRxObservationKind::call; });
    REQUIRE(heard != retained.end());
    CHECK(text_of(heard->origin_address) == "KG7HF");
    CHECK(text_of(heard->destination_address) == "ABC");
    CHECK(std::string_view{heard->channel_identity.data()} == "CH2");
    CHECK(heard->confirmed_frequency_hz == std::optional<std::uint64_t>{7185000U});
    CHECK(heard->capture_tag == 2U);
    CHECK_FALSE(heard->declared_frequency_hz.has_value());
    REQUIRE(heard->observed_utc_unix_milliseconds.has_value());
    CHECK(*heard->observed_utc_unix_milliseconds >= live_start_utc);
    CHECK(*heard->observed_utc_unix_milliseconds <= published_by_utc);

    REQUIRE(provider.module->request_stop() == mt::ModuleStatus::ok);
    REQUIRE(provider.module->drain() == mt::ModuleStatus::ok);
    const auto diagnostic = provider.module->diagnostic();
    REQUIRE(diagnostic.discarded_observations.has_value());
    CHECK(*diagnostic.discarded_observations >= 1U);
    REQUIRE(provider.module->Release() == mt::ModuleStatus::ok);
    provider.module = nullptr;
    provider.replay = nullptr;
}

TEST_CASE("loaded ALE estimates SNR only within the current channel and input level", "[standalone-terminal][standalone-st08a]")
{
    Provider provider{};
    provider.create();
    REQUIRE(provider.replay->apply_profile(live_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);
    LiveHarness harness{provider};

    constexpr std::uint32_t lower_level = mt::ale_unadjusted_input_level / 2U;
    constexpr auto symbol_frames = ::modem::m141::ale_samples_per_symbol;
    // Deterministic low-level noise gives the tone bank nonzero quiet power.
    std::vector<std::int16_t> quiet_noise(48U * symbol_frames);
    std::uint32_t random = 87U;
    for (auto& sample : quiet_noise)
    {
        random = random * 1664525U + 1013904223U;
        const auto quantized = static_cast<std::int32_t>((random >> 23U) & 255U);
        sample = static_cast<std::int16_t>(quantized - 128);
    }
    const std::vector<std::int16_t> silence(48'000U);
    // The provider receives already adjusted PCM. Keep the exact same keyed
    // sounding across tags to isolate baseline invalidation from acquisition
    // at different signal levels; the separate Audio route test proves gain.
    const auto sounding = render_sounding("KG7HF", 8U);

    std::uint64_t cursor{};
    const auto feed = [&](std::span<const std::int16_t> samples, std::uint32_t level)
    {
        harness.feed(cursor, samples, level);
        cursor += samples.size();
    };
    const auto hear_sounding = [&](std::span<const std::int16_t> samples, std::uint32_t level, std::uint64_t generation)
    {
        INFO("receive level " << level << ", channel generation " << generation);
        harness.observations.clear();
        harness.protocol.clear();
        feed(samples, level);
        feed(silence, level);
        REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.through_frame == cursor; }));
        const auto heard = std::ranges::find_if(harness.observations, [](const auto& item) { return item.kind == mt::AleRxObservationKind::sounding; });
        INFO("display observations " << harness.observations.size() << ", protocol frames " << harness.protocol.size());
        REQUIRE(heard != harness.observations.end());
        REQUIRE(heard->frame);
        CHECK(heard->capture_tag == generation);
        CHECK(text_of(heard->origin_address) == "KG7HF");
        REQUIRE(harness.protocol.size() == 1U);
        CHECK(harness.protocol.front().channel_generation == generation);
        return heard->frame->estimated_snr;
    };

    REQUIRE(provider.replay->fence_channel(station_context(1U, cursor, "CH1", 7102000U)) == mt::ModuleStatus::ok);
    feed(quiet_noise, mt::ale_unadjusted_input_level);
    const auto measured = hear_sounding(sounding, mt::ale_unadjusted_input_level, 1U);
    REQUIRE(measured);
    CHECK(measured->signal_symbols > 0U);
    CHECK(measured->minimum_baseline_symbols >= 32U);

    feed(quiet_noise, mt::ale_unadjusted_input_level);
    // Change gain inside one staged quiet symbol, then start the established
    // keyed signal on the symbol boundary. This keeps the synthesis phase
    // fixed while exercising the decoder's mixed-gain suppression.
    constexpr std::size_t prior_gain_frames = 127U;
    feed(std::span{quiet_noise}.first(prior_gain_frames), mt::ale_unadjusted_input_level);
    feed(std::span{silence}.first(symbol_frames - prior_gain_frames), lower_level);
    CHECK_FALSE(hear_sounding(sounding, lower_level, 1U).has_value());

    // Rebuild a baseline at the current level, then retire it at a retune.
    for (auto& sample : quiet_noise)
    {
        sample = static_cast<std::int16_t>(sample / 2);
    }
    feed(quiet_noise, lower_level);
    REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.through_frame == cursor; }));
    REQUIRE(provider.replay->fence_channel(station_context(2U, cursor, "CH2", 7185000U)) == mt::ModuleStatus::ok);
    CHECK_FALSE(hear_sounding(sounding, lower_level, 2U).has_value());
    provider.close();
}

TEST_CASE("loaded ALE measures a sounding landed mid-transmission against that channel's earlier quiet", "[standalone-terminal][ale-baseline-cache]")
{
    Provider provider{};
    provider.create();
    REQUIRE(provider.replay->apply_profile(live_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);
    LiveHarness harness{provider};

    constexpr auto symbol_frames = ::modem::m141::ale_samples_per_symbol;
    std::vector<std::int16_t> quiet_noise(48U * symbol_frames);
    std::uint32_t random = 87U;
    for (auto& sample : quiet_noise)
    {
        random = random * 1664525U + 1013904223U;
        sample = static_cast<std::int16_t>(static_cast<std::int32_t>((random >> 23U) & 255U) - 128);
    }
    const std::vector<std::int16_t> silence(48'000U);
    const auto sounding = render_sounding("KG7HF", 8U);
    // A saved, non-unity software RX level from the session's first block on.
    constexpr std::uint32_t saved_level = mt::ale_unadjusted_input_level / 2U;
    constexpr std::uint32_t changed_level = mt::ale_unadjusted_input_level;

    std::uint64_t cursor{};
    const auto feed = [&](std::span<const std::int16_t> samples, std::uint32_t level)
    {
        harness.feed(cursor, samples, level);
        cursor += samples.size();
    };
    const auto settle = [&] { REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.through_frame == cursor; })); };
    // The scan lands with the sounding already on the air: no quiet first.
    const auto land_on_sounding = [&](std::uint64_t generation, const char* channel, std::uint64_t frequency_hz, std::uint32_t level)
    {
        INFO("channel " << channel << ", generation " << generation);
        harness.observations.clear();
        harness.protocol.clear();
        REQUIRE(provider.replay->fence_channel(station_context(generation, cursor, channel, frequency_hz)) == mt::ModuleStatus::ok);
        feed(sounding, level);
        feed(silence, level);
        settle();
        const auto heard = std::ranges::find_if(harness.observations, [](const auto& item) { return item.kind == mt::AleRxObservationKind::sounding; });
        REQUIRE(heard != harness.observations.end());
        REQUIRE(heard->frame);
        CHECK(heard->capture_tag == generation);
        return heard->frame->estimated_snr;
    };
    const auto quiet_visit = [&](std::uint64_t generation, const char* channel, std::uint64_t frequency_hz, std::uint32_t level)
    {
        REQUIRE(provider.replay->fence_channel(station_context(generation, cursor, channel, frequency_hz)) == mt::ModuleStatus::ok);
        feed(quiet_noise, level);
        feed(quiet_noise, level);
        settle();
    };

    // The session's first fence comes before any PCM: CH1's quiet must still
    // be keyed by the level its first block actually carries. Learn CH1, visit
    // CH2, return to CH1 straight into its sounding.
    quiet_visit(2U, "CH1", 7102000U, saved_level);
    quiet_visit(3U, "CH2", 7185000U, saved_level);
    const auto returned = land_on_sounding(4U, "CH1", 7102000U, saved_level);
    REQUIRE(returned.has_value());
    CHECK(returned->minimum_baseline_symbols >= 32U);

    // A later CH1 visit decodes a weak sounding, then the scan moves on: the
    // burst's quiet-looking blocks are never committed as CH1's quiet, so the
    // next landing still reads as it did against CH1's trusted quiet (a learned
    // burst would read several dB low).
    {
        INFO("weak sounding visit");
        harness.observations.clear();
        REQUIRE(provider.replay->fence_channel(station_context(5U, cursor, "CH1", 7102000U)) == mt::ModuleStatus::ok);
        std::vector<std::int16_t> weak(sounding.size());
        for (std::size_t index = 0U; index < weak.size(); ++index)
        {
            weak[index] = static_cast<std::int16_t>(sounding[index] / 8 + quiet_noise[index % quiet_noise.size()]);
        }
        feed(weak, saved_level);
        for (int tail = 0; tail < 8; ++tail) // about 1 s of the channel's noise: the frame publishes, then the scan moves on
        {
            feed(quiet_noise, saved_level);
        }
        settle();
        // The weak burst is decoded (its words reach the station, complete or partial).
        CHECK(std::ranges::any_of(harness.observations, [](const auto& item)
        {
            return (item.kind == mt::AleRxObservationKind::sounding || item.kind == mt::AleRxObservationKind::partial_frame) &&
                   item.capture_tag == 5U && text_of(item.origin_address) == "KG7HF";
        }));
    }
    quiet_visit(6U, "CH2", 7185000U, saved_level);
    const auto after_weak = land_on_sounding(7U, "CH1", 7102000U, saved_level);
    REQUIRE(after_weak.has_value());
    CHECK(std::abs(after_weak->db - returned->db) < 1.5);

    // A frequency never learned gets nothing from CH1's quiet: landing
    // mid-sounding there has no SN (shown as ??).
    CHECK_FALSE(land_on_sounding(8U, "CH3", 10145500U, saved_level).has_value());
    // A software RX level change retires every learned baseline.
    quiet_visit(9U, "CH1", 7102000U, saved_level);
    quiet_visit(10U, "CH2", 7185000U, saved_level);
    feed(std::span{quiet_noise}.first(symbol_frames), changed_level);
    settle();
    CHECK_FALSE(land_on_sounding(11U, "CH1", 7102000U, changed_level).has_value());
    // An unexplained capture gap (not a retune fence) may be a device change:
    // what was learned before it is no longer comparable.
    quiet_visit(12U, "CH1", 7102000U, changed_level);
    quiet_visit(13U, "CH2", 7185000U, changed_level);
    CHECK(land_on_sounding(14U, "CH1", 7102000U, changed_level).has_value()); // learned again
    quiet_visit(15U, "CH1", 7102000U, changed_level);
    quiet_visit(16U, "CH2", 7185000U, changed_level);
    cursor += 4800U; // frames the capture never delivered, reported as the host does
    REQUIRE(provider.replay->gap({live_profile().source, cursor, std::nullopt, mt::AudioGapReason::capture_loss}) == mt::ModuleStatus::ok);
    feed(quiet_noise, changed_level);
    settle();
    CHECK_FALSE(land_on_sounding(17U, "CH1", 7102000U, changed_level).has_value());
    provider.close();
}

TEST_CASE("a reply that lost its leading repeat still reaches the loaded station's protocol path", "[standalone-terminal][standalone-st08a]")
{
    Provider provider{};
    provider.create();
    REQUIRE(provider.replay->apply_profile(live_profile()) == mt::ModuleStatus::ok);
    REQUIRE(provider.module->start() == mt::ModuleStatus::ok);
    LiveHarness harness{provider};
    REQUIRE(provider.replay->fence_channel(station_context(1U, 0U, "CH1", 7102000U)) == mt::ModuleStatus::ok);

    const auto reply = render_cut_reply("NORTH", "BRAVO");
    const std::vector<std::int16_t> quiet(48000U);
    harness.feed(0U, reply);
    harness.feed(reply.size(), quiet);
    REQUIRE(harness.settle([&](const mt::AleStationRxActivity& activity) { return activity.through_frame == reply.size() + quiet.size(); }));
    harness.drain();

    // Where acquisition locks decides complete versus recovered; EITHER way
    // the loaded provider's opt-in delivers the reply to the protocol path
    // with its own flags, and the display mirrors them.
    REQUIRE(harness.protocol.size() == 1U);
    const auto& delivered = harness.protocol.front();
    CHECK(delivered.channel_generation == 1U);
    CHECK(delivered.frame.concluded);
    REQUIRE(delivered.frame.origin() != nullptr);
    CHECK(delivered.frame.origin()->view() == "BRAVO");
    REQUIRE(delivered.frame.destination() != nullptr);
    CHECK(delivered.frame.destination()->view() == "NORTH");
    bool displayed = false;
    for (const auto& seen : harness.observations)
    {
        if (std::string_view{seen.origin_address.data()} == "BRAVO")
        {
            displayed = true;
            const auto expected = delivered.frame.acquired_mid_chain ? mt::AleRxObservationKind::partial_frame : mt::AleRxObservationKind::call;
            CHECK(seen.kind == expected);
        }
    }
    CHECK(displayed);

    provider.close();
}

} // namespace
