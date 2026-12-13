/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/logging/diagnostic_file_writer.hpp"

#include <cstring>
#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace modem_app
{

using ::modem::common::DiagnosticRecord;
using ::modem::common::Status;
using ::modem::common::StatusCode;

DiagnosticFileWriter::~DiagnosticFileWriter() noexcept
{
    static_cast<void>(close());
}

Status DiagnosticFileWriter::set_paths(const char* path) noexcept
{
    const auto length = path == nullptr ? 0U : std::strlen(path);
    if (length == 0U || length > maximum_path_bytes)
    {
        return {StatusCode::invalid_argument, "Invalid diagnostic path"};
    }
    mPath = {};
    mBackup = {};
    std::memcpy(mPath.data(), path, length + 1U);
    std::memcpy(mBackup.data(), path, length);
    std::memcpy(mBackup.data() + length, ".1", 3U);
    return Status::success();
}

Status DiagnosticFileWriter::open_replace(const char* path) noexcept
{
    if (mFile != nullptr)
    {
        return {StatusCode::invalid_argument, "Invalid diagnostic path or repeated open"};
    }
    if (const auto named = set_paths(path); !named.is_ok())
    {
        return named;
    }
    mNewFile = false;
    mUtf8Paths = false;
    mFileBytes = 0U;
    mFile = std::fopen(mPath.data(), "wb");
    return mFile != nullptr ? Status::success() : Status{StatusCode::io_error, "Diagnostic file open failed"};
}

Status DiagnosticFileWriter::open_new(const char* absolute_utf8_path) noexcept
{
    if (mFile != nullptr)
    {
        return {StatusCode::invalid_argument, "Invalid diagnostic path or repeated open"};
    }
    if (const auto named = set_paths(absolute_utf8_path); !named.is_ok())
    {
        return named;
    }
    mNewFile = true;
    mUtf8Paths = true;
    mOwnsBackup = false;
    mFileBytes = 0U;
#if defined(_WIN32)
    if (const auto converted = convert_utf8_paths(); !converted.is_ok())
    {
        return converted;
    }
    if (GetFileAttributesW(mWideBackup.data()) != INVALID_FILE_ATTRIBUTES)
    {
        return {StatusCode::unavailable, "Diagnostic file or its backup already exists"};
    }
    mFile = _wfopen(mWidePath.data(), L"wbx"); // exclusive: never replaces a file
#else
    // lstat sees an entry even when it is unreadable or a dangling link.
    struct stat entry{};
    if (::lstat(mBackup.data(), &entry) == 0)
    {
        return {StatusCode::unavailable, "Diagnostic file or its backup already exists"};
    }
    mFile = std::fopen(mPath.data(), "wbx");
#endif
    return mFile != nullptr ? Status::success() : Status{StatusCode::unavailable, "Diagnostic file already exists or cannot be created"};
}

#if defined(_WIN32)
Status DiagnosticFileWriter::convert_utf8_paths() noexcept
{
    const int path = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, mPath.data(), -1, mWidePath.data(), static_cast<int>(mWidePath.size()));
    const int backup = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, mBackup.data(), -1, mWideBackup.data(), static_cast<int>(mWideBackup.size()));
    return path > 0 && backup > 0 ? Status::success() : Status{StatusCode::invalid_argument, "Diagnostic path is not valid UTF-8"};
}
#endif

Status DiagnosticFileWriter::open_append(const char* absolute_utf8_path) noexcept
{
    if (mFile != nullptr)
    {
        return {StatusCode::invalid_argument, "Diagnostic file is already open"};
    }
    if (const auto named = set_paths(absolute_utf8_path); !named.is_ok())
    {
        return named;
    }
    mNewFile = false;
    mUtf8Paths = true;
#if defined(_WIN32)
    if (const auto converted = convert_utf8_paths(); !converted.is_ok())
    {
        return converted;
    }
    mFile = _wfopen(mWidePath.data(), L"a+b");
#else
    mFile = std::fopen(mPath.data(), "a+b");
#endif
    if (mFile == nullptr)
    {
        return {StatusCode::io_error, "Diagnostic journal open failed"};
    }
    const auto size = std::fseek(mFile, 0L, SEEK_END) == 0 ? std::ftell(mFile) : -1L;
    if (size < 0 || static_cast<std::size_t>(size) > mRotationBytes)
    {
        static_cast<void>(close());
        return {StatusCode::io_error, "Diagnostic journal size is unreadable or exceeds its rotation limit"};
    }
    mFileBytes = static_cast<std::size_t>(size);
    if (mFileBytes != 0U && mFileBytes < mRotationBytes)
    {
        // After an interrupted write, separate the retained fragment from
        // the next complete record without changing any existing bytes.
        if (std::fseek(mFile, -1L, SEEK_END) != 0)
        {
            static_cast<void>(close());
            return {StatusCode::io_error, "Cannot inspect the last diagnostic journal record"};
        }
        const int end = std::fgetc(mFile);
        if (end == EOF || std::fseek(mFile, 0L, SEEK_END) != 0)
        {
            static_cast<void>(close());
            return {StatusCode::io_error, "Cannot inspect the last diagnostic journal record"};
        }
        if (end != '\n')
        {
            if (std::fputc('\n', mFile) == EOF || std::fflush(mFile) != 0)
            {
                static_cast<void>(close());
                return {StatusCode::io_error, "Cannot delimit the previous diagnostic journal record"};
            }
            ++mFileBytes;
        }
    }
    return Status::success();
}

