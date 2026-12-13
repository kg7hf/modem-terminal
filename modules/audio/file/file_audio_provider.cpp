/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "file_audio_provider.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>

namespace modem_modules
{
namespace
{

using ::modem::common::Status;
using ::modem::common::StatusCode;
using modem_app::terminal::AudioBlockInfo;
using modem_app::terminal::AudioCaptureResult;
using modem_app::terminal::AudioEnd;
using modem_app::terminal::AudioInputSnapshot;
using modem_app::terminal::AudioSourceStamp;
using modem_app::terminal::AudioStreamPhase;
using modem_app::terminal::replay_pcm16_format;
using modem_app::terminal::ModuleDiagnostic;
using modem_app::terminal::ModuleResult;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::RoleViews;
using modem_app::terminal::SessionStamp;

// Strict UTF-8 validation: reject truncation, overlong encodings, surrogates
// and code points beyond U+10FFFF before any byte replaces the configuration.
[[nodiscard]] bool valid_utf8(std::string_view bytes) noexcept
{
    std::size_t index = 0U;
    while (index < bytes.size())
    {
        const auto lead = static_cast<unsigned char>(bytes[index]);
        std::size_t continuation = 0U;
        std::uint32_t code_point = 0U;
        std::uint32_t minimum = 0U;
        if (lead < 0x80U)
        {
            index += 1U;
            continue;
        }
        if ((lead & 0xE0U) == 0xC0U)
        {
            continuation = 1U;
            code_point = lead & 0x1FU;
            minimum = 0x80U;
        }
        else if ((lead & 0xF0U) == 0xE0U)
        {
            continuation = 2U;
            code_point = lead & 0x0FU;
            minimum = 0x800U;
        }
        else if ((lead & 0xF8U) == 0xF0U)
        {
            continuation = 3U;
            code_point = lead & 0x07U;
            minimum = 0x10000U;
        }
        else
        {
            return false;
        }
        if (index + continuation >= bytes.size())
        {
            return false;
        }
        for (std::size_t offset = 1U; offset <= continuation; ++offset)
        {
            const auto byte = static_cast<unsigned char>(bytes[index + offset]);
            if ((byte & 0xC0U) != 0x80U)
            {
                return false;
            }
            code_point = (code_point << 6U) | (byte & 0x3FU);
        }
        if (code_point < minimum || code_point > 0x10FFFFU || (code_point >= 0xD800U && code_point <= 0xDFFFU))
        {
            return false;
        }
        index += continuation + 1U;
    }
    return true;
}

} // namespace

FileAudioModule::FileAudioModule(SessionStamp stamp) noexcept : mStamp{stamp} {}

RoleViews FileAudioModule::roles() noexcept
{
    return {.audio = this, .audio_input = this};
}

ModuleDiagnostic FileAudioModule::diagnostic() const noexcept
{
    return mDiagnostic;
}

void FileAudioModule::note_diagnostic(const Status& status) noexcept
{
    mDiagnostic = {};
    static_cast<void>(std::snprintf(mDiagnostic.text.data(), mDiagnostic.text.size(), "%s", status.message == nullptr ? "" : status.message));
}

ModuleStatus FileAudioModule::configure_file(std::string_view absolute_utf8_path, AudioSourceStamp source) noexcept
{
    if (mStarted || mStopRequested)
    {
        return ModuleStatus::invalid;
    }

    // Borrow once; reject before any byte replaces the current configuration.
    const bool shape_ok = !absolute_utf8_path.empty() && absolute_utf8_path.size() <= modem_app::terminal::file_audio_path_max_bytes && absolute_utf8_path.find('\0') == std::string_view::npos &&
                          valid_utf8(absolute_utf8_path);
    if (!shape_ok || source.session != mStamp || source.source == 0U || source.epoch == 0U ||
        !std::filesystem::path{std::u8string_view{reinterpret_cast<const char8_t*>(absolute_utf8_path.data()), absolute_utf8_path.size()}}.is_absolute())
    {
        mConfigured = false;
        return ModuleStatus::invalid;
    }

    std::memcpy(mPathBytes.data(), absolute_utf8_path.data(), absolute_utf8_path.size());
    mPathLength = absolute_utf8_path.size();
    mSource = source;
    mConfigured = true;
    return ModuleStatus::ok;
}

ModuleStatus FileAudioModule::start() noexcept
{
    if (mStarted || mStopRequested)
    {
        return ModuleStatus::invalid;
    }
    if (!mConfigured)
    {
        return ModuleStatus::unavailable;
    }

    // The strict mono 48 kHz PCM16 WAV opens here, never at load or configure.
    const std::filesystem::path path{std::u8string_view{reinterpret_cast<const char8_t*>(mPathBytes.data()), mPathLength}};
    const auto opened = mFile.open_mono_wav(path, modem_app::terminal::file_audio_rate_hz);
    if (!opened)
    {
        note_diagnostic(opened.error());
        return opened.error().code == StatusCode::invalid_configuration || opened.error().code == StatusCode::invalid_argument ? ModuleStatus::invalid : ModuleStatus::failed;
    }

    mTotalFrames = opened.value().sample_count;
    mPosition = 0U;
    mEofLatched = false;
    mFaultLatched = false;
    mStarted = true;
    return ModuleStatus::ok;
}

ModuleStatus FileAudioModule::request_stop() noexcept
{
    mStopRequested = true;
    return ModuleStatus::ok;
}

ModuleStatus FileAudioModule::drain() noexcept
{
    if (!mStopRequested)
    {
        return ModuleStatus::invalid;
    }
    if (const auto closed = mFile.close(); !closed.is_ok())
    {
        note_diagnostic(closed);
        return ModuleStatus::failed;
    }
    mDrained = true;
    return ModuleStatus::ok;
}

ModuleStatus FileAudioModule::Release() noexcept
{
    if (!mDrained)
    {
        return ModuleStatus::busy;
    }
    delete this;
    return ModuleStatus::ok;
}

std::optional<std::uint64_t> FileAudioModule::total_frames() const noexcept
{
    return mStarted ? std::optional{mTotalFrames} : std::nullopt;
}

ModuleResult<AudioCaptureResult> FileAudioModule::capture(std::span<std::byte> output) noexcept
{
    constexpr std::size_t frame_bytes = 2U;
    if (!mStarted || mStopRequested || output.empty() || output.size() > mScratch.size() || output.size() % frame_bytes != 0U)
    {
        return std::unexpected{ModuleStatus::invalid};
    }
    if (mFaultLatched)
    {
        return std::unexpected{ModuleStatus::failed};
    }
    if (mEofLatched || mPosition == mTotalFrames)
    {
        mEofLatched = true;
        return AudioEnd{mSource, mPosition};
    }

    const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(output.size() / frame_bytes, mTotalFrames - mPosition));
    const auto bytes = frames * frame_bytes;
    const auto read = mFile.read_mono_wav_pcm16(std::span{mScratch}.first(bytes));
    if (!read || read.value() != frames)
    {
        // The caller sees no partial payload, and the failure stays latched.
        mFaultLatched = true;
        note_diagnostic(read ? Status{StatusCode::io_error, "short WAV read"} : read.error());
        return std::unexpected{ModuleStatus::failed};
    }

    std::memcpy(output.data(), mScratch.data(), bytes);
    const AudioBlockInfo captured{mSource, replay_pcm16_format, mPosition, static_cast<std::uint32_t>(frames)};
    mPosition += frames;
    return captured;
}

AudioInputSnapshot FileAudioModule::input_snapshot() const noexcept
{
    auto phase = AudioStreamPhase::stopped;
    if (mStopRequested && !mDrained)
    {
        phase = AudioStreamPhase::stopping;
    }
    else if (mStarted && !mDrained)
    {
        phase = mFaultLatched ? AudioStreamPhase::faulted : (mEofLatched ? AudioStreamPhase::eof : AudioStreamPhase::running);
    }
    return {.phase = phase,
            .source = mSource,
            .actual_format = mStarted ? std::optional{replay_pcm16_format} : std::nullopt,
            .next_frame = mPosition,
            .delivered_frames = mPosition,
            .fault = mFaultLatched ? ModuleStatus::failed : ModuleStatus::ok};
}

} // namespace modem_modules
