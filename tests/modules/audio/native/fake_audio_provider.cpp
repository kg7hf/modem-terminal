/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fake_audio_backend.hpp"
#include "native_audio_module.hpp"
#include "platform/file_io.hpp"
#include "shared/ale/link_policy.hpp"
#include "shared/ale/receive_decoder.hpp"

#include "modem/m141/link/link_station.hpp"
#include "modem/m141/modulation/tone_synth.hpp"
#include "modem/m141/orderwire/ale_orderwire.hpp"
#include "modem/m141/profiles/ale_2g_profile.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <utility>
#include <vector>

namespace modem_modules
{
namespace
{

// Optional software peer for the controller integration test. Every response
// originates in the installed core's audio decoder and link station; no test
// injects received words/frames. Its bytes cross the same native capture ring
// as the independent recording fixture. This is never in the product module.
class SoftwarePeer final : private modem_app::AleObservationSink, private modem_app::AleProtocolFrameSink
{
public:
    [[nodiscard]] bool open(std::string_view address, std::uint16_t output_channels) noexcept
    {
        const auto* evidence = std::getenv("TERMINAL_ST07B_PEER_EVIDENCE");
        if (evidence == nullptr || evidence[0] == '\0')
        {
            return false;
        }
        mEvidence.open(evidence, std::ios::trunc);
        if (const auto* capture = std::getenv("TERMINAL_ST08_CAPTURE_PCM"); capture != nullptr && capture[0] == '1')
        {
            mOutgoingPcm.open(std::string{evidence} + ".out.pcm", std::ios::binary | std::ios::trunc);
            mIncomingPcm.open(std::string{evidence} + ".in.pcm", std::ios::binary | std::ios::trunc);
            if (!mOutgoingPcm || !mIncomingPcm)
            {
                return false;
            }
        }
        mOutputChannels = output_channels;
        mDecoder.reset(new (std::nothrow) modem_app::AleReceiveDecoder{});
        modem::m141::Ale2GLinkTiming timing{};
        timing.response_window_ms = 60000U;
        timing.acknowledgment_window_ms = 60000U;
        return mEvidence && mDecoder && mStation.configure(address, timing).is_ok() && mDecoder->open({1U, 1U}, *this, mSegment, this).is_ok();
    }