Status DiagnosticFileWriter::close() noexcept
{
    if (mFile == nullptr)
    {
        return Status::success();
    }

    auto* closing = mFile;
    mFile = nullptr;
    return std::fclose(closing) == 0 ? Status::success() : Status{StatusCode::io_error, "Diagnostic file close failed"};
}

Status DiagnosticFileWriter::rotate() noexcept
{
    const auto closed = close();

    if (!closed.is_ok())
    {
        return closed;
    }

    // The legacy file always replaced its backup. A new file replaces only a
    // backup it made itself: its first rotation refuses to overwrite anything,
    // including a backup another program created after the open.
    const bool replace = !mNewFile || mOwnsBackup;
#if defined(_WIN32)
    const bool moved = mUtf8Paths ? MoveFileExW(mWidePath.data(), mWideBackup.data(), replace ? MOVEFILE_REPLACE_EXISTING : 0U) != FALSE
                                : MoveFileExA(mPath.data(), mBackup.data(), MOVEFILE_REPLACE_EXISTING) != FALSE;
#else
    // link() fails when the backup exists, which rename() would replace.
    const bool moved = replace ? std::rename(mPath.data(), mBackup.data()) == 0
                               : (::link(mPath.data(), mBackup.data()) == 0 && ::unlink(mPath.data()) == 0);
#endif

    if (!moved)
    {
        return {StatusCode::io_error, "Diagnostic rotation failed"};
    }
    mOwnsBackup = mNewFile;

    // The live path was just moved to this file's own backup, so a new file
    // takes its place; only the legacy open replaces whatever is there.
#if defined(_WIN32)
    mFile = mUtf8Paths ? _wfopen(mWidePath.data(), L"wbx") : std::fopen(mPath.data(), "wb");
#else
    mFile = std::fopen(mPath.data(), mNewFile ? "wbx" : "wb");
#endif

    if (mFile == nullptr)
    {
        return {StatusCode::io_error, "Diagnostic file reopen failed"};
    }

    mFileBytes = 0U;
    return Status::success();
}

Status DiagnosticFileWriter::write(const DiagnosticRecord& record) noexcept
{
    if (mFile == nullptr)
    {
        return Status::success();
    }

    std::array<char, 193U> escaped{};
    std::size_t count = 0U;

    for (const char value : record.message)
    {
        if (value == '\0')
        {
            break;
        }

        if (value == '"' || value == '\\')
        {
            escaped[count++] = '\\';
        }

        escaped[count++] = value >= 0x20 && value <= 0x7e ? value : '?';
    }

    std::array<char, 640U> line{};
    const int size =
        std::snprintf(line.data(), line.size(),
                      "{\"seq\":%llu,\"control_us\":%llu,\"session\":%llu,\"request\":%llu,\"level\":%u,\"category\":%u,\"id\":%u,\"sample_valid\":%s,\"sample\":%llu,\"message\":\"%s\"}\n",
                      static_cast<unsigned long long>(record.sequence), static_cast<unsigned long long>(record.control_time_us), static_cast<unsigned long long>(record.session),
                      static_cast<unsigned long long>(record.request), static_cast<unsigned>(record.level), static_cast<unsigned>(record.category), static_cast<unsigned>(record.message_id),
                      record.sample_position_valid ? "true" : "false", static_cast<unsigned long long>(record.sample_position), escaped.data());

    if (size <= 0 || static_cast<std::size_t>(size) >= line.size())
    {
        return {StatusCode::buffer_too_small, "Diagnostic serialization overflow"};
    }

    const auto bytes = static_cast<std::size_t>(size);

    if (mFileBytes + bytes > mRotationBytes)
    {
        if (const auto rotated = rotate(); !rotated.is_ok())
        {
            return rotated;
        }
    }

    if (std::fwrite(line.data(), 1U, bytes, mFile) != bytes || std::fflush(mFile) != 0)
    {
        return {StatusCode::io_error, "Diagnostic file write failed"};
    }

    mFileBytes += bytes;
    return Status::success();
}

} // namespace modem_app
