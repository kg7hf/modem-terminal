/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The one place radio_control::Status and modem::common::Status meet.
//
// The radio-control library keeps its own small Status so it depends on nothing but the C++
// standard library. Its StatusCode enumerators match modem::common::StatusCode one for one,
// and the terminal's seams (the module contract, the legacy ports) speak modem::common. A
// result crosses here, by name, and nowhere else.

#include "modem/common/status.hpp"
#include "radio_control/status.hpp"

#include <cstddef>

namespace modem_app
{

[[nodiscard]] constexpr ::modem::common::StatusCode to_modem(radio_control::StatusCode code) noexcept
{
    switch (code)
    {
    case radio_control::StatusCode::ok:
        return ::modem::common::StatusCode::ok;
    case radio_control::StatusCode::invalid_argument:
        return ::modem::common::StatusCode::invalid_argument;
    case radio_control::StatusCode::invalid_configuration:
        return ::modem::common::StatusCode::invalid_configuration;
    case radio_control::StatusCode::buffer_too_small:
        return ::modem::common::StatusCode::buffer_too_small;
    case radio_control::StatusCode::unavailable:
        return ::modem::common::StatusCode::unavailable;
    case radio_control::StatusCode::io_error:
        return ::modem::common::StatusCode::io_error;
    case radio_control::StatusCode::timeout:
        return ::modem::common::StatusCode::timeout;
    case radio_control::StatusCode::busy:
        return ::modem::common::StatusCode::busy;
    case radio_control::StatusCode::internal_error:
        return ::modem::common::StatusCode::internal_error;
    }

    return ::modem::common::StatusCode::internal_error;
}

[[nodiscard]] constexpr radio_control::StatusCode to_radio(::modem::common::StatusCode code) noexcept
{
    switch (code)
    {
    case ::modem::common::StatusCode::ok:
        return radio_control::StatusCode::ok;
    case ::modem::common::StatusCode::invalid_argument:
        return radio_control::StatusCode::invalid_argument;
    case ::modem::common::StatusCode::invalid_configuration:
        return radio_control::StatusCode::invalid_configuration;
    case ::modem::common::StatusCode::buffer_too_small:
        return radio_control::StatusCode::buffer_too_small;
    case ::modem::common::StatusCode::unavailable:
        return radio_control::StatusCode::unavailable;
    case ::modem::common::StatusCode::io_error:
        return radio_control::StatusCode::io_error;
    case ::modem::common::StatusCode::timeout:
        return radio_control::StatusCode::timeout;
    case ::modem::common::StatusCode::busy:
        return radio_control::StatusCode::busy;
    case ::modem::common::StatusCode::internal_error:
        return radio_control::StatusCode::internal_error;
    }

    return radio_control::StatusCode::internal_error;
}

// Messages are static strings on both sides, so the pointer crosses as it is.
[[nodiscard]] constexpr ::modem::common::Status to_modem(const radio_control::Status& status) noexcept
{
    return {to_modem(status.code), status.message};
}

[[nodiscard]] constexpr radio_control::Status to_radio(const ::modem::common::Status& status) noexcept
{
    return {to_radio(status.code), status.message};
}

[[nodiscard]] inline ::modem::common::Result<std::size_t> to_modem(const radio_control::Result<std::size_t>& result) noexcept
{
    if (result.has_value())
    {
        return result.value();
    }

    return to_modem(result.error());
}

[[nodiscard]] inline radio_control::Result<std::size_t> to_radio(const ::modem::common::Result<std::size_t>& result) noexcept
{
    if (result.has_value())
    {
        return result.value();
    }

    return to_radio(result.error());
}

} // namespace modem_app
