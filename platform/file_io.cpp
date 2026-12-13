/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "platform/file_io.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "modem/common/status.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace modem_app
{

using ::modem::common::IQSampleSpan;
using ::modem::common::MutableIQSampleSpan;
using ::modem::common::MutableSampleSpan;
using ::modem::common::Result;
using ::modem::common::SampleSpan;
using ::modem::common::Status;
using ::modem::common::StatusCode;

static_assert(std::endian::native == std::endian::little, "little-endian vector formats require a little-endian target");
static_assert(sizeof(float) == 4U, "vector formats require IEEE-754 binary32 storage");

static float s16_to_float(std::int16_t value) noexcept
{
    return static_cast<float>(value) / 32768.0F;
}

static std::int16_t float_to_s16(float value) noexcept
{
    const auto clamped = std::clamp(value, -1.0F, 0.999969482421875F);
    return static_cast<std::int16_t>(clamped * 32768.0F);
}

namespace
{
constexpr std::uint32_t wav_chunk_header_bytes = 8U;
constexpr std::uint32_t wav_riff_header_bytes = 12U;
constexpr std::uint32_t wav_pcm_format_bytes = 16U;
constexpr std::uint16_t wav_pcm_format = 1U;
constexpr std::uint16_t wav_pcm_sample_bits = 16U;
constexpr std::uint16_t wav_pcm_sample_bytes = 2U;

[[nodiscard]] std::uint32_t read_le(std::span<const unsigned char> bytes) noexcept
{
    std::uint32_t result = 0U;
    std::uint32_t shift = 0U;
    for (const auto byte : bytes)
    {
        result |= static_cast<std::uint32_t>(byte) << shift;
        shift += std::numeric_limits<unsigned char>::digits;
    }

    return result;
}

[[nodiscard]] int seek_file(std::FILE* file, std::uint64_t offset, int origin = SEEK_SET) noexcept
{
#if defined(_WIN32)
    return _fseeki64(file, static_cast<std::int64_t>(offset), origin);
#else
    if (!std::in_range<off_t>(offset))
    {
        return -1;
    }

    return fseeko(file, static_cast<off_t>(offset), origin);
#endif
}

[[nodiscard]] std::int64_t file_position(std::FILE* file) noexcept
{
#if defined(_WIN32)
    return _ftelli64(file);
#else
    return ftello(file);
#endif
}

[[nodiscard]] Status check_wav_format(std::FILE* file, std::uint32_t expected_rate_hz) noexcept
{
    constexpr std::size_t format_id = 0U;
    constexpr std::size_t channels = 2U;
    constexpr std::size_t sample_rate = 4U;
    constexpr std::size_t byte_rate = 8U;
    constexpr std::size_t block_align = 12U;
    constexpr std::size_t sample_bits = 14U;
    std::array<unsigned char, wav_pcm_format_bytes> format{};

    if (std::fread(format.data(), 1U, format.size(), file) != format.size())
    {
        return {StatusCode::io_error, "Cannot read WAV format"};
    }

    const auto bytes = std::span{format};
    if (read_le(bytes.subspan<format_id, 2>()) != wav_pcm_format || read_le(bytes.subspan<channels, 2>()) != 1U || read_le(bytes.subspan<sample_rate, 4>()) != expected_rate_hz ||
        read_le(bytes.subspan<byte_rate, 4>()) != std::uint64_t{expected_rate_hz} * wav_pcm_sample_bytes || read_le(bytes.subspan<block_align, 2>()) != wav_pcm_sample_bytes ||
        read_le(bytes.subspan<sample_bits, 2>()) != wav_pcm_sample_bits)
    {
        return {StatusCode::invalid_configuration, "Expected mono 16-bit PCM WAV at the required sample rate"};
    }

    return Status::success();
}

// 50K view: Locate a bounded, verified PCM data range in a local WAV.
// Detailed view: Walk RIFF chunks including odd-size padding. Validate declared
// lengths against the physical file before allowing any sample data to be read.
// 5th-grade view: Check where the audio starts and ends before playing it.
[[nodiscard]] Result<Pcm16WavInfo> locate_wav(std::FILE* file, std::uint32_t expected_rate_hz) noexcept
{
    std::array<unsigned char, wav_riff_header_bytes> header{};
    if (std::fread(header.data(), 1U, header.size(), file) != header.size() || std::memcmp(header.data(), "RIFF", 4U) != 0 || std::memcmp(header.data() + 8U, "WAVE", 4U) != 0)
    {
        return Status{StatusCode::invalid_configuration, "Invalid RIFF/WAVE header"};
    }

    const auto limit = std::uint64_t{read_le(std::span{header}.subspan<4U, 4U>())} + wav_chunk_header_bytes;
    if (seek_file(file, 0U, SEEK_END) != 0 || std::cmp_less(file_position(file), limit))
    {
        return Status{StatusCode::io_error, "WAV is shorter than its declared RIFF length"};
    }

    bool valid_format = false;
    for (std::uint64_t offset = wav_riff_header_bytes; offset + wav_chunk_header_bytes <= limit;)
    {
        std::array<unsigned char, wav_chunk_header_bytes> chunk{};
        if (seek_file(file, offset) != 0 || std::fread(chunk.data(), 1U, chunk.size(), file) != chunk.size())
        {
            return Status{StatusCode::io_error, "Cannot read WAV chunk"};
        }

        const auto length = read_le(std::span{chunk}.subspan<4U, 4U>());
        offset += wav_chunk_header_bytes + std::uint64_t{length} + length % 2U;
        if (offset > limit)
        {
            return Status{StatusCode::invalid_configuration, "WAV chunk extends beyond the RIFF boundary"};
        }

        if (std::memcmp(chunk.data(), "fmt ", 4U) == 0)
        {
            if (valid_format || length < wav_pcm_format_bytes)
            {
                return Status{StatusCode::invalid_configuration, "Missing or duplicate WAV format"};
            }

            const auto format = check_wav_format(file, expected_rate_hz);
            if (!format.is_ok())
            {
                return format;
            }
            valid_format = true;
        }
        else if (std::memcmp(chunk.data(), "data", 4U) == 0)
        {
            if (!valid_format || length == 0U || length % wav_pcm_sample_bytes != 0U)
            {
                return Status{StatusCode::invalid_configuration, "WAV data must follow a valid format and contain complete samples"};
            }

            return Pcm16WavInfo{expected_rate_hz, length / wav_pcm_sample_bytes};
        }
    }

    return Status{StatusCode::invalid_configuration, "WAV contains no PCM data chunk"};
}
} // namespace

VectorFileSource::~VectorFileSource() noexcept
{
    static_cast<void>(close());
}

Status VectorFileSource::open(const char* path, VectorFormat format) noexcept
{
    if (mFile != nullptr || path == nullptr)
    {
        return {StatusCode::invalid_argument, "invalid vector source open"};
    }

    mFile = std::fopen(path, "rb");

    if (mFile == nullptr)
    {
        return {StatusCode::io_error, "cannot open vector source"};
    }

    mFormat = format;
    return Status::success();
}

Result<Pcm16WavInfo> VectorFileSource::open_mono_wav(const std::filesystem::path& path, std::uint32_t expected_rate_hz) noexcept
{
    if (mFile != nullptr || path.empty() || expected_rate_hz == 0U)
    {
        return Status{StatusCode::invalid_argument, "Invalid WAV open request"};
    }

#if defined(_WIN32)
    mFile = _wfopen(path.c_str(), L"rb");
#else
    mFile = std::fopen(path.c_str(), "rb");
#endif
    if (mFile == nullptr)
    {
        return Status{StatusCode::io_error, "Cannot open WAV input"};
    }

    const auto located = locate_wav(mFile, expected_rate_hz);
    if (!located)
    {
        const auto closed = close();
        return closed.is_ok() ? located.error() : closed;
    }

    mFormat = VectorFormat::pcm_s16_le;
    mWavSamplesRemaining = located.value().sample_count;
    return located;
}

Result<std::size_t> VectorFileSource::read(MutableSampleSpan output) noexcept
{
    if (mFile == nullptr || mFormat == VectorFormat::iq_f32_le)
    {
        return Status{StatusCode::invalid_argument, "source is not an open PCM stream"};
    }

    if (mFormat == VectorFormat::pcm_f32_le)
    {
        const auto count = std::fread(output.data(), sizeof(float), output.size(), mFile);
        return count != output.size() && std::ferror(mFile) != 0 ? Result<std::size_t> {Status{StatusCode::io_error, "PCM float read failed"}} :
               Result<std::size_t> {count};
    }

    if (mWavSamplesRemaining && *mWavSamplesRemaining < output.size())
    {
        output = output.first(static_cast<std::size_t>(*mWavSamplesRemaining));
    }

    std::size_t written = 0U;
    std::array<std::int16_t, 256> buffer{};

    while (written < output.size())
    {
        const auto request = std::min(buffer.size(), output.size() - written);
        const auto count = std::fread(buffer.data(), sizeof(std::int16_t), request, mFile);

        for (std::size_t index = 0U; index < count; ++index)
        {
            output[written + index] = s16_to_float(buffer[index]);
        }

        written += count;

        if (count != request)
        {
            if (mWavSamplesRemaining || std::ferror(mFile) != 0)
            {
                return Status{StatusCode::io_error, "PCM int16 read failed"};
            }

            break;
        }
    }

    if (mWavSamplesRemaining)
    {
        *mWavSamplesRemaining -= written;
    }

    return written;
}

Result<std::size_t> VectorFileSource::read_mono_wav_pcm16(std::span<std::byte> output) noexcept
{
    constexpr std::size_t frame_bytes = 2U;
    if (mFile == nullptr || !mWavSamplesRemaining || output.empty() || output.size() % frame_bytes != 0U)
    {
        return Status{StatusCode::invalid_argument, "raw WAV read requires whole PCM16 frames"};
    }

    const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(*mWavSamplesRemaining, output.size() / frame_bytes));
    if (frames != 0U && std::fread(output.data(), frame_bytes, frames, mFile) != frames)
    {
        return Status{StatusCode::io_error, "PCM int16 read failed"};
    }
    *mWavSamplesRemaining -= frames;
    return frames;
}

