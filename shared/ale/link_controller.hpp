/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"
#include "modem/m141/link/link_station.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace modem_app
{

struct AleLinkChannelState
{
    std::uint64_t session{};
    std::uint64_t channel_generation{};
    bool live{};
    bool tx_enabled{};
    bool channel_tx_permitted{};
    bool radio_ready{};
    bool output_ready{};
    std::optional<std::uint64_t> confirmed_frequency_hz{};
    friend bool operator==(const AleLinkChannelState&, const AleLinkChannelState&) = default;
};

struct AleLinkTransmissionToken
{
    std::uint64_t session{};
    std::uint64_t channel_generation{};
    std::uint64_t sequence{};
    friend bool operator==(AleLinkTransmissionToken, AleLinkTransmissionToken) = default;
};

// Control-owner adapter. start() copies or borrows the frame until completion;
// it may not call back synchronously. A completion succeeds only after playback
// drains AND unkey succeeds. Partial start failures also require stop_and_drain.
// Failed cleanup retains ownership; do not destroy the adapter or controller.
// An optional preparation budget bounds time before PCM may start. It is a
// turnaround upper bound, not an extension of the peer's protocol deadline.
class AleLinkOutput
{
public:
    AleLinkOutput(const AleLinkOutput&) = delete;
    AleLinkOutput& operator=(const AleLinkOutput&) = delete;
    AleLinkOutput(AleLinkOutput&&) = delete;
    AleLinkOutput& operator=(AleLinkOutput&&) = delete;
    [[nodiscard]] virtual ::modem::common::Status start(AleLinkTransmissionToken token, const ::modem::m141::Ale2GFrame& frame, std::size_t scanning_words,
                                                        std::optional<std::uint32_t> preparation_budget_ms = {}) noexcept = 0;
    [[nodiscard]] virtual ::modem::common::Status stop_and_drain() noexcept = 0;

protected:
    AleLinkOutput() noexcept = default;
    ~AleLinkOutput() = default;
};

enum class AleLinkedMessageState : std::uint8_t
{
    idle, pending, cancelling, transmitted, failed, cancelled
};

struct AleLinkSnapshot
{
    ::modem::m141::Ale2GLinkState state{::modem::m141::Ale2GLinkState::idle};
    ::modem::m141::Ale2GLinkEvent protocol_event{};
    std::array<char, 16U> peer{};
    AleLinkChannelState channel{};
    std::optional<AleLinkTransmissionToken> pending_transmission{};
    std::optional<::modem::m141::Ale2GLqaReport> local_receive_quality{};
    std::optional<::modem::m141::Ale2GLqaReport> peer_report{};
    // Bumped once per FRESH acceptance of a peer report within an exchange:
    // the consumer binds a report to its exchange by watching this change,
    // never by the report's presence or value (two valid fresh reports may
    // be identical).
    std::uint64_t peer_report_revision{};
    ::modem::common::Status outcome{};
    ::modem::common::Status cleanup{};
    bool answer_enabled{};
    bool configured{};
    AleLinkedMessageState linked_message{AleLinkedMessageState::idle};
};

// Portable application policy around the existing, device-independent core FSM.
// Every method runs on ONE control owner; marshal decoded frames and output
// completions to it. No audio callback calls this object. The owner supplies a
// channel generation captured when samples were admitted, never the latest tune.
class AleLinkController
{
public:
    explicit AleLinkController(AleLinkOutput& output) noexcept;
    ~AleLinkController() noexcept;
    AleLinkController(const AleLinkController&) = delete;
    AleLinkController& operator=(const AleLinkController&) = delete;
    AleLinkController(AleLinkController&&) = delete;
    AleLinkController& operator=(AleLinkController&&) = delete;

    [[nodiscard]] ::modem::common::Status configure(std::string_view own_address, const ::modem::m141::Ale2GLinkTiming& timing = {}) noexcept;
    [[nodiscard]] ::modem::common::Status set_channel(const AleLinkChannelState& channel) noexcept;
    [[nodiscard]] ::modem::common::Status set_answer_enabled(bool enabled) noexcept;
    [[nodiscard]] ::modem::common::Status call(std::string_view peer, bool directed_lqa, std::uint32_t now_ms, const ::modem::m141::Ale2GLqaReport& local_report = {}) noexcept;
    // An individual call that also carries an AMD text message (A.5.7.2): the
    // core builds one message section, so it never asks for an LQA report too.
    // `text` is 1 to 90 characters of ASCII 0x20..0x5F, sent exactly as given:
    // anything else is refused, never converted or cut. A refusal changes no
    // state and starts no output. AMD pads a short last word with spaces.
    // A later linked state proves only that the handshake completed.
    [[nodiscard]] ::modem::common::Status call_with_message(std::string_view peer, std::string_view text, std::uint32_t now_ms) noexcept;
    // One ordinary AMD transmission on the established peer/channel.
    // Its local result settles through the checked, token-scoped output path.
    [[nodiscard]] ::modem::common::Status send_linked_message(std::string_view peer, std::string_view text) noexcept;
    [[nodiscard]] ::modem::common::Status on_frame(const ::modem::m141::Ale2GReceivedFrame& frame, std::uint64_t session, std::uint64_t channel_generation, std::uint32_t now_ms,
                                                   const ::modem::m141::Ale2GLqaReport& local_report = {}) noexcept;
    [[nodiscard]] ::modem::common::Status tick(std::uint32_t now_ms) noexcept;
    [[nodiscard]] ::modem::common::Status on_transmit_complete(AleLinkTransmissionToken token, ::modem::common::Status outcome, std::uint32_t now_ms) noexcept;
    // Sends the core's termination frame. stop() instead cancels locally and
    // disables TX/answer without claiming the peer heard a termination.
    [[nodiscard]] ::modem::common::Status terminate() noexcept;
    [[nodiscard]] ::modem::common::Status stop() noexcept;
    [[nodiscard]] AleLinkSnapshot snapshot() const noexcept;
    [[nodiscard]] bool can_destroy() const noexcept { return !mPending.has_value(); }

private:
    [[nodiscard]] ::modem::common::Status transmit_permission() const noexcept;
    [[nodiscard]] ::modem::common::Status consume(::modem::m141::Ale2GLinkEvent event) noexcept;
    [[nodiscard]] ::modem::common::Status fail(::modem::common::Status error) noexcept;
    void remember_peer() noexcept;

    AleLinkOutput& mOutput;
    ::modem::m141::Ale2GLinkStation mStation{};
    AleLinkChannelState mChannel{};
    std::optional<AleLinkTransmissionToken> mPending{};
    std::uint64_t mSequence{};
    std::array<char, 16U> mPeer{};
    std::optional<::modem::m141::Ale2GLqaReport> mLocalQuality{};
    std::optional<::modem::m141::Ale2GLqaReport> mPeerReport{};
    std::uint64_t mPeerReportRevision{};
    ::modem::m141::Ale2GLinkEvent mEvent{};
    ::modem::common::Status mOutcome{};
    ::modem::common::Status mCleanup{};
    bool mAnswerEnabled{};
    bool mConfigured{};
    AleLinkedMessageState mLinkedMessage{AleLinkedMessageState::idle};
};

} // namespace modem_app
