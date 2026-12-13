/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/diagnostics.hpp"
#include "modem/common/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace modem_app
{

// The local diagnostic file: one JSON line per record, rotated to a single
// "<path>.1" backup at 64 MiB. Used by the legacy collector and the logging
// provider alike, so both write the same bytes. Not thread-safe: one owner
// opens, writes and closes it, and never while holding a lock a producer needs.
class DiagnosticFileWriter
{
public:
    static constexpr std::size_t maximum_file_bytes = 64U * 1024U * 1024U;
    static constexpr std::size_t maximum_path_bytes = 255U;

    // The rotation size is fixed at 64 MiB in use; tests pass a small one.
    explicit DiagnosticFileWriter(std::size_t rotation_bytes = maximum_file_bytes) noexcept : mRotationBytes{rotation_bytes} {}
    ~DiagnosticFileWriter() noexcept;
    DiagnosticFileWriter(const DiagnosticFileWriter&) = delete;
    DiagnosticFileWriter& operator=(const DiagnosticFileWriter&) = delete;

    // The legacy behavior: opens `path` for writing, replacing what is there.
    [[nodiscard]] ::modem::common::Status open_replace(const char* path) noexcept;
    // Creates a NEW file and never replaces one: refuses with unavailable when
    // the path, or the "<path>.1" backup rotation would replace, already
    // exists. The path is UTF-8; on Windows it is converted to wide characters
    // and invalid UTF-8 is refused. Rotation then replaces only the backup this
    // file made itself.
    [[nodiscard]] ::modem::common::Status open_new(const char* absolute_utf8_path) noexcept;
    // Continue the same dedicated diagnostic journal across launches.
    // Keeps the existing file and counts its bytes towards rotation.
    [[nodiscard]] ::modem::common::Status open_append(const char* absolute_utf8_path) noexcept;
    [[nodiscard]] ::modem::common::Status write(const ::modem::common::DiagnosticRecord& record) noexcept;
    // Closes and forgets the handle whatever fclose reports: a failed close is
    // returned, but no handle remains to retry.
    [[nodiscard]] ::modem::common::Status close() noexcept;
    [[nodiscard]] bool is_open() const noexcept { return mFile != nullptr; }

private:
    [[nodiscard]] ::modem::common::Status set_paths(const char* path) noexcept;
    [[nodiscard]] ::modem::common::Status rotate() noexcept;
#if defined(_WIN32)
    [[nodiscard]] ::modem::common::Status convert_utf8_paths() noexcept;
#endif

    std::FILE* mFile{};
    std::array<char, 260U> mPath{};
    std::array<char, 264U> mBackup{};
    std::size_t mFileBytes{};
    std::size_t mRotationBytes{maximum_file_bytes};
    // Opened by open_new: rotation and reopen keep to the paths it checked.
    bool mNewFile{};
    bool mUtf8Paths{};
    // This file made the backup itself, so a later rotation may replace it.
    // Until then rotation never replaces a backup, whoever created it.
    bool mOwnsBackup{};
#if defined(_WIN32)
    std::array<wchar_t, 260U> mWidePath{};
    std::array<wchar_t, 264U> mWideBackup{};
#endif
};

} // namespace modem_app
