/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/host_records.hpp"

#include <cstdint>

namespace modem_app::terminal
{

enum class Resources : std::uint8_t
{
    none = 0,
    radio = 1,
    audio = 2,
    radio_and_audio = 3
};

struct ClaimIdentity
{
    SessionStamp session{};
    std::uint64_t id{};
    friend constexpr bool operator==(ClaimIdentity, ClaimIdentity) noexcept = default;
};

// Process-local, all-or-nothing radio/audio arbitration. Keep the move-only
// claim until the backend has destroyed its producer-owned instance.
class ResourceClaim
{
public:
    [[nodiscard]] static ModuleResult<ResourceClaim> acquire(SessionStamp session, Resources resources) noexcept;
    [[nodiscard]] static bool owns(ClaimIdentity claim, Resources resources) noexcept;
    [[nodiscard]] ClaimIdentity identity() const noexcept { return mIdentity; }

    ResourceClaim() noexcept = default;
    ResourceClaim(const ResourceClaim&) = delete;
    ResourceClaim& operator=(const ResourceClaim&) = delete;
    ResourceClaim(ResourceClaim&& other) noexcept;
    ResourceClaim& operator=(ResourceClaim&& other) noexcept;
    ~ResourceClaim() noexcept;

private:
    explicit ResourceClaim(ClaimIdentity identity) noexcept : mIdentity{identity} {}
    void release() noexcept;

    ClaimIdentity mIdentity{};
};

} // namespace modem_app::terminal