    [[nodiscard]] bool exchange(std::span<const std::byte> played_pcm, std::span<std::byte> captured_mono, const std::optional<modem_app::terminal::AudioPlaybackProgress>& output) noexcept
    {
        using namespace modem::m141;
        constexpr std::size_t block_frames = 480U;
        if (mFault || captured_mono.size() != block_frames * 2U || (!played_pcm.empty() && played_pcm.size() != block_frames * mOutputChannels * 2U))
        {
            return false;
        }
        mFrames += block_frames;
        mLatestOutput = output;
        std::array<float, block_frames> audio{};
        std::array<std::byte, block_frames * 2U> outgoing{};
        for (std::size_t i = 0U; !played_pcm.empty() && i < block_frames; ++i)
        {
            const auto offset = i * mOutputChannels * 2U;
            if (mOutputChannels == 2U && (played_pcm[offset] != played_pcm[offset + 2U] || played_pcm[offset + 1U] != played_pcm[offset + 3U]))
            {
                return false;
            }
            outgoing[i * 2U] = played_pcm[offset];
            outgoing[i * 2U + 1U] = played_pcm[offset + 1U];
            const auto packed = static_cast<std::uint16_t>(std::to_integer<unsigned>(outgoing[i * 2U]) | (std::to_integer<unsigned>(outgoing[i * 2U + 1U]) << 8U));
            audio[i] = static_cast<float>(std::bit_cast<std::int16_t>(packed)) / 32768.0F;
        }
        record(mOutgoingPcm, outgoing);
        std::fill(captured_mono.begin(), captured_mono.end(), std::byte{});
        if (mResponsePosition < mResponse.size())
        {
            const auto count = std::min(block_frames, mResponse.size() - mResponsePosition);
            for (std::size_t i = 0U; i < count; ++i)
            {
                const auto scaled = std::clamp(mResponse[mResponsePosition + i] * 32768.0F, -32768.0F, 32767.0F);
                const auto packed = std::bit_cast<std::uint16_t>(static_cast<std::int16_t>(scaled));
                captured_mono[i * 2U] = static_cast<std::byte>(packed & 0xFFU);
                captured_mono[i * 2U + 1U] = static_cast<std::byte>(packed >> 8U);
            }
            mResponsePosition += count;
            mResponseDelivered = mResponsePosition == mResponse.size();
            record(mIncomingPcm, captured_mono);
            return true;
        }
        record(mIncomingPcm, captured_mono);
        if (!mDecoder->process_audio(audio).is_ok())
        {
            return false;
        }
        if (mConclusion)
        {
            note(*mConclusion == modem_app::AleConclusion::twas ? "decoded-twas" : "decoded-tis");
            mPendingConclusion = std::exchange(mConclusion, std::nullopt);
        }
        if (const auto received = std::exchange(mLinkedAmd, std::nullopt); received && mEvidenceLines < 32U)
        {
            mEvidence << "observed-linked-amd|" << received->origin.data() << '|' << received->destination.data() << '|' << received->command.text.data() << '|'
                      << (received->recovered ? "recovered" : "whole") << '|' << (received->partial ? "partial" : "complete") << '|'
                      << (received->command.valid ? "valid" : "unconfirmed") << "|\n";
            mEvidence.flush();
            ++mEvidenceLines;
        }
        const bool signal = std::ranges::any_of(played_pcm, [](std::byte sample) { return sample != std::byte{}; });
        mQuietFrames = signal ? 0U : mQuietFrames + block_frames;
        // Ordinary manual operator pacing, beyond the receiver's three failed
        // locked-word slots. Never reset the receiver between remote bursts.
        constexpr auto operator_quiet_frames = 4U * ale_redundant_word_ms * 48U;
        if (mPendingConclusion && mQuietFrames > operator_quiet_frames)
        {
            note(*mPendingConclusion == modem_app::AleConclusion::twas ? "closed-twas" : "closed-tis");
            mPendingConclusion.reset();
        }
        for (std::size_t i = 0U; i < mFrameCount; ++i)
        {
            const auto& received = mReceived[i];
            if (received.frame.acquired_mid_chain && !modem_app::recovered_ale_reply_matches(received.frame, mStation.own_address(), mStation.peer(), mStation.state()))
            {
                if (mEvidenceLines < 32U)
                {
                    mEvidence << "rejected-recovered phase=" << static_cast<unsigned>(mStation.state()) << " concluded=" << received.frame.concluded << " group=" << received.frame.group_call
                              << " aqc=" << received.frame.aqc << " overflow=" << static_cast<unsigned>(received.frame.overflow_elements) << '\n';
                    ++mEvidenceLines;
                    for (const auto& element : received.frame.view())
                    {
                        if (mEvidenceLines == 32U)
                        {
                            break;
                        }
                        mEvidence << "element type=" << static_cast<unsigned>(element.type) << " text=" << element.view() << " complete=" << element.complete() << " broken=" << element.chain_broken
                                  << " truncated=" << element.truncated << '\n';
                        ++mEvidenceLines;
                    }
                    mEvidence.flush();
                }
                continue;
            }
            // Sol's frozen evidence grammar: decoded-amd|origin|destination|text|
            // - the pipes bound the text so the protocol pad survives reading.
            // Only an ACTUAL completed valid command from an accepted frame
            // logs; a rejected recovery or a broken chain never reaches here.
            for (const auto& element : received.frame.view())
            {
                if (element.type == Ale2GWordType::cmd && ale_is_amd_character(ale_word_character(element.lead_word, 0U)) && received.frame.origin() != nullptr &&
                    received.frame.destination() != nullptr && element.complete() && ale_amd_text_valid(element.view()) && mEvidenceLines < 32U)
                {
                    mEvidence << "decoded-amd|" << received.frame.origin()->view() << '|' << received.frame.destination()->view() << '|' << element.view() << "|\n";
                    mEvidence.flush();
                    ++mEvidenceLines;
                }
            }
            if (received.quality)
            {
                mStation.set_lqa_report({.ber = ale_lqa_ber_code_for_votes(received.quality->mean_vote_disagreements)});
            }
            const auto before = mStation.state();
            const auto event = mStation.on_frame(received.frame, milliseconds(received.end.sample_index));
            if (before == Ale2GLinkState::idle && mStation.state() != before)
            {
                note("incoming-call");
            }
            if (before == Ale2GLinkState::linked && mStation.state() == Ale2GLinkState::idle)
            {
                note("unlinked");
            }
            if (!handle(event))
            {
                return false;
            }
        }
        mFrameCount = 0U;
        return !mFault && handle(mStation.on_tick(milliseconds(mFrames)));
    }

