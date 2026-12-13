/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_host_services.hpp"

#include "framework/identity.hpp"
#include "platform/file_io.hpp"
#include "radio_session.hpp"
#include "shared/audio/native_audio_session.hpp"
#include "shared/ale/live_audio_route.hpp"

#include <algorithm>
#include <random>
#include <string>

// 50K view: the PC's adapters for a local ALE station, and the host's identities.
// Detailed view: every adapter call forwards to the session it names and returns
// what the session returns. The only translation is the Radio phase, which the
// station reads in its own enumeration. The installation identity is 16 random
// bytes kept as 32 hexadecimal characters in one small file; a file that is
// missing or not that shape is replaced by a fresh identity, and a file that
// cannot be written leaves the identity for this run only.
// 5th-grade view: the cables between the desk and the equipment, and the desk's
// name tag.

namespace modem_app::terminal
{
namespace
{

constexpr std::size_t installation_text_bytes = 32U;

StationRadioPhase radio_phase(RadioSessionPhase phase) noexcept
{
    switch (phase)
    {
    case RadioSessionPhase::no_provider:
        return StationRadioPhase::no_provider;
    case RadioSessionPhase::disconnected:
        return StationRadioPhase::disconnected;
    case RadioSessionPhase::connecting:
        return StationRadioPhase::connecting;
    case RadioSessionPhase::receive_confirmed:
        return StationRadioPhase::receive_confirmed;
    case RadioSessionPhase::preparing_transmit:
        return StationRadioPhase::preparing_transmit;
    case RadioSessionPhase::transmit_confirmed:
        return StationRadioPhase::transmit_confirmed;
    case RadioSessionPhase::unknown:
        return StationRadioPhase::unknown;
    case RadioSessionPhase::stopping:
        return StationRadioPhase::stopping;
    case RadioSessionPhase::cleanup_pending:
        return StationRadioPhase::cleanup_pending;
    }
    return StationRadioPhase::unknown;
}

// One 64-bit step of a bijective mixer: different inputs give different outputs.
std::uint64_t mix(std::uint64_t value) noexcept
{
    value += 0x9E3779B97F4A7C15ULL;
    value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31U);
}

std::uint64_t random_word() noexcept
{
    std::random_device device;
    const std::uint64_t high = device();
    const std::uint64_t low = device();
    return (high << 32U) ^ low ^ static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
}

std::string to_hex(const std::array<std::uint8_t, 16U>& bytes)
{
    constexpr std::string_view digits{"0123456789abcdef"};
    std::string text;
    for (const auto byte : bytes)
    {
        text.push_back(digits[byte >> 4U]);
        text.push_back(digits[byte & 0x0FU]);
    }
    return text;
}

int hex_value(char digit) noexcept
{
    if (digit >= '0' && digit <= '9')
    {
        return digit - '0';
    }
    if (digit >= 'a' && digit <= 'f')
    {
        return digit - 'a' + 10;
    }
    return -1;
}

// The identity in a saved file, or none when the text is not exactly 32 lowercase
// hexadecimal characters (a trailing newline is allowed) or is all zero.
std::optional<std::array<std::uint8_t, 16U>> parse_installation(std::string_view text) noexcept
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    {
        text.remove_suffix(1U);
    }
    if (text.size() != installation_text_bytes)
    {
        return std::nullopt;
    }
    std::array<std::uint8_t, 16U> bytes{};
    for (std::size_t index = 0U; index < bytes.size(); ++index)
    {
        const int high = hex_value(text[2U * index]);
        const int low = hex_value(text[2U * index + 1U]);
        if (high < 0 || low < 0)
        {
            return std::nullopt;
        }
        bytes[index] = static_cast<std::uint8_t>(high * 16 + low);
    }
    if (std::ranges::all_of(bytes, [](std::uint8_t byte) { return byte == 0U; }))
    {
        return std::nullopt;
    }
    return bytes;
}

std::array<std::uint8_t, 16U> fresh_installation() noexcept
{
    std::array<std::uint8_t, 16U> bytes{};
    for (std::size_t half = 0U; half < 2U; ++half)
    {
        const auto word = mix(random_word());
        for (std::size_t index = 0U; index < 8U; ++index)
        {
            bytes[half * 8U + index] = static_cast<std::uint8_t>(word >> (8U * index));
        }
    }
    if (std::ranges::all_of(bytes, [](std::uint8_t byte) { return byte == 0U; }))
    {
        bytes.front() = 1U;
    }
    return bytes;
}

} // namespace

PcStationHostCore::PcStationHostCore(const std::filesystem::path& installation_file) noexcept
{
    mBootSalt = random_word();
    if (!installation_file.empty())
    {
        std::array<char, installation_text_bytes + 8U> text{};
        const auto read = read_text_file(installation_file, text);
        if (read)
        {
            if (const auto saved = parse_installation(std::string_view{text.data(), read.value()}))
            {
                mInstallation = *saved;
                return;
            }
        }
    }
    mInstallation = fresh_installation();
    if (!installation_file.empty())
    {
        // A file that cannot be written leaves the identity for this run only.
        static_cast<void>(write_text_file_atomic(installation_file, to_hex(mInstallation) + "\n"));
    }
}

std::uint64_t PcStationHostCore::issue_identity() noexcept
{
    return detail::issue_identity();
}

