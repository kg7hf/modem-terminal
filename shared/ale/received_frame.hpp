/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace modem_app
{

enum class AleConclusion : std::uint8_t
{
    none,
    tis,
    twas,
    from
};

enum class AleCommandKind : std::uint8_t
{
    unknown,
    amd,
    lqa
};

struct AlePeerLqa
{
    bool report_requested{};
    std::optional<std::uint32_t> ber_code{};
    std::optional<std::uint32_t> sinad_db{};
    std::optional<std::uint32_t> multipath_ms{};
};

struct AleLocalQuality
{
    std::size_t mean_vote_disagreements{}; // mean non-unanimous votes out of 48 per accepted word
    std::size_t word_count{};
};

// Passive estimate from ALE tone-bank power relative to a recent quiet
// baseline. This is separate from decoder votes and peer-reported SINAD.
struct AleEstimatedSnr
{
    double db{};
    std::size_t signal_symbols{};
    std::size_t minimum_baseline_symbols{};
};

struct AleReceivedCommand
{
    static constexpr std::size_t text_capacity = 129U; // complete core element plus terminator
    AleCommandKind kind{};
    std::uint32_t raw_word{};
    bool valid{};
    std::array<char, text_capacity> text{};
    std::optional<AlePeerLqa> peer_lqa{};
};

struct AleReceivedFrameDetails
{
    static constexpr std::size_t raw_word_capacity = 128U;
    static constexpr std::size_t command_capacity = 20U; // core assembler element limit
    AleConclusion conclusion{};
    bool origin_complete{};
    bool destination_complete{};
    bool chain_broken{};
    bool truncated{};
    bool acquired_mid_chain{};
    bool invites_response{};
    bool group_call{};
    std::uint64_t first_sample{};
    std::array<std::uint32_t, raw_word_capacity> raw_words{};
    std::size_t raw_word_count{};
    std::size_t raw_words_omitted{};
    std::array<AleReceivedCommand, command_capacity> commands{};
    std::size_t command_count{};
    std::optional<AleLocalQuality> local_quality{};
    std::optional<AleEstimatedSnr> estimated_snr{};
};

} // namespace modem_app
