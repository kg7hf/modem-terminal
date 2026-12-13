/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_format.hpp"

namespace modem_modules::capability
{

// The device-capability filter behind the Windows provider's format answers,
// kept free of OS types so fixtures prove it on every platform.
//
// A candidate is offered only when the ENDPOINT capability probe says the
// device itself supports it AND the transport gate accepts it. The probe is
// tri-state: a failed probe aborts the whole listing so the caller answers
// unavailable - a broken capability bridge never degrades into the permissive
// generic menu that software-converted acceptance would produce.

enum class ProbeAnswer : std::uint8_t
{
    supported,
    unsupported,
    failed
};

template <typename Probe, typename Gate, typename Emit>
[[nodiscard]] bool filter_supported(std::span<const modem_app::terminal::AudioFormat> candidates, Probe&& probe, Gate&& gate, Emit&& emit) noexcept
{
    for (const auto& candidate : candidates)
    {
        const ProbeAnswer answer = probe(candidate);

        if (answer == ProbeAnswer::failed)
        {
            return false; // the caller answers unavailable, never a generic list
        }

        if (answer == ProbeAnswer::supported && gate(candidate))
        {
            emit(candidate);
        }
    }

    return true;
}

} // namespace modem_modules::capability