    void capture_delivered() noexcept
    {
        if (mResponseDelivered)
        {
            // The peer actually skipped receive while transmitting. Advance
            // only the receive segment; the live protocol FSM survives intact.
            mResponseDelivered = false;
            mFault = !handle(mStation.on_transmit_complete(milliseconds(mFrames))) || !mDecoder->notify_gap({++mSegment, mFrames}).is_ok();
            note("own-tx-receive-gap");
        }
    }

private:
    [[nodiscard]] bool accept_recovered_leading_repeat() const noexcept override { return true; }

    [[nodiscard]] modem_app::Status publish(modem_app::AleReceiveEpoch, const modem_app::AleObservationView& observation) noexcept override
    {
        // Callback copies only; evidence I/O runs after decoder delivery.
        if (observation.frame && observation.origin_address == "NORTH" &&
            (observation.frame->conclusion == modem_app::AleConclusion::twas || observation.frame->conclusion == modem_app::AleConclusion::tis))
        {
            mConclusion = observation.frame->conclusion;
        }
        if (observation.frame && mStation.state() == modem::m141::Ale2GLinkState::linked && observation.origin_address == mStation.peer() &&
            observation.destination_address == mStation.own_address())
        {
            const auto& frame = *observation.frame;
            if (frame.conclusion == modem_app::AleConclusion::tis && frame.origin_complete && frame.destination_complete && !frame.chain_broken && !frame.truncated &&
                !frame.group_call && frame.command_count == 1U && frame.commands.front().kind == modem_app::AleCommandKind::amd)
            {
                mLinkedAmd.emplace();
                std::ranges::copy(observation.origin_address, mLinkedAmd->origin.begin());
                std::ranges::copy(observation.destination_address, mLinkedAmd->destination.begin());
                mLinkedAmd->command = frame.commands.front();
                mLinkedAmd->recovered = frame.acquired_mid_chain;
                mLinkedAmd->partial = observation.kind == modem_app::AleObservationKind::partial_frame;
            }
        }
        return modem_app::Status::success();
    }

    void on_protocol_frame(const modem::m141::Ale2GReceivedFrame& frame, modem_app::AleReceiveEpoch, modem_app::AleSamplePosition end, std::uint64_t,
                           std::optional<modem_app::AleLocalQuality> quality) noexcept override
    {
        if (mFrameCount == mReceived.size())
        {
            mFault = true;
            return;
        }
        mReceived[mFrameCount++] = {frame, end, quality};
    }

