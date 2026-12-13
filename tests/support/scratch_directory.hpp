/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// =============================================================================
// scratch_directory - a directory of its own for the files one test process writes.
// =============================================================================
// catch_discover_tests turns every TEST_CASE into a ctest process of its own, and CI runs them
// with --parallel. A temp directory (or file) named alike in two processes is therefore a race:
// one test reads the file that another has just rewritten (a card of the harness tests came back
// "differs" instead of "unreadable" because a second test wrote the same name). A ScratchDirectory
// is named for its purpose, the process and a random token; it is made when it is constructed and
// removed with everything in it when it is destroyed, so nothing is left in the temp directory.
// =============================================================================
#pragma once

#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace modem_system_test
{

class ScratchDirectory
{
public:
    explicit ScratchDirectory(const std::string& purpose)
    {
        std::random_device entropy;
        const std::uint64_t token = (static_cast<std::uint64_t>(entropy()) << 32U) ^ static_cast<std::uint64_t>(entropy());
        std::array<char, 24> digits{};
        const auto written = std::to_chars(digits.data(), digits.data() + digits.size(), token, 16);
        std::error_code ignored;
        mPath = std::filesystem::temp_directory_path(ignored) / (purpose + "-" + std::to_string(process_id()) + "-" + std::string(digits.data(), written.ptr));
        std::filesystem::create_directories(mPath, ignored);
    }

    ~ScratchDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(mPath, ignored);
    }

    ScratchDirectory(const ScratchDirectory&) = delete;
    ScratchDirectory& operator=(const ScratchDirectory&) = delete;
    ScratchDirectory(ScratchDirectory&&) = delete;
    ScratchDirectory& operator=(ScratchDirectory&&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return mPath; }

private:
    [[nodiscard]] static long process_id() noexcept
    {
#ifdef _WIN32
        return static_cast<long>(_getpid());
#else
        return static_cast<long>(getpid());
#endif
    }

    std::filesystem::path mPath;
};

} // namespace modem_system_test