Result<std::size_t> VectorFileSource::read_iq(MutableIQSampleSpan output) noexcept
{
    if (mFile == nullptr || mFormat != VectorFormat::iq_f32_le)
    {
        return Status{StatusCode::invalid_argument, "source is not an open IQ stream"};
    }

    std::array<float, 512> buffer{};
    std::size_t written = 0U;

    while (written < output.size())
    {
        const auto request = std::min(buffer.size() / 2U, output.size() - written);
        const auto count = std::fread(buffer.data(), sizeof(float) * 2U, request, mFile);

        for (std::size_t index = 0U; index < count; ++index)
        {
            output[written + index] = {buffer[index * 2U], buffer[index * 2U + 1U]};
        }

        written += count;

        if (count != request)
        {
            if (std::ferror(mFile) != 0)
            {
                return Status{StatusCode::io_error, "IQ read failed"};
            }

            break;
        }
    }

    return written;
}

Status VectorFileSource::close() noexcept
{
    if (mFile != nullptr)
    {
        const auto result = std::fclose(mFile);
        mFile = nullptr;
        mWavSamplesRemaining.reset();

        if (result != 0)
        {
            return {StatusCode::io_error, "vector source close failed"};
        }
    }

    return Status::success();
}

VectorFileSink::~VectorFileSink() noexcept
{
    static_cast<void>(close());
}

