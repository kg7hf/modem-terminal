/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace modem_app
{

// Transitional host metadata, not the versioned C module ABI. All views borrow
// immutable process-lifetime storage. No device, core or OS dependency belongs here.
enum class HostModuleAvailability : std::uint8_t
{
    not_integrated,
    built_in,
};

struct HostModeDescriptor
{
    std::string_view mode_id;
    std::string_view display_name;
    std::uint8_t legacy_mode_index{};
};

struct HostModuleDescriptor
{
    std::string_view family_id;
    std::string_view display_name;
    HostModuleAvailability availability{HostModuleAvailability::not_integrated};
    std::string_view binding_name;
    std::string_view description;
    std::span<const HostModeDescriptor> modes;
};

// Preserve the existing DTE wire tokens and index mapping while the legacy A
// adapter is in use. They describe host integration, not qualified modem modes.
// DteServiceConfiguration borrows the active descriptor mapping; it has no
// duplicate mode-selection table. Receive-profile keys are a separate identity.
inline constexpr std::array<std::string_view, 13U> modem_mode_tokens{
    "75S", "75L", "150S", "150L", "300S", "300L", "600S", "600L", "1200S", "1200L", "2400S", "2400L", "4800U",
};

inline constexpr std::uint8_t modem_default_mode_index = 6U;
static_assert(modem_mode_tokens.size() <= 256U);
static_assert(modem_mode_tokens[modem_default_mode_index] == "600S");

inline constexpr auto m110a_host_modes = []() constexpr noexcept
{
    std::array<HostModeDescriptor, modem_mode_tokens.size()> modes{};

    for (std::size_t index = 0U; index < modes.size(); ++index)
    {
        modes[index] = HostModeDescriptor{modem_mode_tokens[index], modem_mode_tokens[index], static_cast<std::uint8_t>(index)};
    }

    return modes;
}();

// Family IDs and family-scoped mode IDs are source-contract identities, not
// display labels, combo-box indices or assignments for the future binary ABI.
// built_in specifically means the existing legacy host, not a module API binding.
inline constexpr std::array<HostModuleDescriptor, 4U> host_module_catalog{{
    {"m110a", "M110A serial-tone", HostModuleAvailability::built_in, "Built-in legacy host; module API pending",
     "Existing M110A host engine. Listed modes mirror the legacy host; availability is not a conformance claim.", m110a_host_modes},
    {"m110b",
     "M110B high-rate",
     HostModuleAvailability::not_integrated,
     "Not integrated; no loadable module",
     "Core present; host streaming adapter and DLL integration are pending. Browsing does not switch the host engine.",
     {}},
    {"m110d",
     "M110D Appendix D",
     HostModuleAvailability::not_integrated,
     "Not integrated; no loadable module",
     "Core present; independent packaging also needs shared synchronization extraction. Browsing does not switch the host engine.",
     {}},
    {"m141ale",
     "M141 ALE",
     HostModuleAvailability::not_integrated,
     "Not integrated; no ALE session",
     "Core present; a separate ALE control contract and operational tab are planned. Browsing does not switch the host engine.",
     {}},
}};

} // namespace modem_app