std::uint64_t PcStationHostCore::issue_boot_identity() noexcept
{
    // The mixer is a bijection, so two counts in one run never give one value;
    // the salt is drawn anew at every start, so two runs differ.
    for (;;)
    {
        const auto value = mix(mBootSalt + ++mBootCount);
        if (value != 0U)
        {
            return value;
        }
    }
}

std::chrono::steady_clock::time_point PcStationHostCore::monotonic_now() const noexcept
{
    return std::chrono::steady_clock::now();
}

StationRadioState PcStationRadio::state() const noexcept
{
    const auto& session = mRadio.state();
    StationRadioState out{};
    out.phase = radio_phase(session.phase);
    out.confirmed_hz = session.confirmed_hz;
    out.in_flight = session.in_flight.has_value();
    out.transmit_limit_expired = session.transmit_limit_expired;
    out.split_scan = session.capabilities.split_scan;
    out.diagnostic = session.diagnostic.text;
    return out;
}

ModuleResult<RadioTicket> PcStationRadio::submit(const RadioRequest& request) noexcept
{
    return mRadio.submit(request);
}

ModuleResult<std::optional<RadioCompletion>> PcStationRadio::poll_operation() noexcept
{
    return mRadio.poll();
}

ModuleStatus PcStationRadio::cancel_key(RadioTicket ticket) noexcept
{
    return mRadio.cancel_key(ticket);
}

const AudioNativeSnapshot& PcStationAudio::endpoints() const noexcept
{
    return mAudio.endpoints();
}

const AudioInputSnapshot& PcStationAudio::input() const noexcept
{
    return mAudio.input();
}

ModuleResult<AudioPlaybackToken> PcStationAudio::begin_playback(std::uint64_t stream) noexcept
{
    const auto granted = mAudio.begin_playback(stream);
    if (granted)
    {
        mOutput = AudioPlaybackProgress{.token = *granted};
    }
    return granted;
}

ModuleStatus PcStationAudio::submit_playback(AudioPlaybackToken token, std::uint64_t first_frame, std::span<const std::byte> bytes) noexcept
{
    return mAudio.submit_playback(token, first_frame, bytes);
}

ModuleStatus PcStationAudio::finish_playback(AudioPlaybackToken token, std::uint64_t end_frame) noexcept
{
    return mAudio.finish_playback(token, end_frame);
}

ModuleResult<AudioPlaybackProgress> PcStationAudio::playback_progress(AudioPlaybackToken token) const noexcept
{
    const auto progress = mAudio.playback_progress(token);
    if (progress && mOutput && mOutput->token == token)
    {
        // Everything has played: the output is no longer the station's to show.
        mOutput = progress->phase == AudioPlaybackPhase::played ? std::nullopt : std::optional{*progress};
    }
    return progress;
}

ModuleStatus PcStationAudio::abort_playback(AudioPlaybackToken token) noexcept
{
    const auto aborted = mAudio.abort_playback(token);
    if (aborted == ModuleStatus::ok && mOutput && mOutput->token == token)
    {
        mOutput.reset();
    }
    return aborted;
}

void PcStationReceive::request_enable(bool enabled) noexcept
{
    mEnable.requested = enabled;
    mEnable.settled = false;
    // An earlier failure belongs to the earlier request.
    mEnable.fault = {};
    if (mEnable.phase == StationReceivePhase::faulted)
    {
        mEnable.phase = StationReceivePhase::stopped;
    }
}

void PcStationReceive::revoke_request() noexcept
{
    if (!mEnable.settled)
    {
        mEnable.requested = mEnable.phase == StationReceivePhase::receiving;
        mEnable.settled = true;
        mEnable.fault = {};
    }
}

void PcStationReceive::acknowledge(StationReceivePhase phase, std::string_view fault) noexcept
{
    mEnable.phase = phase;
    mEnable.settled = true;
    mEnable.fault = {};
    std::ranges::copy(fault.substr(0U, mEnable.fault.size() - 1U), mEnable.fault.begin());
}

ModuleStatus PcStationReceive::suspend() noexcept
{
    return mRoute.suspend_station(mAudio);
}

ModuleStatus PcStationReceive::admit(const AleStationRxContext& context) noexcept
{
    return mRoute.admit_station(mAudio, context);
}

ModuleStatus PcStationReceive::poll_protocol(::modem_app::AleProtocolObservation& observation) noexcept
{
    return mRoute.poll_protocol(observation);
}

ModuleStatus PcStationReceive::poll_observation(AleRxObservation& observation) noexcept
{
    auto next = mRoute.poll();
    if (!next)
    {
        return next.error();
    }
    if (!*next)
    {
        return ModuleStatus::empty;
    }
    observation = std::move(**next);
    return ModuleStatus::ok;
}

ModuleResult<AleStationRxActivity> PcStationReceive::activity() const noexcept
{
    return mRoute.station_activity();
}

std::uint64_t PcStationReceive::source_gaps() const noexcept
{
    return mRoute.source_gaps();
}

bool PcStationReceive::suspended() const noexcept
{
    return mRoute.station_suspended();
}

bool PcStationReceive::subscription_live() const noexcept
{
    return mRoute.subscription().value != 0U;
}

} // namespace modem_app::terminal