    [[nodiscard]] bool handle(modem::m141::Ale2GLinkEvent event)
    {
        using namespace modem::m141;
        if (event.action == Ale2GLinkAction::linked)
        {
            note("linked");
        }
        else if (event.action == Ale2GLinkAction::aborted)
        {
            note("link-failed");
        }
        if (event.action != Ale2GLinkAction::transmit)
        {
            return true;
        }
        note("response-transmit");
        if (mLatestOutput && mEvidenceLines < 32U)
        {
            mEvidence << "response-request frame=" << mFrames << " output-phase=" << static_cast<unsigned>(mLatestOutput->phase) << " played=" << mLatestOutput->played_frames
                      << " submitted=" << mLatestOutput->submitted_frames << '\n';
            mEvidence.flush();
            ++mEvidenceLines;
        }
        const auto& frame = mStation.outgoing();
        std::vector<std::uint8_t> symbols(frame.symbol_count());
        const auto encoded = ale_encode_frame(frame, symbols);
        if (!encoded)
        {
            return false;
        }
        // Same ordinary encoder/renderer as production, no carrier, noise,
        // acquisition resets or artificial preamble added to the waveform.
        mResponse.assign(encoded.value() * ale_samples_per_symbol, 0.0F);
        mResponsePosition = 0U;
        return static_cast<bool>(ale_render_symbols(std::span{symbols}.first(encoded.value()), ale_default_amplitude, mResponse));
    }

    static std::uint32_t milliseconds(std::uint64_t frames) noexcept { return static_cast<std::uint32_t>(frames / 48U); }
    static void record(std::ofstream& stream, std::span<const std::byte> pcm)
    {
        if (stream.is_open())
        {
            stream.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(pcm.size()));
            stream.flush();
        }
    }
    void note(std::string_view event)
    {
        if (mEvidenceLines < 32U)
        {
            mEvidence << event << '\n';
            mEvidence.flush();
            ++mEvidenceLines;
        }
    }
    struct Received
    {
        modem::m141::Ale2GReceivedFrame frame;
        modem_app::AleSamplePosition end;
        std::optional<modem_app::AleLocalQuality> quality;
    };
    struct LinkedAmdObservation
    {
        modem_app::AleAddressText origin{};
        modem_app::AleAddressText destination{};
        modem_app::AleReceivedCommand command{};
        bool recovered{};
        bool partial{};
    };
    std::optional<LinkedAmdObservation> mLinkedAmd{};
    std::ofstream mEvidence{}, mOutgoingPcm{}, mIncomingPcm{};
    std::uint64_t mFrames{}, mSegment{1U}, mQuietFrames{};
    unsigned mEvidenceLines{};
    std::unique_ptr<modem_app::AleReceiveDecoder> mDecoder{};
    modem::m141::Ale2GLinkStation mStation{};
    std::array<Received, 4U> mReceived{};
    std::size_t mFrameCount{};
    std::optional<modem_app::AleConclusion> mConclusion{}, mPendingConclusion{};
    std::optional<modem_app::terminal::AudioPlaybackProgress> mLatestOutput{};
    std::vector<float> mResponse{};
    std::size_t mResponsePosition{};
    bool mResponseDelivered{}, mFault{};
    std::uint16_t mOutputChannels{1U};
};

// The fake backend lives in a base constructed before - and destroyed after -
// the lifecycle, exactly as the platform composition orders the real backend.
struct FakeBackendHolder
{
    FakeAudioBackend backend{};
};

// V1-01 seams: a trigger file exists.
[[nodiscard]] bool trigger_present(const char* path) noexcept
{
    std::error_code error;
    return path != nullptr && path[0] != '\0' && std::filesystem::is_regular_file(path, error);
}

// The trigger file holds a count; one is consumed per call while it is above zero.
[[nodiscard]] bool consume_count(const char* path) noexcept
{
    if (!trigger_present(path))
    {
        return false;
    }
    unsigned count = 0U;
    if (std::FILE* file = std::fopen(path, "rb"); file != nullptr)
    {
        if (std::fscanf(file, "%u", &count) != 1)
        {
            count = 0U;
        }
        static_cast<void>(std::fclose(file));
    }
    if (count == 0U)
    {
        return false;
    }
    if (std::FILE* file = std::fopen(path, "wb"); file != nullptr)
    {
        static_cast<void>(std::fprintf(file, "%u", count - 1U));
        static_cast<void>(std::fclose(file));
    }
    return true;
}

// The loaded, test-only provider is SELF-PUMPING so host and registry tests
// can observe real semantics through the public contract alone: each capture
// call first produces one deterministic source block, and a finished
// playback operation is pumped through to actual device completion. The
// lifecycle semantics themselves are the shared NativeAudioModule code.
class FakeNativeAudioModule final : private FakeBackendHolder, public NativeAudioModule
{
public:
    explicit FakeNativeAudioModule(std::span<const modem_app::terminal::ModuleActivityPublication> supervision) noexcept
        : NativeAudioModule{backend, supervision} {}

