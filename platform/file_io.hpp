/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"


#include "modem/common/types.hpp"

#include <cstdio>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

namespace modem_app
{

using ::modem::common::IQSampleSpan;
using ::modem::common::MutableIQSampleSpan;
using ::modem::common::MutableSampleSpan;
using ::modem::common::Result;
using ::modem::common::SampleSpan;
using ::modem::common::Status;


enum class VectorFormat : std::uint8_t
{
    pcm_s16_le,
    pcm_f32_le,
    iq_f32_le
};

struct Pcm16WavInfo
{
    std::uint32_t sample_rate_hz{};
    std::uint64_t sample_count{};
};

class VectorFileSource
{
public:
    VectorFileSource() = default;
    ~VectorFileSource() noexcept;
    VectorFileSource(const VectorFileSource&) = delete;
    VectorFileSource& operator=(const VectorFileSource&) = delete;

    [[nodiscard]] Status open(const char* path, VectorFormat format) noexcept;
    [[nodiscard]] Result<Pcm16WavInfo> open_mono_wav(const std::filesystem::path& path, std::uint32_t expected_rate_hz) noexcept;
    [[nodiscard]] Result<std::size_t> read(MutableSampleSpan output) noexcept;
    // Reads the existing strict mono WAV payload using the same bounded cursor.
    // Returns whole frames. The caller owns staging for a failed short read.
    [[nodiscard]] Result<std::size_t> read_mono_wav_pcm16(std::span<std::byte> output) noexcept;
    [[nodiscard]] Result<std::size_t> read_iq(MutableIQSampleSpan output) noexcept;
    [[nodiscard]] Status close() noexcept;

private:
    std::FILE* mFile{};
    VectorFormat mFormat{};
    std::optional<std::uint64_t> mWavSamplesRemaining{};
};

class VectorFileSink
{
public:
    VectorFileSink() = default;
    ~VectorFileSink() noexcept;
    VectorFileSink(const VectorFileSink&) = delete;
    VectorFileSink& operator=(const VectorFileSink&) = delete;

    [[nodiscard]] Status open(const char* path, VectorFormat format) noexcept;
    [[nodiscard]] Status write(SampleSpan input) noexcept;
    [[nodiscard]] Status write_iq(IQSampleSpan input) noexcept;
    [[nodiscard]] Status close() noexcept;

private:
    std::FILE* mFile{};
    VectorFormat mFormat{};
};

// Native configuration-storage adapter. The application owns the schema; this
// function only retrieves bounded text from the selected filesystem.
[[nodiscard]] Result<std::size_t> read_text_file(const char* path, std::span<char> output) noexcept;
[[nodiscard]] Result<std::size_t> read_text_file(const std::filesystem::path& path, std::span<char> output) noexcept;

// Write text to a file via a temp file + rename so a failed write leaves the
// previous contents intact. The application owns the schema; this only stores
// bounded text on the selected filesystem.
[[nodiscard]] Status write_text_file(const char* path, std::string_view text) noexcept;

// Host-only bounded path allocation. Creates an exclusive same-directory temp
// file, closes it on every write outcome, then replaces the destination atomically.
// A failed write/replace retains the old destination; no device is opened.
[[nodiscard]] Status write_text_file_atomic(const std::filesystem::path& path, std::string_view text) noexcept;

} // namespace modem_app
