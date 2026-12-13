/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "radio_panel_contract.hpp"

#include "terminal/module.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace modem_app::terminal
{

// The radios this package can actually drive, each described by what its
// provider applies today and nothing more. The Settings page offers only
// these lists, so an option no backend applies never looks configured.
//
// Icom IC-9100 over the Icom CI-V provider: the provider binds a port and
// one of two speeds (9600 or 19200), talks to address 7Ch, keys by CI-V
// command, and tunes USB with read-back from 1.8 to 54 MHz. It does not
// select the data input or drive an antenna switch. Its tuner option checks
// that the tuner is in line before reporting transmit readiness. The
// serial framing is the CI-V interface's fixed 8N1 with no flow control.
inline constexpr const char* icom_ic9100_model_id = "icom-ic9100";

// Yaesu FT-817 over CAT through the same provider: it binds a port and one of
// three speeds (4800, 9600 or 38400, the radio's Menu 14), keys by CAT command
// confirmed by reading the transmit status, and tunes with read-back from 1.8
// to 54 MHz in 10 Hz steps. Modem audio reaches it through the DATA jack (DIG
// mode, with Menu 26 on USER-U and Menus 24 and 27 at zero) or the microphone
// jack (USB mode); the provider sets that mode and keys only in it, and not
// while Menu 07 selects the REAR antenna for the band. It has no antenna tuner,
// and scans run simplex. The serial framing is 8N1 with no flow control.
inline constexpr const char* yaesu_ft817_model_id = "yaesu-ft817";
inline constexpr const char* ft817_data_jack_input = "DATA jack (DIG)";
inline constexpr const char* ft817_microphone_input = "Microphone jack (USB)";

[[nodiscard]] inline RadioModelChoice icom_ic9100_choice()
{
    RadioModelChoice choice{};
    choice.id = icom_ic9100_model_id;
    choice.name = "Icom IC-9100 (CI-V)";
    choice.default_civ_address = std::uint8_t{0x7CU};
    choice.civ_address_editable = false;
    choice.baud_rates = {9600U, 19200U};
    choice.framings = {SerialFraming::n81};
    choice.flow_controls = {SerialFlowControl::none};
    choice.ptt_methods = {PttMethod::cat};
    choice.sends_commands = true;
    choice.tuner_control = true;
    choice.antenna_switch = false;
    return choice;
}

[[nodiscard]] inline RadioModelChoice yaesu_ft817_choice()
{
    RadioModelChoice choice{};
    choice.id = yaesu_ft817_model_id;
    choice.name = "Yaesu FT-817 (CAT)";
    choice.data_inputs = {ft817_data_jack_input, ft817_microphone_input};
    choice.baud_rates = {4800U, 9600U, 38400U};
    choice.framings = {SerialFraming::n81};
    choice.flow_controls = {SerialFlowControl::none};
    choice.ptt_methods = {PttMethod::cat};
    choice.sends_commands = true;
    choice.tuner_control = false;
    choice.antenna_switch = false;
    return choice;
}

[[nodiscard]] inline std::vector<RadioModelChoice> supported_radio_models()
{
    return {icom_ic9100_choice(), yaesu_ft817_choice()};
}

// The name the Radio tab shows for the radio a setup names. A setup without a known
// model shows the IC-9100, the radio every setup meant before others were offered.
[[nodiscard]] inline std::string radio_display_name(std::string_view model_id)
{
    for (const auto& model : supported_radio_models())
    {
        if (model.id == model_id)
        {
            return model.name;
        }
    }
    return icom_ic9100_choice().name;
}

// The provider's model for a stored model id (anything but the FT-817 is the IC-9100).
[[nodiscard]] inline RadioModel radio_model_for(std::string_view model_id) noexcept
{
    return model_id == yaesu_ft817_model_id ? RadioModel::yaesu_ft817 : RadioModel::icom_ic9100;
}

[[nodiscard]] inline RadioAudioPath radio_audio_path_for(std::string_view data_input) noexcept
{
    return data_input == ft817_microphone_input ? RadioAudioPath::microphone_jack : RadioAudioPath::data_jack;
}

} // namespace modem_app::terminal