    [[nodiscard]] modem_app::terminal::ModuleStatus start() noexcept override
    {
        using namespace modem_app::terminal;
        // V1-01 test seams, each a trigger file named by the environment: a
        // device that is absent for the next N opens (the file holds N), and
        // a playback endpoint that will not open while the file exists.
        if (consume_count(std::getenv("TERMINAL_V101_OPEN_FAILURES")))
        {
            return ModuleStatus::unavailable;
        }
        const auto started = NativeAudioModule::start();
        if (started != ModuleStatus::ok)
        {
            return started;
        }
        if (trigger_present(std::getenv("TERMINAL_V101_PLAYBACK_ABSENT")) && native_snapshot().actual_playback)
        {
            return ModuleStatus::unavailable; // the opened capture awaits the checked Stop
        }
        mCaptureLoss = std::getenv("TERMINAL_V101_CAPTURE_LOSS") == nullptr ? std::filesystem::path{} : std::filesystem::path{std::getenv("TERMINAL_V101_CAPTURE_LOSS")};
        // A stalled device (buffers stop coming back, no error) ends with the
        // reopen: the stream that starts now delivers again.
        mCaptureStall = std::getenv("TERMINAL_V101_CAPTURE_STALL") == nullptr ? std::filesystem::path{} : std::filesystem::path{std::getenv("TERMINAL_V101_CAPTURE_STALL")};
        if (!mCaptureStall.empty())
        {
            std::error_code error;
            static_cast<void>(std::filesystem::remove(mCaptureStall, error));
        }
        const auto* gap_trigger = std::getenv("TERMINAL_ST07B_CAPTURE_GAP_TRIGGER");
        mGapTrigger = gap_trigger == nullptr ? std::filesystem::path{} : std::filesystem::path{gap_trigger};
        const auto* backlog = std::getenv("TERMINAL_ST07B_CAPTURE_BACKLOG");
        mBacklog = backlog != nullptr && backlog[0] == '1';
        mBacklogReads = 0U;
        if (mBacklog)
        {
            return ModuleStatus::ok;
        }
        const auto* peer = std::getenv("TERMINAL_ST07B_SOFTWARE_PEER");
        if (peer != nullptr && peer[0] != '\0')
        {
            const auto endpoints = native_snapshot();
            const auto stereo = canonical_format(file_audio_rate_hz, AudioEncoding::signed_pcm, 16U, 16U, 2U);
            if (input_snapshot().actual_format != replay_pcm16_format || !endpoints.actual_playback ||
                (endpoints.actual_playback->format != replay_pcm16_format && endpoints.actual_playback->format != stereo))
            {
                return ModuleStatus::unsupported;
            }
            mPeer.reset(new (std::nothrow) SoftwarePeer{});
            mNextCapture = std::chrono::steady_clock::now();
            return mPeer && mPeer->open(peer, endpoints.actual_playback->format.channels) ? ModuleStatus::ok : ModuleStatus::failed;
        }
        const auto* fixture = std::getenv("TERMINAL_ST07B_CAPTURE_WAV");
        if (fixture != nullptr && input_snapshot().actual_format == replay_pcm16_format)
        {
            const auto opened = mFixture.open_mono_wav(fixture, file_audio_rate_hz);
            if (!opened)
            {
                return ModuleStatus::failed;
            }
            mScripted = true;
            const auto* paced = std::getenv("TERMINAL_ST07B_PACED_CAPTURE_WAV");
            if (paced != nullptr && paced[0] == '1')
            {
                // Keep the existing fast manual test pump by default.
                // The live controller case needs time between WAV blocks
                // for its separate capture and ALE workers.
                mPacedWav = true;
                mNextCapture = std::chrono::steady_clock::now();
            }
        }
        return ModuleStatus::ok;
    }

