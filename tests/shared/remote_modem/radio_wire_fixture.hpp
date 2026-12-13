/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The radio records of ALE1 1.1 as the embedded modem writes them, for tests.
//
// The writer below is written out by hand from the firmware's own
// (modem-firmware-full services/ale_station/endpoint_radio.cpp, write_model and
// answer_read_radio, at 7b8cd9f) and shares nothing with the decoder under test,
// so a round trip here checks the decoder against the firmware's layout and not
// against itself. The records themselves (that firmware's catalog) are in
// tests/shared/station/radio_records_fixture.hpp.

#include "shared/remote_modem/ale1_wire.hpp"
#include "tests/shared/station/radio_records_fixture.hpp"

namespace modem_test
{

inline void write_radio_setup_bytes(modem_app::remote::Writer& out, const modem_app::station::RadioSetup& setup)
{
    out.u16(setup.model);
    out.u32(setup.baud);
    out.u8(setup.stop_bits);
    out.u8(setup.ptt);
    out.u8(setup.civ_address ? 1U : 0U);
    if (setup.civ_address)
    {
        out.u8(*setup.civ_address);
    }
    out.u8(setup.use_tuner ? 1U : 0U);
    out.u8(setup.audio_path);
}

inline void write_radio_model_bytes(modem_app::remote::Writer& out, const modem_app::station::RadioModel& model)
{
    out.u16(model.model);
    out.text(model.name.view());
    out.u8(model.protocol);
    out.u8(static_cast<std::uint8_t>(model.bauds.size()));
    for (const auto baud : model.bauds.values())
    {
        out.u32(baud);
    }
    out.u32(model.default_baud);
    out.u8(model.stop_bits);
    out.u8(model.default_stop_bits);
    out.u8(model.ptt_methods);
    out.u8(model.civ_address ? 1U : 0U);
    if (model.civ_address)
    {
        out.u8(*model.civ_address);
    }
    out.u8(model.tuner ? 1U : 0U);
    out.u8(model.audio_paths);
    out.u8(model.usb_auto ? 1U : 0U);
}

// The completed ReadRadio body, without its Outcome.
inline void write_radio_info_bytes(modem_app::remote::Writer& out, const modem_app::station::RadioInfo& info)
{
    out.u8(static_cast<std::uint8_t>(info.catalog.size()));
    for (const auto& model : info.catalog.values())
    {
        write_radio_model_bytes(out, model);
    }
    out.u8(info.saved ? 1U : 0U);
    if (info.saved)
    {
        out.u64(info.saved->revision);
        write_radio_setup_bytes(out, info.saved->setup);
    }
    out.u8(static_cast<std::uint8_t>(info.binding.state));
    out.u16(info.binding.model);
    out.u16(info.binding.usb_vid);
    out.u16(info.binding.usb_pid);
    out.u8(info.binding.port);
    out.u8(static_cast<std::uint8_t>(info.binding.radio_state));
    out.text(info.binding.reason.view());
    out.u8(info.apply_available ? 1U : 0U);
    out.u16(static_cast<std::uint16_t>(info.apply_inhibit));
}

} // namespace modem_test
