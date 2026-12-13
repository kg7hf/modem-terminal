/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/receive_service.hpp"
#include "modem/m141/rx/frame_assembler.hpp"

namespace modem_app
{

struct AleProtocolObservation
{
    ::modem::m141::Ale2GReceivedFrame frame{};
    AleReceiveEpoch epoch{};
    AleSamplePosition reception_end{};
    std::uint64_t channel_generation{};
    std::optional<AleLocalQuality> local_quality{};
    std::chrono::steady_clock::time_point observed_at{};
};

class AleProtocolFrameSink
{
public:
    AleProtocolFrameSink(const AleProtocolFrameSink&) = delete;
    AleProtocolFrameSink& operator=(const AleProtocolFrameSink&) = delete;
    AleProtocolFrameSink(AleProtocolFrameSink&&) = delete;
    AleProtocolFrameSink& operator=(AleProtocolFrameSink&&) = delete;

    // The processing owner lends a complete assembled frame only for this
    // call. Consumers must either accept a bounded copy or count a drop.
    virtual void on_protocol_frame(const ::modem::m141::Ale2GReceivedFrame& frame, AleReceiveEpoch epoch, AleSamplePosition end, std::uint64_t channel_generation,
                                   std::optional<AleLocalQuality> quality) noexcept = 0;

    // A concluded, intact addressed frame acquired mid-chain may reach an
    // opted-in sink with its original flags. The consumer must validate the
    // current exchange, identities and frame shape before treating it as a reply.
    // Display completeness still uses the original frame flags.
    [[nodiscard]] virtual bool accept_recovered_leading_repeat() const noexcept { return false; }

protected:
    AleProtocolFrameSink() noexcept = default;
    ~AleProtocolFrameSink() = default;
};

} // namespace modem_app