    // V1-01 seam: the next N hardware level restorations fail (the file holds N).
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioHardwareLevel> set_hardware_level(
        modem_app::terminal::AudioDirection direction, modem_app::terminal::AudioLevelUnit unit, double value) noexcept override
    {
        if (consume_count(std::getenv("TERMINAL_V101_LEVEL_FAILURES")))
        {
            return std::unexpected(modem_app::terminal::ModuleStatus::failed);
        }
        return NativeAudioModule::set_hardware_level(direction, unit, value);
    }

    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioCaptureResult> capture(std::span<std::byte> output) noexcept override
    {
        if (mBacklog)
        {
            // Two scheduling stalls, each filling the real eight-block ring
            // beyond capacity. Reads drain existing events without producing
            // another block; after the bursts the source returns Pending.
            if (mBacklogReads == 0U || mBacklogReads == 9U)
            {
                if (!backend.pump_capture(12U).is_ok())
                {
                    return std::unexpected(modem_app::terminal::ModuleStatus::failed);
                }
            }
            if (mBacklogReads < 18U)
            {
                ++mBacklogReads;
            }
            return NativeAudioModule::capture(output);
        }
        if (trigger_present(mCaptureStall.empty() ? nullptr : mCaptureStall.string().c_str()))
        {
            return NativeAudioModule::capture(output); // nothing new arrives: Pending
        }
        if (!mCaptureLoss.empty())
        {
            // V1-01 seam: the capture is lost once, as a device that stops
            // returning buffers; the trigger is consumed so a reopen works.
            std::error_code error;
            if (std::filesystem::remove(mCaptureLoss, error))
            {
                return std::unexpected(modem_app::terminal::ModuleStatus::failed);
            }
        }
        // Deterministic self-pump; when the stream is not running the pump
        // refuses and the base answers truthfully.
        std::array<std::byte, modem_app::terminal::file_audio_rate_hz / 50U> payload{};
        if (mPeer || mPacedWav)
        {
            // Extra drain reads see Pending until the next producer period.
            const auto now = std::chrono::steady_clock::now();
            if (now < mNextCapture)
            {
                return NativeAudioModule::capture(output);
            }
            mNextCapture += std::chrono::milliseconds{10};
            if (mPacedWav)
            {
                // A recording waits for a late reader. Only the blocks of the
                // last 20 ms are made up back to back: at most four at once,
                // which the ALE worker's own four-block queue holds. Without
                // this bound a host that stood still for 120 ms was handed
                // twelve blocks in one turn, and the two-slot subscriber queue
                // dropped some: a capture gap that the recording does not hold
                // and that the case which plays it is not about. A gap is
                // made on purpose by the gap trigger and the backlog seam.
                mNextCapture = std::max(mNextCapture, now - std::chrono::milliseconds{20});
            }
        }
        if (!mGapTrigger.empty())
        {
            std::error_code error;
            if (std::filesystem::is_regular_file(mGapTrigger, error))
            {
                // One scheduling burst overflows the actual eight-block ring.
                // Ordinary production continues on the same source afterward.
                mGapTrigger.clear();
                if (!backend.pump_capture(12U).is_ok())
                {
                    return std::unexpected(modem_app::terminal::ModuleStatus::failed);
                }
            }
        }
        if (mPeer)
        {
            std::span<const std::byte> played{};
            auto output_progress = mLastOutput;
            if (mPlaybackToken)
            {
                const auto progress = NativeAudioModule::playback_progress(*mPlaybackToken);
                if (progress)
                {
                    output_progress = *progress;
                }
                if (!progress || progress->phase == modem_app::terminal::AudioPlaybackPhase::played || progress->phase == modem_app::terminal::AudioPlaybackPhase::cancelled)
                {
                    mPlaybackToken.reset();
                }
                else if (backend.pump_output(NativeAudioEndpoint::playback).is_ok())
                {
                    played = backend.last_playback_block();
                    if (const auto updated = NativeAudioModule::playback_progress(*mPlaybackToken))
                    {
                        output_progress = *updated;
                    }
                }
            }
            mLastOutput = output_progress;
            if (!mPeer->exchange(played, payload, output_progress))
            {
                return std::unexpected(modem_app::terminal::ModuleStatus::failed);
            }
        }
        else if (mScripted && !mFixtureEnded)
        {
            const auto read = mFixture.read_mono_wav_pcm16(payload);
            if (!read)
            {
                return std::unexpected(modem_app::terminal::ModuleStatus::failed);
            }
            mFixtureEnded = read.value() < payload.size() / 2U;
        }
        const auto pumped = backend.pump_capture(1U, (mScripted || mPeer) ? std::span<const std::byte>{payload} : std::span<const std::byte>{});
        if (mPeer)
        {
            if (!pumped.is_ok())
            {
                return std::unexpected(modem_app::terminal::ModuleStatus::failed);
            }
            mPeer->capture_delivered();
        }
        return NativeAudioModule::capture(output);
    }

