/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>

namespace modem_modules
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

// The Recording provider's file seam: exclusive creation, sequential writes,
// positioned header patches, flush and close, each checked. The seam exists
// so Stop/flush failure and committed-count accounting are provable in
// fixtures without touching a real disk fault; the CRT implementation below
// is the production path.
class RecordingIo
{
public:
    RecordingIo(const RecordingIo&) = delete;
    RecordingIo& operator=(const RecordingIo&) = delete;
    virtual ~RecordingIo() noexcept = default;

    // Creates a NEW file; an existing file is never replaced.
    [[nodiscard]] virtual Status create_exclusive(const char* absolute_utf8_path) noexcept = 0;
    [[nodiscard]] virtual bool is_open() const noexcept = 0;
    // Returns the bytes ACTUALLY written, which a full disk can leave short
    // of the request: the owner accounts the real prefix, never a whole-or-
    // nothing guess. A hard failure with nothing written is the error.
    [[nodiscard]] virtual Result<std::size_t> write_sequential(std::span<const std::byte> bytes) noexcept = 0;
    // Overwrites exactly these bytes at the absolute offset (header patch),
    // leaving the sequential position where finalize expects no further data.
    [[nodiscard]] virtual Status patch(std::uint64_t offset, std::span<const std::byte> bytes) noexcept = 0;
    [[nodiscard]] virtual Status flush() noexcept = 0;
    [[nodiscard]] virtual Status close() noexcept = 0;

protected:
    RecordingIo() noexcept = default;
};

// The production CRT path. "wbx" fails when the file exists, so Start never
// replaces an earlier recording.
class CrtRecordingIo final : public RecordingIo
{
public:
    CrtRecordingIo() noexcept = default;

    ~CrtRecordingIo() noexcept override
    {
        if (mFile != nullptr)
        {
            static_cast<void>(std::fclose(mFile));
        }
    }

    // Defined out of line: on Windows the UTF-8 path converts checked to the
    // wide CRT open, so non-ASCII recording paths work correctly.
    [[nodiscard]] Status create_exclusive(const char* absolute_utf8_path) noexcept override;

    [[nodiscard]] bool is_open() const noexcept override { return mFile != nullptr; }

    [[nodiscard]] Result<std::size_t> write_sequential(std::span<const std::byte> bytes) noexcept override
    {
        if (mFile == nullptr)
        {
            return Status{StatusCode::unavailable, "recording file is not open"};
        }

        const std::size_t written = std::fwrite(bytes.data(), 1U, bytes.size(), mFile);

        if (written == 0U && !bytes.empty())
        {
            return Status{StatusCode::io_error, "recording write failed"};
        }

        return written; // a short count is the truthful written prefix
    }

    [[nodiscard]] Status patch(std::uint64_t offset, std::span<const std::byte> bytes) noexcept override
    {
        if (mFile == nullptr)
        {
            return {StatusCode::unavailable, "recording file is not open"};
        }

        if (std::fseek(mFile, static_cast<long>(offset), SEEK_SET) != 0)
        {
            return {StatusCode::io_error, "recording header patch seek failed"};
        }

        if (std::fwrite(bytes.data(), 1U, bytes.size(), mFile) != bytes.size())
        {
            return {StatusCode::io_error, "recording header patch failed"};
        }

        return Status::success();
    }

    [[nodiscard]] Status flush() noexcept override
    {
        if (mFile == nullptr)
        {
            return {StatusCode::unavailable, "recording file is not open"};
        }

        return std::fflush(mFile) == 0 ? Status::success() : Status{StatusCode::io_error, "recording flush failed"};
    }

    [[nodiscard]] Status close() noexcept override
    {
        if (mFile == nullptr)
        {
            return Status::success(); // an already closed file closes again
        }

        const int closed = std::fclose(mFile);
        mFile = nullptr; // the CRT consumes the handle whatever it returns
        return closed == 0 ? Status::success() : Status{StatusCode::io_error, "recording close failed"};
    }

private:
    std::FILE* mFile{};
};

} // namespace modem_modules
