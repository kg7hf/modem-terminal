/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST07B device-capability correction: the format menu lists what the
// SELECTED DEVICE supports, never the generic candidate matrix that the
// permissive shared-engine acceptance would produce. The filter is proven
// with injected probes; no test touches a device or COM.
#include "capability_filter.hpp"

#if defined(_WIN32)
#include "winmm_endpoint_probe.hpp"
#endif

#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace
{

using modem_app::terminal::AudioEncoding;
using modem_app::terminal::AudioFormat;
using modem_modules::canonical_format;
namespace capability = modem_modules::capability;

[[nodiscard]] std::vector<AudioFormat> generic_candidates()
{
    std::vector<AudioFormat> candidates{};

    for (const auto rate : {8000U, 44100U, 48000U})
    {
        for (std::uint8_t channels = 1U; channels <= 2U; ++channels)
        {
            candidates.push_back(canonical_format(rate, AudioEncoding::signed_pcm, 16U, 16U, channels));
            candidates.push_back(canonical_format(rate, AudioEncoding::ieee_float, 32U, 32U, channels));
        }
    }

    return candidates;
}

TEST_CASE("the format menu is the device's answer, not the generic matrix", "[standalone-terminal][standalone-st07b]")
{
    const auto candidates = generic_candidates();
    const auto device_48k_pcm16_stereo = canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U);
    const auto device_48k_float_mono = canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 1U);

    // The endpoint supports exactly two shapes; the transport accepts all.
    std::vector<AudioFormat> listed{};
    const bool probed = capability::filter_supported(
        candidates, [&](const AudioFormat& candidate) noexcept
        { return candidate == device_48k_pcm16_stereo || candidate == device_48k_float_mono ? capability::ProbeAnswer::supported : capability::ProbeAnswer::unsupported; },
        [](const AudioFormat&) noexcept { return true; }, [&](const AudioFormat& candidate) noexcept { listed.push_back(candidate); });

    REQUIRE(probed);
    REQUIRE(listed.size() == 2U); // exactly the device's formats
    CHECK(listed[0] == device_48k_float_mono);
    CHECK(listed[1] == device_48k_pcm16_stereo);

    for (const auto& format : listed)
    {
        CHECK(format.sample_rate_hz == 48000U); // no 8 kHz ghost entries
    }
}

TEST_CASE("the transport gate intersects the endpoint answer", "[standalone-terminal][standalone-st07b]")
{
    const auto candidates = generic_candidates();
    const auto endpoint_format = canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U);

    // The endpoint supports it but the transport refuses: nothing is listed.
    std::vector<AudioFormat> listed{};
    const bool probed = capability::filter_supported(
        candidates, [&](const AudioFormat& candidate) noexcept { return candidate == endpoint_format ? capability::ProbeAnswer::supported : capability::ProbeAnswer::unsupported; },
        [](const AudioFormat&) noexcept { return false; }, [&](const AudioFormat& candidate) noexcept { listed.push_back(candidate); });

    REQUIRE(probed);
    CHECK(listed.empty());
}

TEST_CASE("a broken capability probe never degrades into the generic menu", "[standalone-terminal][standalone-st07b]")
{
    const auto candidates = generic_candidates();

    std::vector<AudioFormat> listed{};
    const bool probed = capability::filter_supported(
        candidates, [](const AudioFormat&) noexcept { return capability::ProbeAnswer::failed; }, [](const AudioFormat&) noexcept { return true; },
        [&](const AudioFormat& candidate) noexcept { listed.push_back(candidate); });

    CHECK_FALSE(probed); // the caller answers unavailable
    CHECK(listed.empty());

    // A probe that fails midway aborts too: nothing already emitted is a menu.
    unsigned asked = 0U;
    const bool midway = capability::filter_supported(
        candidates,
        [&](const AudioFormat&) noexcept
        {
            ++asked;
            return asked < 3U ? capability::ProbeAnswer::supported : capability::ProbeAnswer::failed;
        },
        [](const AudioFormat&) noexcept { return true; }, [](const AudioFormat&) noexcept {});
    CHECK_FALSE(midway);
}

#if defined(_WIN32)
TEST_CASE("the configured Windows shared device format qualifies only its exact Audio shape", "[standalone-terminal][standalone-st07b]")
{
    using capability::ProbeAnswer;
    using modem_modules::winmm_detail::match_configured_shared_format;

    // WAVEFORMATEXTENSIBLE PCM16 stereo at 48 kHz, 4 bytes/frame, FL+FR.
    const std::array<std::uint8_t, 40U> property{0xfe, 0xff, 0x02, 0x00, 0x80, 0xbb, 0x00, 0x00, 0x00, 0xee, 0x02, 0x00, 0x04, 0x00, 0x10, 0x00, 0x16, 0x00, 0x10, 0x00,
                                                 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};
    const auto expected = canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 2U);
    const auto candidate_for = [&](const AudioFormat& candidate) { return match_configured_shared_format(std::as_bytes(std::span{property}), candidate); };
    CHECK(candidate_for(expected) == ProbeAnswer::supported);
    CHECK(candidate_for(canonical_format(8000U, AudioEncoding::signed_pcm, 16U, 16U, 2U)) == ProbeAnswer::unsupported);
    CHECK(candidate_for(canonical_format(48000U, AudioEncoding::signed_pcm, 16U, 16U, 1U)) == ProbeAnswer::unsupported);
    CHECK(candidate_for(canonical_format(48000U, AudioEncoding::ieee_float, 32U, 32U, 2U)) == ProbeAnswer::unsupported);
    CHECK(candidate_for(canonical_format(48000U, AudioEncoding::signed_pcm, 32U, 24U, 2U)) == ProbeAnswer::unsupported);

    auto other_layout = property;
    other_layout[20] = 0x30U; // back left and back right are not the canonical pair
    CHECK(match_configured_shared_format(std::as_bytes(std::span{other_layout}), expected) == ProbeAnswer::unsupported);
    auto bad_alignment = property;
    bad_alignment[12] = 2U;
    CHECK(match_configured_shared_format(std::as_bytes(std::span{bad_alignment}), expected) == ProbeAnswer::failed);
    auto bad_valid_bits = property;
    bad_valid_bits[18] = 24U;
    CHECK(match_configured_shared_format(std::as_bytes(std::span{bad_valid_bits}), expected) == ProbeAnswer::failed);
    auto bad_extension = property;
    bad_extension[16] = 23U;
    CHECK(match_configured_shared_format(std::as_bytes(std::span{bad_extension}), expected) == ProbeAnswer::failed);
    CHECK(match_configured_shared_format(std::as_bytes(std::span{property}).first(23U), expected) == ProbeAnswer::failed);

    auto legacy_pcm = property;
    legacy_pcm[0] = 1U;
    legacy_pcm[1] = 0U;
    CHECK(match_configured_shared_format(std::as_bytes(std::span{legacy_pcm}).first(16U), expected) == ProbeAnswer::supported);
    CHECK(match_configured_shared_format(std::as_bytes(std::span{legacy_pcm}).first(17U), expected) == ProbeAnswer::failed);
}
#endif

} // namespace
