/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Device operations report unavailable on platforms without native streaming.
// Stop and close succeed because this backend never acquires a stream.
#include "native_audio_backend.hpp"

#include <new>

namespace modem_modules
{
namespace
{

using ::modem::common::StatusCode;

constexpr const char* reason = "native audio backend is not implemented on this platform";

class UnavailableAudioBackend final : public NativeAudioBackend
{
public:
    UnavailableAudioBackend() noexcept = default;

    [[nodiscard]] Result<modem_app::terminal::AudioListResult> enumerate(AudioDirection, std::span<modem_app::terminal::AudioDeviceDescriptor>) noexcept override
    {
        return Status{StatusCode::unavailable, reason};
    }
    [[nodiscard]] Status selector_from_id(const modem_app::terminal::AudioDeviceId&, NativeAudioDeviceSelector&) const noexcept override { return {StatusCode::unavailable, reason}; }
    [[nodiscard]] Result<modem_app::terminal::AudioListResult> formats(AudioDirection, const NativeAudioDeviceSelector&, std::span<modem_app::terminal::AudioFormat>) noexcept override
    {
        return Status{StatusCode::unavailable, reason};
    }
    [[nodiscard]] Status test_format(AudioDirection, const NativeAudioDeviceSelector&, const modem_app::terminal::AudioFormat&) noexcept override { return {StatusCode::unavailable, reason}; }
    [[nodiscard]] Status open_capture(const NativeAudioDeviceSelector&, const modem_app::terminal::AudioFormat&, std::uint16_t, NativeAudioRawSink&) noexcept override
    {
        return {StatusCode::unavailable, reason};
    }
    [[nodiscard]] Status open_output(NativeAudioEndpoint, const NativeAudioDeviceSelector&, const modem_app::terminal::AudioFormat&, std::uint16_t, NativeAudioRawSource&) noexcept override
    {
        return {StatusCode::unavailable, reason};
    }
    [[nodiscard]] Result<NativeAudioActualState> actual_state(NativeAudioEndpoint) const noexcept override { return Status{StatusCode::unavailable, reason}; }
    [[nodiscard]] Status start(NativeAudioEndpoint) noexcept override { return {StatusCode::unavailable, reason}; }
    [[nodiscard]] Status stop_checked(NativeAudioEndpoint) noexcept override { return Status::success(); }
    [[nodiscard]] Status close_checked(NativeAudioEndpoint) noexcept override { return Status::success(); }
    [[nodiscard]] Result<NativeAudioMeter> meter(NativeAudioEndpoint) const noexcept override { return Status{StatusCode::unavailable, reason}; }
    [[nodiscard]] Result<std::uint8_t> set_level_percent(NativeAudioEndpoint, std::uint8_t) noexcept override { return Status{StatusCode::unavailable, reason}; }
    [[nodiscard]] Result<std::uint8_t> level_percent(NativeAudioEndpoint) const noexcept override { return Status{StatusCode::unavailable, reason}; }
    [[nodiscard]] NativeAudioStreamCounters counters(NativeAudioEndpoint) const noexcept override { return {}; }
};

} // namespace

NativeAudioBackend* create_platform_audio_backend() noexcept
{
    return new (std::nothrow) UnavailableAudioBackend{};
}

} // namespace modem_modules
