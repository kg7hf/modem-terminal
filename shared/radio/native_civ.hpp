/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "platform/native_serial_port.hpp"
#include "radio_control/icom/icom_civ.hpp"
#include "radio_control/serial_link.hpp"
#include "radio_control/std_clock.hpp"
#include "shared/radio/radio_status.hpp"

namespace modem_app
{

// The native composition of the CI-V seam. Open fixes the CI-V serial shape:
// control lines are NEVER asserted (RTS/DTR key PTT on this interface) and
// writes use the protocol's short timeout, not the native 5 s default.
class NativeCivSerialLink final : public radio_control::SerialLink
{
public:
    NativeCivSerialLink() noexcept = default;

    [[nodiscard]] radio_control::Status open(const char* device, std::uint32_t baud) noexcept override
    {
        NativeSerialOptions options{};
        options.assert_control_lines = false;
        options.write_timeout_ms = 100U;
        return to_radio(mPort.open(device, baud, options));
    }

    [[nodiscard]] bool is_open() const noexcept override { return mPort.is_open(); }
    [[nodiscard]] radio_control::Result<std::size_t> read_available(std::span<std::byte> output) noexcept override { return to_radio(mPort.read_available(output)); }
    [[nodiscard]] radio_control::Status write_all(std::span<const std::byte> bytes) noexcept override { return to_radio(mPort.write_all(bytes)); }
    [[nodiscard]] radio_control::Status close_checked() noexcept override { return to_radio(mPort.close_checked()); }

private:
    NativeSerialPort mPort{};
};

// Default construction for native consumers. Only the borrowed protocol
// reference is exposed: the link stays private so no caller can bypass the
// serialized CI-V transactions, and the link and clock precede the protocol
// member so they outlive the IcomCiv destructor's best-effort unkey.
class NativeIcomCiv
{
public:
    NativeIcomCiv() noexcept = default;
    NativeIcomCiv(const NativeIcomCiv&) = delete;
    NativeIcomCiv& operator=(const NativeIcomCiv&) = delete;

    [[nodiscard]] radio_control::IcomCiv& civ() noexcept { return mCiv; }

private:
    NativeCivSerialLink mLink{};
    radio_control::StdClock mClock{};
    radio_control::IcomCiv mCiv{mLink, mClock};
};

} // namespace modem_app