    [[nodiscard]] modem_app::terminal::ModuleStatus begin_playback(modem_app::terminal::AudioPlaybackToken token) noexcept override
    {
        const auto begun = NativeAudioModule::begin_playback(token);
        if (begun == modem_app::terminal::ModuleStatus::ok && mPeer && token.stream == native_snapshot().playback_stream)
        {
            mPlaybackToken = token;
        }
        return begun;
    }

    [[nodiscard]] modem_app::terminal::ModuleStatus finish_playback(modem_app::terminal::AudioPlaybackToken token, std::uint64_t end_frame) noexcept override
    {
        const auto finished = NativeAudioModule::finish_playback(token, end_frame);

        if (finished == modem_app::terminal::ModuleStatus::ok && !mPeer)
        {
            // Pump the finished operation through to ACTUAL completion, so
            // played progress and grant retirement are observable from the
            // loaded library without a backend handle.
            for (unsigned block = 0U; block < 2U * 8U; ++block)
            {
                const bool playback_pumped = backend.pump_output(NativeAudioEndpoint::playback).is_ok();
                const bool monitor_pumped = backend.pump_output(NativeAudioEndpoint::monitor).is_ok();

                const auto progress = NativeAudioModule::playback_progress(token);
                if ((!playback_pumped && !monitor_pumped) || (progress && progress->phase == modem_app::terminal::AudioPlaybackPhase::played))
                {
                    break;
                }
            }
        }

        return finished;
    }

private:
    modem_app::VectorFileSource mFixture{};
    std::unique_ptr<SoftwarePeer> mPeer{};
    std::optional<modem_app::terminal::AudioPlaybackToken> mPlaybackToken{};
    std::optional<modem_app::terminal::AudioPlaybackProgress> mLastOutput{};
    std::chrono::steady_clock::time_point mNextCapture{};
    std::filesystem::path mGapTrigger{};
    std::filesystem::path mCaptureLoss{};
    std::filesystem::path mCaptureStall{};
    bool mPacedWav{};
    unsigned mBacklogReads{};
    bool mBacklog{};
    bool mScripted{};
    bool mFixtureEnded{};
};

} // namespace
} // namespace modem_modules

// Test-only provider: the same lifecycle code as the native library over the
// deterministic fake endpoints ("fake-input", "fake-input-b", "fake-output",
// "fake-output-b"). The coordinated factory is the sole export and stays
// inert; no physical device is ever enumerated or opened.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_modules::FakeNativeAudioModule{context.supervision};
}
