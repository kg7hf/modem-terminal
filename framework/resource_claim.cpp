/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "resource_claim.hpp"

#include "identity.hpp"

#include <array>
#include <cstddef>
#include <mutex>
#include <new>
#include <utility>

namespace modem_app::terminal
{
namespace
{

struct Claims
{
    std::mutex mutex;
    std::array<ClaimIdentity, 2U> owners{};
};

Claims& claims() noexcept
{
    // A registry can be destroyed during static teardown, after its first
    // claim. Keep arbitration storage and its mutex alive through exit.
    alignas(Claims) static std::array<std::byte, sizeof(Claims)> storage{};
    static auto* const authority = new (storage.data()) Claims{};
    return *authority;
}

bool includes(Resources resources, std::size_t index) noexcept
{
    return (static_cast<unsigned>(resources) & (1U << index)) != 0U;
}

} // namespace

ModuleResult<ResourceClaim> ResourceClaim::acquire(SessionStamp session, Resources resources) noexcept
{
    if (resources == Resources::none)
    {
        return ResourceClaim{};
    }
    if (resources > Resources::radio_and_audio || session.session == 0U || session.generation == 0U)
    {
        return std::unexpected(ModuleStatus::invalid);
    }

    auto& authority = claims();
    const std::lock_guard lock{authority.mutex};
    for (std::size_t index = 0U; index < authority.owners.size(); ++index)
    {
        if (includes(resources, index) && authority.owners[index].id != 0U)
        {
            return std::unexpected(ModuleStatus::busy);
        }
    }

    const ClaimIdentity identity{session, detail::issue_identity()};
    if (identity.id == 0U)
    {
        return std::unexpected(ModuleStatus::unavailable);
    }
    for (std::size_t index = 0U; index < authority.owners.size(); ++index)
    {
        if (includes(resources, index))
        {
            authority.owners[index] = identity;
        }
    }
    return ResourceClaim{identity};
}

bool ResourceClaim::owns(ClaimIdentity claim, Resources resources) noexcept
{
    if (claim.id == 0U || resources == Resources::none || resources > Resources::radio_and_audio)
    {
        return false;
    }
    auto& authority = claims();
    const std::lock_guard lock{authority.mutex};
    for (std::size_t index = 0U; index < authority.owners.size(); ++index)
    {
        if (includes(resources, index) && authority.owners[index] != claim)
        {
            return false;
        }
    }
    return true;
}

ResourceClaim::ResourceClaim(ResourceClaim&& other) noexcept : mIdentity{std::exchange(other.mIdentity, {})} {}

ResourceClaim& ResourceClaim::operator=(ResourceClaim&& other) noexcept
{
    if (this != &other)
    {
        release();
        mIdentity = std::exchange(other.mIdentity, {});
    }
    return *this;
}

ResourceClaim::~ResourceClaim() noexcept
{
    release();
}

void ResourceClaim::release() noexcept
{
    if (mIdentity.id == 0U)
    {
        return;
    }
    auto& authority = claims();
    const std::lock_guard lock{authority.mutex};
    for (auto& owner : authority.owners)
    {
        if (owner == mIdentity)
        {
            owner = {};
        }
    }
    mIdentity = {};
}

} // namespace modem_app::terminal
