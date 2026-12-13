/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "radio_settings_store.hpp"

#include "radio_models.hpp"

#include "platform/file_io.hpp"

#include <array>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

constexpr std::string_view version{"radio-settings-3"};
constexpr std::string_view previous_version{"radio-settings-2"}; // as 3 without the data input
constexpr std::string_view legacy_version{"radio-settings-1"};
constexpr std::size_t maximum_settings_bytes = 1024U;
constexpr std::size_t maximum_device_bytes = 31U;
// Generous for any model identifier, and far below the file bound.
constexpr std::size_t maximum_model_bytes = 64U;
constexpr std::uint8_t ic9100_civ_address = 0x7CU;
constexpr unsigned int maximum_civ_address = 0xFFU;

template <typename Enum> bool enum_value(std::istream& input, Enum& value, Enum last)
{
    unsigned int number{};
    if (!(input >> number) || number > static_cast<unsigned int>(last))
    {
        return false;
    }
    value = static_cast<Enum>(number);
    return true;
}

} // namespace

bool valid_radio_setup(const RadioSetupDraft& setup) noexcept
{
    // What every radio here shares: a port name that fits, 8N1, no flow control, CAT keying.
    const bool common = !setup.device.empty() && setup.device.size() <= maximum_device_bytes && setup.device.find('\0') == std::string::npos && setup.framing == SerialFraming::n81 &&
                        setup.flow_control == SerialFlowControl::none && setup.ptt == PttMethod::cat && setup.ptt_device.empty() && !setup.antenna_switch;
    if (setup.model_id == icom_ic9100_model_id)
    {
        return common && (!setup.civ_address || *setup.civ_address == ic9100_civ_address) && (setup.baud == 9600U || setup.baud == 19200U) && setup.data_input.empty();
    }
    if (setup.model_id == yaesu_ft817_model_id)
    {
        // No bus address, no tuner, and one of the two audio paths.
        return common && !setup.civ_address && (setup.baud == 4800U || setup.baud == 9600U || setup.baud == 38400U) && !setup.tuner_control &&
               (setup.data_input == ft817_data_jack_input || setup.data_input == ft817_microphone_input);
    }
    return false;
}

ModuleResult<RadioSetupDraft> load_radio_settings(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return std::unexpected(ModuleStatus::empty);
    }
    std::error_code error;
    if (!std::filesystem::exists(path, error))
    {
        return std::unexpected(error ? ModuleStatus::failed : ModuleStatus::empty);
    }
    std::array<char, maximum_settings_bytes> buffer{};
    const auto loaded = read_text_file(path, buffer);
    if (!loaded)
    {
        return std::unexpected(ModuleStatus::failed);
    }
    std::istringstream input(std::string(buffer.data(), loaded.value()));
    input.imbue(std::locale::classic());
    std::string header;
    RadioSetupDraft setup{};
    unsigned int address_present{};
    unsigned int address{};
    unsigned long long baud{};
    if (!(input >> header) || (header != version && header != previous_version && header != legacy_version) || !(input >> std::quoted(setup.model_id)) || setup.model_id.size() > maximum_model_bytes ||
        !(input >> std::quoted(setup.device)) || setup.device.size() > maximum_device_bytes || !(input >> address_present) || address_present > 1U ||
        (address_present == 1U && (!(input >> address) || address > maximum_civ_address)) || !(input >> baud) || baud > 115200U || !enum_value(input, setup.framing, SerialFraming::o71) ||
        !enum_value(input, setup.flow_control, SerialFlowControl::xon_xoff) || !enum_value(input, setup.ptt, PttMethod::dtr))
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    if (header == version || header == previous_version)
    {
        unsigned int use_tuner{};
        if (!(input >> use_tuner) || use_tuner > 1U)
        {
            return std::unexpected(ModuleStatus::invalid);
        }
        setup.tuner_control = use_tuner == 1U;
    }
    if (header == version && (!(input >> std::quoted(setup.data_input)) || setup.data_input.size() > maximum_model_bytes))
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    if ((input >> std::ws).peek() != std::char_traits<char>::eof())
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    if (address_present == 1U)
    {
        setup.civ_address = static_cast<std::uint8_t>(address);
    }
    setup.baud = static_cast<std::uint32_t>(baud);
    if (!valid_radio_setup(setup))
    {
        return std::unexpected(ModuleStatus::invalid);
    }
    return setup;
}

ModuleStatus save_radio_settings(const std::filesystem::path& path, const RadioSetupDraft& setup)
{
    if (!valid_radio_setup(setup))
    {
        return ModuleStatus::invalid;
    }
    if (path.empty())
    {
        return ModuleStatus::ok;
    }
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << version << '\n'
           << std::quoted(setup.model_id) << '\n'
           << std::quoted(setup.device) << '\n';
    if (setup.civ_address)
    {
        output << "1 " << static_cast<unsigned int>(*setup.civ_address) << '\n';
    }
    else
    {
        output << "0\n";
    }
    output << setup.baud << '\n'
           << static_cast<unsigned int>(setup.framing) << ' ' << static_cast<unsigned int>(setup.flow_control) << ' ' << static_cast<unsigned int>(setup.ptt) << '\n'
           << (setup.tuner_control ? 1U : 0U) << '\n'
           << std::quoted(setup.data_input) << '\n';
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const auto text = output.str();
    return !error && text.size() < maximum_settings_bytes && write_text_file_atomic(path, text).is_ok() ? ModuleStatus::ok : ModuleStatus::failed;
}

} // namespace modem_app::terminal
