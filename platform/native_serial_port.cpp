/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "platform/native_serial_port.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <string_view>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#endif

#include "modem/common/status.hpp"

namespace modem_app
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

namespace
{

#if defined(_WIN32)
constexpr std::uintptr_t invalid_serial_handle =
    static_cast<std::uintptr_t>(-1);

HANDLE native_handle(std::uintptr_t handle) noexcept
{
    return reinterpret_cast<HANDLE>(handle);
}
#else
constexpr std::uintptr_t invalid_serial_handle =
    static_cast<std::uintptr_t>(-1);

int native_handle(std::uintptr_t handle) noexcept
{
    return static_cast<int>(handle);
}

speed_t baud_constant(std::uint32_t baud_rate) noexcept
{
    return baud_rate == 115200U ? B115200 : baud_rate == 19200U ? B19200 : baud_rate == 9600U ? B9600 : static_cast<speed_t>(0);
}
#endif

} // namespace

NativeSerialPort::~NativeSerialPort() noexcept
{
    close();
}

Status NativeSerialPort::open(const char* device, std::uint32_t baud_rate, NativeSerialOptions options) noexcept
{
    // Any retained handle refuses a reopen, including the raw handle of an
    // open whose configuration failed: that handle must be retired through
    // close_checked() first, and the refusal is what keeps a retrying caller
    // from ever writing to an unconfigured endpoint.
    if (mHandle != invalid_serial_handle || device == nullptr || device[0] == '\0')
    {
        return {StatusCode::invalid_argument,
                "invalid or repeated native serial-port open"};
    }

#if defined(_WIN32)
    std::array<char, 260U> path{};
    const bool extended = std::string_view{device}.starts_with("\\\\.\\");
    const int written = extended ?
        std::snprintf(path.data(), path.size(), "%s", device) :
        std::snprintf(path.data(), path.size(), "\\\\.\\%s", device);

    if (written < 0 || static_cast<std::size_t>(written) >= path.size())
    {
        return {StatusCode::invalid_argument, "native serial device path is too long"};
    }

    const HANDLE opened = CreateFileA(path.data(), GENERIC_READ | GENERIC_WRITE,
                                      0, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);

    if (opened == INVALID_HANDLE_VALUE)
    {
        return {StatusCode::unavailable, "native serial device open failed"};
    }

    mHandle = reinterpret_cast<std::uintptr_t>(opened);
    DCB settings{};
    settings.DCBlength = sizeof(settings);

    if (GetCommState(opened, &settings) == 0)
    {
        // Checked rollback: a failed close retains the raw, unready handle
        // for the owner's checked retirement; no caller can write through it.
        static_cast<void>(close_checked());
        return {StatusCode::io_error, "native serial settings read failed"};
    }

    settings.BaudRate = baud_rate;
    settings.fBinary = TRUE;
    settings.fParity = FALSE;
    settings.fOutxCtsFlow = FALSE;
    settings.fOutxDsrFlow = FALSE;
    settings.fDtrControl = options.assert_control_lines ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
    settings.fDsrSensitivity = FALSE;
    settings.fTXContinueOnXoff = TRUE;
    settings.fOutX = FALSE;
    settings.fInX = FALSE;
    settings.fErrorChar = FALSE;
    settings.fNull = FALSE;
    settings.fRtsControl = options.assert_control_lines ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
    settings.fAbortOnError = FALSE;
    settings.ByteSize = 8;
    settings.Parity = NOPARITY;
    settings.StopBits = ONESTOPBIT;

    if (SetCommState(opened, &settings) == 0)
    {
        static_cast<void>(close_checked());
        return {StatusCode::io_error, "native serial configuration failed"};
    }

    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.WriteTotalTimeoutConstant = options.write_timeout_ms;

    if (SetCommTimeouts(opened, &timeouts) == 0)
    {
        static_cast<void>(close_checked());
        return {StatusCode::io_error, "native serial timeout setup failed"};
    }

    static_cast<void>(PurgeComm(opened, PURGE_RXCLEAR | PURGE_TXCLEAR));
#else
    const auto speed = baud_constant(baud_rate);

    if (!options.assert_control_lines)
    {
        // CI-V's control-line policy is currently implemented on Windows only.
        return {StatusCode::unavailable, "CAT control-line configuration is not implemented on this platform"};
    }

    if (speed == static_cast<speed_t>(0))
    {
        return {StatusCode::invalid_argument, "unsupported native serial baud rate"};
    }

    const int opened = ::open(device, O_RDWR | O_NOCTTY | O_NONBLOCK);

    if (opened < 0)
    {
        return {StatusCode::unavailable, "native serial device open failed"};
    }

    mHandle = static_cast<std::uintptr_t>(opened);
    termios settings{};

    if (tcgetattr(opened, &settings) != 0)
    {
        static_cast<void>(close_checked());
        return {StatusCode::io_error, "native serial settings read failed"};
    }

    cfmakeraw(&settings);
    static_cast<void>(cfsetispeed(&settings, speed));
    static_cast<void>(cfsetospeed(&settings, speed));
    settings.c_cflag |= static_cast<tcflag_t>(CLOCAL | CREAD);
    settings.c_cflag &= static_cast<tcflag_t>(~CSTOPB);
    settings.c_cflag &= static_cast<tcflag_t>(~CRTSCTS);

    if (tcsetattr(opened, TCSANOW, &settings) != 0)
    {
        static_cast<void>(close_checked());
        return {StatusCode::io_error, "native serial configuration failed"};
    }

    static_cast<void>(tcflush(opened, TCIOFLUSH));
#endif

    mReady = true;
    return Status::success();
}

