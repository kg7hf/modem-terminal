/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The Windows serial port under the remote station provider.
//
// 50K view: one COM port opened exclusively, with the transport-reset handshake
// the ALE1 wire reference requires before any frame: DTR and RTS low, a purge of both
// directions, DTR and RTS high. Reads and writes never wait for the modem.
//
// Detailed view: the port is opened with no sharing, 115200 8N1 (the rate does not
// matter to a USB CDC modem), no flow control and both control lines initially low.
// RTS mirrors DTR because UART stations such as SK-AM64 carry RTS but no DTR;
// CDC stations ignore RTS. Neither line means radio PTT or processor reset. Reads return at once with
// whatever has arrived. A write is given a short timeout and reports how much was
// taken, so the caller keeps the rest. A failed read or write marks the port failed
// and the owner closes it; nothing is retried here.
//
// 5th-grade view: this is the plug in the wall. It can flick the
// "hello" switch and pass bytes along, and has no idea what they mean.

#include "modules/station/ale_remote/remote_client.hpp"
#include "modules/station/ale_remote/serial_port_win_api.hpp"

#include <array>
#include <string>

namespace modem_app::remote
{

class WinSerialPort final : public SerialTransport
{
public:
    WinSerialPort() noexcept = default;
    // Internal platform-call seam: every supplied function must be valid. The
    // table is copied; normal construction uses the actual Win32 functions.
    explicit WinSerialPort(WinSerialApi api) noexcept : mApi(api) {}
    ~WinSerialPort() noexcept;
    WinSerialPort(const WinSerialPort&) = delete;
    WinSerialPort& operator=(const WinSerialPort&) = delete;

    [[nodiscard]] bool open(std::string_view port) noexcept override;
    [[nodiscard]] bool reset() noexcept override;
    [[nodiscard]] Transfer read(std::span<std::byte> out) noexcept override;
    [[nodiscard]] Transfer write(std::span<const std::byte> data) noexcept override;
    void close() noexcept override;
    [[nodiscard]] std::string_view error() const noexcept override { return mError.data(); }

private:
    void set_error(std::string_view text, unsigned long code) noexcept;
    WinSerialApi mApi{};
    void* mHandle{};
    std::array<char, 160U> mError{};
};

} // namespace modem_app::remote