Status VectorFileSink::open(const char* path, VectorFormat format) noexcept
{
    if (mFile != nullptr || path == nullptr)
    {
        return {StatusCode::invalid_argument, "invalid vector sink open"};
    }

    mFile = std::fopen(path, "wb");

    if (mFile == nullptr)
    {
        return {StatusCode::io_error, "cannot open vector sink"};
    }

    mFormat = format;
    return Status::success();
}

Status VectorFileSink::write(SampleSpan input) noexcept
{
    if (mFile == nullptr || mFormat == VectorFormat::iq_f32_le)
    {
        return {StatusCode::invalid_argument, "sink is not an open PCM stream"};
    }

    if (mFormat == VectorFormat::pcm_f32_le)
    {
        return std::fwrite(input.data(), sizeof(float), input.size(), mFile) == input.size() ? Status::success() : Status{StatusCode::io_error, "PCM float write failed"};
    }

    std::array<std::int16_t, 256> buffer{};
    std::size_t consumed = 0U;

    while (consumed < input.size())
    {
        const auto count = std::min(buffer.size(), input.size() - consumed);

        for (std::size_t index = 0U; index < count; ++index)
        {
            buffer[index] = float_to_s16(input[consumed + index]);
        }

        if (std::fwrite(buffer.data(), sizeof(std::int16_t), count, mFile) != count)
        {
            return {StatusCode::io_error, "PCM int16 write failed"};
        }

        consumed += count;
    }

    return Status::success();
}