Status NativeSerialPort::close_checked() noexcept
{
    if (mHandle == invalid_serial_handle)
    {
        return Status::success();
    }

#if defined(_WIN32)
    if (CloseHandle(native_handle(mHandle)) == 0)
    {
        // The live handle stays with the same owner for a retried close; its
        // readiness is unchanged, and open() refuses until it is retired.
        return {StatusCode::io_error, "native serial close failed; handle retained"};
    }

    mHandle = invalid_serial_handle;
    mReady = false;
    return Status::success();
#else
    // POSIX close consumes the descriptor even when it reports failure, so a
    // retry would act on someone else's descriptor: invalidate unconditionally.
    const int result = ::close(native_handle(mHandle));
    mHandle = invalid_serial_handle;
    mReady = false;
    return result == 0 ? Status::success() : Status{StatusCode::io_error, "native serial close failed; descriptor consumed"};
#endif
}

Result<std::size_t> NativeSerialPort::read_available(
    std::span<std::byte> output) noexcept
{
    if (!is_open() || output.empty())
    {
        return Status{StatusCode::invalid_argument,
                      "native serial read requires an open port and output"};
    }

#if defined(_WIN32)
    DWORD received{};
    const auto request = static_cast<DWORD>(std::min<std::size_t>(
        output.size(), std::numeric_limits<DWORD>::max()));

    if (ReadFile(native_handle(mHandle), output.data(), request, &received,
                 nullptr) == 0)
    {
        return Status{StatusCode::io_error, "native serial read failed"};
    }

    return static_cast<std::size_t>(received);
#else
    const ssize_t received = ::read(native_handle(mHandle), output.data(),
                                    output.size());

    if (received < 0)
    {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        {
            return static_cast<std::size_t>(0U);
        }

        return Status{StatusCode::io_error, "native serial read failed"};
    }

    return static_cast<std::size_t>(received);
#endif
}

Status NativeSerialPort::write_all(std::span<const std::byte> bytes) noexcept
{
    if (!is_open())
    {
        return {StatusCode::unavailable, "native serial port is closed"};
    }

    std::size_t offset = 0U;

    while (offset < bytes.size())
    {
#if defined(_WIN32)
        DWORD sent{};
        const auto request = static_cast<DWORD>(std::min<std::size_t>(
            bytes.size() - offset, std::numeric_limits<DWORD>::max()));

        if (WriteFile(native_handle(mHandle), bytes.data() + offset, request,
                      &sent, nullptr) == 0 || sent == 0U)
        {
            return {StatusCode::io_error, "native serial write failed"};
        }

        offset += static_cast<std::size_t>(sent);
#else
        const ssize_t sent = ::write(native_handle(mHandle), bytes.data() + offset,
                                     bytes.size() - offset);

        if (sent < 0 && errno == EINTR)
        {
            continue;
        }

        if (sent <= 0)
        {
            return {StatusCode::io_error, "native serial write failed"};
        }

        offset += static_cast<std::size_t>(sent);
#endif
    }

    return Status::success();
}

void NativeSerialPort::close() noexcept
{
    if (mHandle == invalid_serial_handle)
    {
        mReady = false;
        return;
    }

#if defined(_WIN32)
    static_cast<void>(CloseHandle(native_handle(mHandle)));
#else
    static_cast<void>(::close(native_handle(mHandle)));
#endif
    mHandle = invalid_serial_handle;
    mReady = false;
}

bool NativeSerialPort::is_open() const noexcept
{
    return mReady;
}

} // namespace modem_app
