/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"



#include <cstddef>
#include <cstdint>
#include <span>

namespace modem_app
{

using ::modem::common::Result;
using ::modem::common::Status;


// Small native adapter for the byte-oriented USB CDC transport. Protocol and
// role handling remain in CdcMuxHostSession; this class owns only the OS handle.
struct NativeSerialOptions
{
    bool assert_control_lines{true};
    std::uint32_t write_timeout_ms{5000U};
};

class NativeSerialPort
{
public:
    NativeSerialPort() = default;
    ~NativeSerialPort() noexcept;
    NativeSerialPort(const NativeSerialPort&) = delete;
    NativeSerialPort& operator=(const NativeSerialPort&) = delete;

    // Refused while ANY handle is retained, including a raw one a failed open
    // left behind: reopening would need the retained handle closed first, and
    // a refusal here is what keeps a retrying caller from writing to an
    // endpoint whose configuration never completed.
    [[nodiscard]] Status open(const char* device, std::uint32_t baud_rate, NativeSerialOptions options = {}) noexcept;
    [[nodiscard]] Result<std::size_t> read_available(
        std::span<std::byte> output) noexcept;
    [[nodiscard]] Status write_all(std::span<const std::byte> bytes) noexcept;
    // Checked endpoint retirement, acting on the actual OS handle even when
    // is_open() is false because setup never completed. An already closed port
    // closes successfully again. On Windows a failed CloseHandle KEEPS the
    // live handle so the same owner retries close alone; on POSIX the close
    // call consumes the descriptor whatever it returns, so the handle is
    // always invalidated and never retried.
    [[nodiscard]] Status close_checked() noexcept;
    void close() noexcept;
    // Protocol readiness: true only after open() fully configured the port.
    // A raw handle retained by a failed open is NOT open here.
    [[nodiscard]] bool is_open() const noexcept;

private:
    std::uintptr_t mHandle{static_cast<std::uintptr_t>(-1)};
    bool mReady{false};
};

} // namespace modem_app