Status VectorFileSink::write_iq(IQSampleSpan input) noexcept
{
    if (mFile == nullptr || mFormat != VectorFormat::iq_f32_le)
    {
        return {StatusCode::invalid_argument, "sink is not an open IQ stream"};
    }

    std::array<float, 512> buffer{};
    std::size_t consumed = 0U;

    while (consumed < input.size())
    {
        const auto count = std::min(buffer.size() / 2U, input.size() - consumed);

        for (std::size_t index = 0U; index < count; ++index)
        {
            buffer[index * 2U] = input[consumed + index].real();
            buffer[index * 2U + 1U] = input[consumed + index].imag();
        }

        if (std::fwrite(buffer.data(), sizeof(float) * 2U, count, mFile) != count)
        {
            return {StatusCode::io_error, "IQ write failed"};
        }

        consumed += count;
    }

    return Status::success();
}

Status VectorFileSink::close() noexcept
{
    if (mFile != nullptr)
    {
        const auto result = std::fclose(mFile);
        mFile = nullptr;

        if (result != 0)
        {
            return {StatusCode::io_error, "vector sink close failed"};
        }
    }

    return Status::success();
}

namespace
{
constexpr std::size_t configuration_path_limit = 4096U;
constexpr unsigned int temporary_file_attempts = 16U;

[[nodiscard]] bool valid_configuration_path(const std::filesystem::path& path) noexcept
{
    return !path.empty() && path.native().size() <= configuration_path_limit && path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}

[[nodiscard]] Result<std::size_t> read_open_text_file(std::FILE* file, std::span<char> output) noexcept
{
    if (file == nullptr)
    {
        return Status{StatusCode::io_error, "cannot open text file"};
    }
    const auto count = std::fread(output.data(), 1U, output.size(), file);
    const bool overflow = count == output.size() && std::fgetc(file) != EOF;
    const bool failed = std::ferror(file) != 0;
    const auto closed = std::fclose(file);
    if (failed || closed != 0)
    {
        return Status{StatusCode::io_error, "text file read or close failed"};
    }
    if (overflow)
    {
        return Status{StatusCode::buffer_too_small, "text file exceeds configured limit"};
    }
    return count;
}

class PendingTextFile
{
public:
    PendingTextFile(const std::filesystem::path& path, std::FILE* file) noexcept : mPath{path}, mFile{file} {}
    ~PendingTextFile() noexcept
    {
        if (mFile != nullptr)
        {
            static_cast<void>(std::fclose(mFile));
        }
        if (!mInstalled)
        {
            std::error_code ignored;
            static_cast<void>(std::filesystem::remove(mPath, ignored));
        }
    }
    PendingTextFile(const PendingTextFile&) = delete;
    PendingTextFile& operator=(const PendingTextFile&) = delete;
    PendingTextFile(PendingTextFile&&) = delete;
    PendingTextFile& operator=(PendingTextFile&&) = delete;

