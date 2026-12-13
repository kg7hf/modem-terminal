/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "platform/file_io.hpp"
#include "terminal/module.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace modem_modules
{

// The ST03B file-audio module: the coordinated-toolchain C++ interface over
// the existing strict mono 48 kHz PCM16 WAV reader. One serialized owner makes
// every call; the factory allocates it and Release frees it here.
class FileAudioModule final : public modem_app::terminal::Module, public modem_app::terminal::FileAudio, public modem_app::terminal::AudioInput
{
public:
    explicit FileAudioModule(modem_app::terminal::SessionStamp stamp) noexcept;
    FileAudioModule(const FileAudioModule&) = delete;
    FileAudioModule& operator=(const FileAudioModule&) = delete;

    [[nodiscard]] modem_app::terminal::RoleViews roles() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleDiagnostic diagnostic() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus start() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus request_stop() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus drain() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus Release() noexcept override;

    [[nodiscard]] modem_app::terminal::ModuleStatus configure_file(std::string_view absolute_utf8_path, modem_app::terminal::AudioSourceStamp source) noexcept override;
    [[nodiscard]] std::optional<std::uint64_t> total_frames() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::AudioCaptureResult> capture(std::span<std::byte> output) noexcept override;
    [[nodiscard]] modem_app::terminal::AudioInputSnapshot input_snapshot() const noexcept override;

    // Only Release deletes an instance; the registry never holds a deletable view.
    ~FileAudioModule() noexcept = default;

private:
    void note_diagnostic(const ::modem::common::Status& status) noexcept;

    modem_app::terminal::SessionStamp mStamp;
    modem_app::terminal::AudioSourceStamp mSource{};
    modem_app::terminal::ModuleDiagnostic mDiagnostic{};
    modem_app::VectorFileSource mFile{};
    std::array<char, modem_app::terminal::file_audio_path_max_bytes> mPathBytes{};
    std::size_t mPathLength{};
    bool mConfigured{};
    bool mStarted{};
    bool mStopRequested{};
    bool mDrained{};
    bool mEofLatched{};
    bool mFaultLatched{};
    std::uint64_t mTotalFrames{};
    std::uint64_t mPosition{};
    std::array<std::byte, modem_app::terminal::audio_block_max_bytes> mScratch{};
};

} // namespace modem_modules
