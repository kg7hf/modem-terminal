/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"
#include "shared/ale/receive_service.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace modem_app
{

// Host control/storage limits, not signal-path buffers or radio capabilities.
inline constexpr std::size_t ale_profile_max_channels = 32U;
inline constexpr std::size_t ale_profile_max_scan_lists = 16U;
inline constexpr std::size_t ale_profile_max_name_bytes = 127U;
inline constexpr std::size_t ale_profile_max_id_bytes = ale_channel_identity_capacity - 1U;
inline constexpr std::size_t ale_profile_max_binding_bytes = ale_input_identity_capacity - 1U;
inline constexpr std::size_t ale_profile_max_file_bytes = 64U * 1024U;
inline constexpr std::uint32_t ale_profile_max_dwell_ms = 60'000U;
inline constexpr std::uint64_t ale_profile_max_frequency_hz = 9'999'999'999ULL;

enum class AleChannelMode : std::uint8_t
{
    usb
};

struct AleChannelProfile
{
    std::string id{};
    std::string name{};
    // Positive integer Hz within the storage representation. Adapter-specific
    // frequency eligibility is checked separately before applying or tuning.
    std::uint64_t frequency_hz{};
    AleChannelMode mode{AleChannelMode::usb};
    bool receive_permitted{true};
    bool transmit_permitted{};
    friend bool operator==(const AleChannelProfile&, const AleChannelProfile&) = default;
};

struct AleScanListPolicy
{
    bool transmit_permitted{};
    bool sounding_permitted{};
    friend bool operator==(const AleScanListPolicy&, const AleScanListPolicy&) = default;
};

struct AleScanListProfile
{
    std::string id{};
    std::string name{};
    std::vector<std::string> channel_ids{}; // ordered references, not channel copies
    std::uint32_t dwell_ms{200U};
    std::optional<AleScanListPolicy> group_policy{}; // Absent for legacy lists.
    friend bool operator==(const AleScanListProfile&, const AleScanListProfile&) = default;
};

struct AleRadioOperatingPolicy
{
    std::optional<std::uint64_t> parked_vfo_b_hz{};
    // Read/write compatibility for the earlier v4 manual-tune preview only.
    // The standalone host ignores these fields and writes defaults on Apply.
    // Automatic tuner preparation is owned solely by Radio settings.
    bool use_tuner_for_tx{};
    std::uint32_t tune_hold_ms{5000U};
    friend bool operator==(const AleRadioOperatingPolicy&, const AleRadioOperatingPolicy&) = default;
};

// Owned host-only draft. Load/save allocate bounded strings/vectors and perform
// file I/O; never call them from an audio callback. These preferences do not
// connect devices, start input, or grant runtime permission to transmit.
struct AleStationProfile
{
    std::string name{};
    std::string own_address{};
    AleSourceKind source_kind{AleSourceKind::replay};
    std::string input_identity{};
    std::string radio_identity{};
    std::vector<AleChannelProfile> channels{};
    std::vector<AleScanListProfile> scan_lists{};
    std::string selected_scan_list_id{}; // empty means none
    std::string selected_channel_id{};   // empty means none
    // Declared recording frequency metadata is required in version 2,
    // optional in versions 3-6, and absent in version 1.
    std::optional<std::uint64_t> declared_frequency_hz{};
    std::optional<AleRadioOperatingPolicy> radio_policy{}; // Version 4; load/save has no device effects.
    std::optional<std::uint32_t> sounding_duration_s{}; // Version 5 or 6.
    std::optional<std::uint32_t> call_scan_duration_s{}; // Version 6; absent preserves the earlier format.
    friend bool operator==(const AleStationProfile&, const AleStationProfile&) = default;
};

[[nodiscard]] ::modem::common::Status validate_ale_station_profile(const AleStationProfile& profile) noexcept;
[[nodiscard]] ::modem::common::Result<AleStationProfile> load_ale_station_profile(const std::filesystem::path& path) noexcept;
[[nodiscard]] ::modem::common::Status save_ale_station_profile(const std::filesystem::path& path, const AleStationProfile& profile) noexcept;

} // namespace modem_app
