/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The radio catalog of the embedded modem's firmware, as contract records, for
// tests: the IC-9100, the FT-817 and the RT1170 radio simulator
// (modem-firmware-full services/radio_select at 7b8cd9f), and what a modem with
// nothing saved and an IC-9100 attached reports.

#include "shared/station/ale_contract.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>

namespace modem_test
{

[[nodiscard]] inline modem_app::station::RadioModel radio_model(std::uint16_t id, std::string_view name, std::uint8_t protocol, std::initializer_list<std::uint32_t> bauds, std::uint32_t default_baud,
                                                                std::uint8_t stop_bits, std::uint8_t default_stop_bits, std::uint8_t ptt_methods, std::optional<std::uint8_t> civ_address, bool tuner,
                                                                std::uint8_t audio_paths, bool usb_auto)
{
    modem_app::station::RadioModel model{};
    model.model = id;
    static_cast<void>(model.name.assign(name));
    model.protocol = protocol;
    for (const auto baud : bauds)
    {
        static_cast<void>(model.bauds.push_back(baud));
    }
    model.default_baud = default_baud;
    model.stop_bits = stop_bits;
    model.default_stop_bits = default_stop_bits;
    model.ptt_methods = ptt_methods;
    model.civ_address = civ_address;
    model.tuner = tuner;
    model.audio_paths = audio_paths;
    model.usb_auto = usb_auto;
    return model;
}

[[nodiscard]] inline modem_app::station::RadioModel ic9100_radio_model()
{
    return radio_model(1U, "Icom IC-9100", 1U, {4800U, 9600U, 19200U}, 19200U, 0x01U, 1U, 0x01U, std::uint8_t{0x7CU}, true, 0x01U, true);
}

[[nodiscard]] inline modem_app::station::RadioModel ft817_radio_model()
{
    return radio_model(2U, "Yaesu FT-817", 2U, {4800U, 9600U, 38400U}, 4800U, 0x03U, 2U, 0x01U, std::nullopt, false, 0x06U, false);
}

[[nodiscard]] inline modem_app::station::RadioModel simulator_radio_model()
{
    return radio_model(3U, "RT1170 radio simulator", 1U, {19200U}, 19200U, 0x01U, 1U, 0x01U, std::uint8_t{0x7CU}, true, 0x01U, true);
}

// What a modem with nothing saved and an IC-9100 attached answers: the catalog,
// no record, the IC-9100 bound in receive, and Apply available.
[[nodiscard]] inline modem_app::station::RadioInfo board_radio_info()
{
    namespace st = modem_app::station;
    st::RadioInfo info{};
    static_cast<void>(info.catalog.push_back(ic9100_radio_model()));
    static_cast<void>(info.catalog.push_back(ft817_radio_model()));
    static_cast<void>(info.catalog.push_back(simulator_radio_model()));
    info.binding.state = st::RadioBindingState::bound;
    info.binding.model = 1U;
    info.binding.usb_vid = 0x10C4U;
    info.binding.usb_pid = 0xEA60U;
    info.binding.port = 0U;
    info.binding.radio_state = st::RadioControlState::receive;
    info.apply_available = true;
    info.apply_inhibit = st::Inhibit::none;
    return info;
}

} // namespace modem_test
