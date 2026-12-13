/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_io.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#endif

namespace modem_modules
{

Status CrtRecordingIo::create_exclusive(const char* absolute_utf8_path) noexcept
{
    if (mFile != nullptr)
    {
        return {StatusCode::invalid_argument, "recording file is already open"};
    }

#if defined(_WIN32)
    // The narrow CRT open would read this as the ANSI code page: the checked
    // UTF-8 to wide conversion keeps non-ASCII recording paths correct, and
    // invalid UTF-8 is refused rather than reinterpreted.
    std::array<wchar_t, 1024U> wide{};
    const int converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, absolute_utf8_path, -1, wide.data(), static_cast<int>(wide.size()));

    if (converted <= 0)
    {
        return {StatusCode::invalid_argument, "recording path is not valid UTF-8 or is too long"};
    }

    mFile = _wfopen(wide.data(), L"wbx"); // exclusive: never replaces a file
#else
    mFile = std::fopen(absolute_utf8_path, "wbx");
#endif

    return mFile != nullptr ? Status::success() : Status{StatusCode::unavailable, "cannot create the recording file exclusively"};
}

} // namespace modem_modules
