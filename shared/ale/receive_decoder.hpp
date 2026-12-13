/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/protocol_observation.hpp"
#include "shared/ale/receive_service.hpp"

#include "modem/m141/rx/reception_decoder.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace modem_app
{

// This header's positions are the station's; the core's decoder has its own.
// They carry the same two numbers.
[[nodiscard]] constexpr ::modem::m141::Ale2GSamplePosition to_core(AleSamplePosition position) noexcept
{
    return {position.segment, position.sample_index};
}

[[nodiscard]] constexpr AleSamplePosition from_core(::modem::m141::Ale2GSamplePosition position) noexcept
{
    return {position.segment, position.sample_index};
}

[[nodiscard]] constexpr std::optional<AleSamplePosition> from_core(std::optional<::modem::m141::Ale2GSamplePosition> position) noexcept
{
    return position ? std::optional{from_core(*position)} : std::optional<AleSamplePosition>{};
}

// The station's side of a reception. The core's decoder turns audio and accepted
// words into receptions (M141 reception_decoder.hpp); this adds what only this
// station holds: the receive epoch, the confirmed channel and its capture tag.
// It hands each reception to the protocol consumer first, then publishes the
// observation, in the order the station has always used. The observation's frame
// details are this station's own type (the module contract carries it without
// the core's headers), filled from the core's for each reception.
class AleReceptionBridge final : public ::modem::m141::Ale2GReceptionSink
{
public:
    AleReceptionBridge() noexcept = default;

    void bind(AleReceiveEpoch epoch, AleObservationSink& sink, AleProtocolFrameSink* protocol) noexcept;
    void set_confirmed_frequency(std::optional<std::uint64_t> frequency_hz) noexcept { mConfirmedFrequencyHz = frequency_hz; }
    void set_capture_channel(std::string_view identity, std::optional<std::uint64_t> frequency_hz, std::uint64_t tag) noexcept;

    [[nodiscard]] Status on_reception(const ::modem::m141::Ale2GReception& reception) noexcept override;
    [[nodiscard]] Status on_discontinuity(::modem::m141::Ale2GSamplePosition next) noexcept override;
    [[nodiscard]] bool accept_recovered_leading_repeat() const noexcept override;

private:
    [[nodiscard]] Status publish(AleObservationView observation) noexcept;

    AleObservationSink* mSink{};
    AleProtocolFrameSink* mProtocol{};
    AleReceiveEpoch mEpoch{};
    std::optional<std::uint64_t> mConfirmedFrequencyHz{};
    std::string_view mConfirmedChannelIdentity{};
    std::uint64_t mCaptureTag{};
    AleReceivedFrameDetails mDetails{};
};

// Processing-owner boundary between accepted words and typed observations.
// This object does not consume audio. Bind it to a sink that remains alive
// until all calls return. Its sample positions come from the calling source.
class AleReceiveFramer
{
public:
    AleReceiveFramer() noexcept = default;
    AleReceiveFramer(const AleReceiveFramer&) = delete;
    AleReceiveFramer& operator=(const AleReceiveFramer&) = delete;
    AleReceiveFramer(AleReceiveFramer&&) = delete;
    AleReceiveFramer& operator=(AleReceiveFramer&&) = delete;
    ~AleReceiveFramer() = default;

    void bind(AleReceiveEpoch epoch, AleObservationSink& sink, AleProtocolFrameSink* protocol = nullptr) noexcept;
    void accept_word(const ::modem::m141::Ale2GReceivedWord& word, AleSamplePosition position, bool include_snr = true) noexcept { mFramer.accept_word(word, to_core(position), include_snr); }
    void invalidate_snr_baseline() noexcept { mFramer.invalidate_snr_baseline(); }
    // Returns true after the silence flush of intact addressed AMD ending
    // in TIS. The accepted-word gap provides an alignment boundary hint.
    // Ordinary calls and soundings keep the tracker's existing miss budget.
    [[nodiscard]] bool advance(AleSamplePosition position) noexcept { return mFramer.advance(to_core(position)); }
    void flush() noexcept { mFramer.flush(); }
    void discontinuity(AleSamplePosition next_position) noexcept { mFramer.discontinuity(to_core(next_position)); }
    void set_confirmed_frequency(std::optional<std::uint64_t> frequency_hz) noexcept { mBridge.set_confirmed_frequency(frequency_hz); }
    void set_capture_channel(std::string_view identity, std::optional<std::uint64_t> frequency_hz, std::uint64_t tag) noexcept { mBridge.set_capture_channel(identity, frequency_hz, tag); }
    [[nodiscard]] Status status() const noexcept { return mFramer.status(); }
    // Segment zero never carries an accepted word: open() starts at one and
    // discontinuities only move forward.
    [[nodiscard]] std::optional<AleSamplePosition> last_accepted_word() const noexcept { return from_core(mFramer.last_accepted_word()); }

private:
    AleReceptionBridge mBridge{};
    ::modem::m141::Ale2GReceptionFramer mFramer{};
};

// One installed core receive stream per source. After open(), one processing
// owner feeds finite sample blocks, gap notifications, and EOF. The input
// adapter joins its processing owner before ending the sink's lifetime.
// Sample positions are exclusive source offsets through the fixed 8 ms
// processing block in which an accepted word was delivered by the receiver.
class AleReceiveDecoder final
{
public:
    static constexpr std::size_t maximum_input_samples = ::modem::m141::Ale2GReceptionDecoder::maximum_input_samples;
    static constexpr auto sample_rate_hz = ::modem::m141::Ale2GReceptionDecoder::sample_rate_hz;

    AleReceiveDecoder() noexcept = default;
    AleReceiveDecoder(const AleReceiveDecoder&) = delete;
    AleReceiveDecoder& operator=(const AleReceiveDecoder&) = delete;
    AleReceiveDecoder(AleReceiveDecoder&&) = delete;
    AleReceiveDecoder& operator=(AleReceiveDecoder&&) = delete;
    ~AleReceiveDecoder() = default;

    [[nodiscard]] Status open(AleReceiveEpoch epoch, AleObservationSink& sink, std::uint64_t segment = 1U, AleProtocolFrameSink* protocol = nullptr) noexcept;
    [[nodiscard]] Status process_audio(std::span<const float> samples) noexcept { return mDecoder.process_audio(samples); }
    [[nodiscard]] Status notify_gap(AleSamplePosition next_position) noexcept { return mDecoder.notify_gap(to_core(next_position)); }
    [[nodiscard]] Status finish() noexcept { return mDecoder.finish(); }
    // Processing owner only. Discards measurement state without resetting decode.
    void invalidate_snr_baseline() noexcept { mDecoder.invalidate_snr_baseline(); }
    // Per-channel noise baseline (processing owner only). Export first runs
    // any staged samples, so it judges the fully processed visit, then reads
    // its newest trusted quiet; import is arrival-only, after a fence and
    // before the first PCM; clear drops only the seed.
    [[nodiscard]] bool export_snr_baseline(::modem::m141::Ale2GToneSnrBaselineSeed& out) noexcept { return mDecoder.export_snr_baseline(out); }
    [[nodiscard]] bool import_snr_baseline(const ::modem::m141::Ale2GToneSnrBaselineSeed& seed) noexcept { return mDecoder.import_snr_baseline(seed); }
    void clear_snr_baseline_seed() noexcept { mDecoder.clear_snr_baseline_seed(); }
    void set_confirmed_frequency(std::optional<std::uint64_t> frequency_hz) noexcept { mBridge.set_confirmed_frequency(frequency_hz); }
    // The capture owner's immutable channel text remains valid through Stop.
    void set_capture_channel(std::string_view identity, std::optional<std::uint64_t> frequency_hz, std::uint64_t tag) noexcept { mBridge.set_capture_channel(identity, frequency_hz, tag); }
    [[nodiscard]] std::optional<AleSamplePosition> last_accepted_word() const noexcept { return from_core(mDecoder.last_accepted_word()); }

private:
    AleReceptionBridge mBridge{};
    ::modem::m141::Ale2GReceptionDecoder mDecoder{};
};

} // namespace modem_app