    [[nodiscard]] Status write_and_close(std::string_view text) noexcept
    {
        const auto written = std::fwrite(text.data(), 1U, text.size(), mFile);
        // Always close, including a short write: never short-circuit fclose.
        const auto closed = std::fclose(std::exchange(mFile, nullptr));
        if (written != text.size() || closed != 0)
        {
            return {StatusCode::io_error, "configuration write or close failed"};
        }
        return Status::success();
    }
    void installed() noexcept { mInstalled = true; }

private:
    const std::filesystem::path& mPath;
    std::FILE* mFile{}; // owns the C file until explicit close or destruction
    bool mInstalled{};
};
} // namespace

Result<std::size_t> read_text_file(const char* path, std::span<char> output) noexcept
{
    if (path == nullptr || output.empty())
    {
        return Status{StatusCode::invalid_argument, "invalid text file read"};
    }
    return read_open_text_file(std::fopen(path, "rb"), output);
}

Result<std::size_t> read_text_file(const std::filesystem::path& path, std::span<char> output) noexcept
{
    if (!valid_configuration_path(path) || output.empty())
    {
        return Status{StatusCode::invalid_argument, "invalid text file path or read buffer"};
    }
#if defined(_WIN32)
    return read_open_text_file(_wfopen(path.c_str(), L"rb"), output);
#else
    return read_open_text_file(std::fopen(path.c_str(), "rb"), output);
#endif
}

Status write_text_file(const char* path, std::string_view text) noexcept
{
    if (path == nullptr || std::strlen(path) > configuration_path_limit)
    {
        return {StatusCode::invalid_argument, "invalid or oversized text file write path"};
    }
    return write_text_file_atomic(std::filesystem::path{path}, text);
}

// 50K view: Replace saved settings only after a complete new file is closed.
// Detailed view: Exclusive temp creation prevents concurrent writers sharing a
// staging file. The final same-volume rename replaces without deleting first.
// 5th-grade view: Finish the new sheet before swapping it for the old one.
Status write_text_file_atomic(const std::filesystem::path& path, std::string_view text) noexcept
{
    if (!valid_configuration_path(path))
    {
        return {StatusCode::invalid_argument, "invalid or oversized configuration path"};
    }
#if defined(_WIN32)
    const auto process = GetCurrentProcessId();
#else
    const auto process = getpid();
#endif
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (unsigned int attempt = 0U; attempt < temporary_file_attempts; ++attempt)
    {
        auto temporary = path;
        temporary += ".tmp-" + std::to_string(process) + "-" + std::to_string(stamp) + "-" + std::to_string(attempt);
#if defined(_WIN32)
        std::FILE* file = _wfopen(temporary.c_str(), L"wbx");
#else
        std::FILE* file = std::fopen(temporary.c_str(), "wbx");
#endif
        if (file == nullptr)
        {
            if (errno == EEXIST)
            {
                continue;
            }
            return {StatusCode::io_error, "cannot create temporary configuration file"};
        }
        PendingTextFile pending{temporary, file};
        const auto written = pending.write_and_close(text);
        if (!written.is_ok())
        {
            return written;
        }
#if defined(_WIN32)
        if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0)
#else
        if (std::rename(temporary.c_str(), path.c_str()) != 0)
#endif
        {
            return {StatusCode::io_error, "configuration replacement failed; previous file retained"};
        }
        pending.installed();
        return Status::success();
    }
    return {StatusCode::busy, "temporary configuration file names are occupied"};
}

} // namespace modem_app
