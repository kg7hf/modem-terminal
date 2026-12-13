/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_format.hpp"

namespace modem_modules
{

using ::modem::common::Result;
using ::modem::common::Status;

// The ST07B private device backend: one capture endpoint and one playback
// endpoint, independently selected and configured, speaking the FROZEN
// portable format and descriptor DTOs (include/terminal/audio.hpp). Every
// answer is truthful: an unsupported request is refused with a reason, never
// satisfied by another device, another format, conversion, resampling or
// software gain. The distributed source bytes are the device's own,
// unchanged.
//
// One serialized owner makes every control call; the sink/source callbacks
// run on the backend's worker threads.
class NativeAudioBackend
{
public:
    NativeAudioBackend(const NativeAudioBackend&) = delete;
    NativeAudioBackend& operator=(const NativeAudioBackend&) = delete;
    virtual ~NativeAudioBackend() noexcept = default;

    // Fills this direction's endpoints into caller storage: the explicit
    // default entry first where the platform has one, then indexed devices
    // with identities of the form "<native index>|<driver name>". Returns the
    // total count with explicit truncation. Backends without enumeration
    // answer unavailable.
    [[nodiscard]] virtual Result<modem_app::terminal::AudioListResult> enumerate(AudioDirection direction, std::span<modem_app::terminal::AudioDeviceDescriptor> output) noexcept = 0;

    // Maps a portable device identity to the backend's selector. "default" is
    // the explicit default; "<index>|<name>" is an indexed device whose name
    // must still match exactly (stale-index guard). Never remaps.
    [[nodiscard]] virtual Status selector_from_id(const modem_app::terminal::AudioDeviceId& id, NativeAudioDeviceSelector& selector) const noexcept = 0;

    // Fills caller storage with KNOWN supported exact formats of the selected
    // device - probed choices, not a claim to list every possible rate.
    [[nodiscard]] virtual Result<modem_app::terminal::AudioListResult> formats(AudioDirection direction, const NativeAudioDeviceSelector& selector,
                                                                               std::span<modem_app::terminal::AudioFormat> output) noexcept = 0;

    // Tests the EXACT format on the selected device without leaving anything
    // open. Success means the device accepts exactly this; unavailable names
    // the refusal. Never substitutes a device or format.
    [[nodiscard]] virtual Status test_format(AudioDirection direction, const NativeAudioDeviceSelector& selector, const modem_app::terminal::AudioFormat& format) noexcept = 0;

    // Opens one physical stream slot at the exact format: the capture
    // endpoint, or one of the two INDEPENDENT output endpoints - the modem
    // playback and the listening monitor - each output with its own clock
    // and position. The sink and source must outlive the backend. Nothing
    // starts streaming yet. A monitor naming the modem output's endpoint must
    // NOT open a second slot there: the owner routes one underlying stream.
    [[nodiscard]] virtual Status open_capture(const NativeAudioDeviceSelector& selector, const modem_app::terminal::AudioFormat& format, std::uint16_t frames_per_block,
                                              NativeAudioRawSink& sink) noexcept = 0;
    [[nodiscard]] virtual Status open_output(NativeAudioEndpoint endpoint, const NativeAudioDeviceSelector& selector, const modem_app::terminal::AudioFormat& format, std::uint16_t frames_per_block,
                                             NativeAudioRawSource& source) noexcept = 0;

    // The observed state of an open slot: what the device actually runs,
    // never the request echoed back.
    [[nodiscard]] virtual Result<NativeAudioActualState> actual_state(NativeAudioEndpoint endpoint) const noexcept = 0;

    [[nodiscard]] virtual Status start(NativeAudioEndpoint endpoint) noexcept = 0;
    // Checked stop: a failure retains the stream's resources and state for
    // the same owner's retry; nothing is silently abandoned.
    [[nodiscard]] virtual Status stop_checked(NativeAudioEndpoint endpoint) noexcept = 0;
    // Checked retirement of a stopped slot; an already closed slot closes
    // successfully again.
    [[nodiscard]] virtual Status close_checked(NativeAudioEndpoint endpoint) noexcept = 0;

    // Measured peak/RMS of the most recent block, normalized to the
    // container's full scale. Measurement only; unavailable when nothing has
    // been measured.
    [[nodiscard]] virtual Result<NativeAudioMeter> meter(NativeAudioEndpoint endpoint) const noexcept = 0;

    // Real device level controls only, as the DRIVER advertises them - which
    // is not proof of physical analog gain, and is reported as exactly that.
    // Slots without a control answer unavailable; software scaling is never
    // offered here.
    [[nodiscard]] virtual Result<std::uint8_t> set_level_percent(NativeAudioEndpoint endpoint, std::uint8_t percent) noexcept = 0;
    [[nodiscard]] virtual Result<std::uint8_t> level_percent(NativeAudioEndpoint endpoint) const noexcept = 0;

    [[nodiscard]] virtual NativeAudioStreamCounters counters(NativeAudioEndpoint endpoint) const noexcept = 0;

protected:
    NativeAudioBackend() noexcept = default;
};

// WinMM on Windows and an unavailable device backend elsewhere.
// The caller owns and deletes the backend. Allocation failure returns null.
[[nodiscard]] NativeAudioBackend* create_platform_audio_backend() noexcept;

} // namespace modem_modules
