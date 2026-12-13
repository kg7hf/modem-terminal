/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "serial_port_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>

namespace modem_app::remote
{

namespace
{

// The pause that lets both low control transfers finish before the purge.
constexpr DWORD control_low_settle_ms = 100U;

HANDLE as_handle(void* value) noexcept
{
    return static_cast<HANDLE>(value);
}

} // namespace

WinSerialPort::~WinSerialPort() noexcept
{
    close();
}

void WinSerialPort::set_error(std::string_view text, unsigned long code) noexcept
{
    std::snprintf(mError.data(), mError.size(), "%.*s (Windows error %lu).", static_cast<int>(text.size()), text.data(), code);
}

bool WinSerialPort::open(std::string_view port) noexcept
{
    close();
    mError.fill('\0');
    // Ports above COM9 need the device namespace prefix; it is harmless below.
    std::array<char, 64U> path{};
    std::snprintf(path.data(), path.size(), "\\\\.\\%.*s", static_cast<int>(std::min<std::size_t>(port.size(), 32U)), port.data());
    const HANDLE handle = mApi.CreateFileA(path.data(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        const auto code = mApi.GetLastError();
        set_error(code == ERROR_ACCESS_DENIED ? "The port is in use by another program" : (code == ERROR_FILE_NOT_FOUND ? "The port does not exist" : "The port could not be opened"), code);
        return false;
    }
    mHandle = handle;
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!mApi.GetCommState(handle, &dcb))
    {
        set_error("The port's state could not be read", mApi.GetLastError());
        close();
        return false;
    }
    dcb.BaudRate = CBR_115200;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fDtrControl = DTR_CONTROL_DISABLE; // Driven by reset() only.
    dcb.fRtsControl = RTS_CONTROL_DISABLE; // Mirrors DTR for UART stations without a DTR wire.
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fErrorChar = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;
    if (!mApi.SetCommState(handle, &dcb))
    {
        set_error("The port could not be configured", mApi.GetLastError());
        close();
        return false;
    }
    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = MAXDWORD; // Return at once with what has arrived.
    timeouts.ReadTotalTimeoutMultiplier = 0;
    timeouts.ReadTotalTimeoutConstant = 0;
    timeouts.WriteTotalTimeoutMultiplier = 0;
    timeouts.WriteTotalTimeoutConstant = 100;
    if (!mApi.SetCommTimeouts(handle, &timeouts))
    {
        set_error("The port's timeouts could not be set", mApi.GetLastError());
        close();
        return false;
    }
    static_cast<void>(mApi.SetupComm(handle, 32768U, 32768U));
    return true;
}

bool WinSerialPort::reset() noexcept
{
    if (mHandle == nullptr)
    {
        set_error("The port is not open", 0U);
        return false;
    }
    const HANDLE handle = as_handle(mHandle);
    if (!mApi.EscapeCommFunction(handle, CLRDTR))
    {
        set_error("DTR could not be lowered", mApi.GetLastError());
        return false;
    }
    if (!mApi.EscapeCommFunction(handle, CLRRTS))
    {
        set_error("RTS could not be lowered", mApi.GetLastError());
        return false;
    }
    mApi.Sleep(control_low_settle_ms);
    if (!mApi.PurgeComm(handle, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT))
    {
        set_error("The port could not be purged", mApi.GetLastError());
        return false;
    }
    if (!mApi.EscapeCommFunction(handle, SETDTR))
    {
        set_error("DTR could not be raised", mApi.GetLastError());
        return false;
    }
    if (!mApi.EscapeCommFunction(handle, SETRTS))
    {
        set_error("RTS could not be raised", mApi.GetLastError());
        return false;
    }
    return true;
}

SerialTransport::Transfer WinSerialPort::read(std::span<std::byte> out) noexcept
{
    if (mHandle == nullptr)
    {
        return {0U, false};
    }
    DWORD got = 0U;
    if (!mApi.ReadFile(as_handle(mHandle), out.data(), static_cast<DWORD>(out.size()), &got, nullptr))
    {
        set_error("The port could not be read", mApi.GetLastError());
        return {0U, false};
    }
    return {got, true};
}

SerialTransport::Transfer WinSerialPort::write(std::span<const std::byte> data) noexcept
{
    if (mHandle == nullptr)
    {
        return {0U, false};
    }
    DWORD put = 0U;
    if (!mApi.WriteFile(as_handle(mHandle), data.data(), static_cast<DWORD>(data.size()), &put, nullptr))
    {
        set_error("The port could not be written", mApi.GetLastError());
        return {0U, false};
    }
    return {put, true};
}

void WinSerialPort::close() noexcept
{
    if (mHandle != nullptr)
    {
        // Leave DTR and RTS as they are: closing the port is not a station or processor reset.
        mApi.CloseHandle(as_handle(mHandle));
        mHandle = nullptr;
    }
}

} // namespace modem_app::remote
