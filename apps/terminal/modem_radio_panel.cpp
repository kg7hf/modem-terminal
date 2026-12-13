/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem_radio_panel.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace modem_app::terminal
{

namespace
{

[[nodiscard]] std::string hex(std::uint32_t value, unsigned digits)
{
    constexpr std::array<char, 16U> symbols{'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
    std::string text(digits, '0');
    for (unsigned index = 0U; index < digits; ++index)
    {
        text[digits - 1U - index] = symbols[(value >> (4U * index)) & 0x0FU];
    }
    return text;
}

[[nodiscard]] std::string_view control_state_text(station::RadioControlState state) noexcept
{
    switch (state)
    {
    case station::RadioControlState::disabled:
        return "off";
    case station::RadioControlState::disconnected:
        return "not connected";
    case station::RadioControlState::preparing:
        return "preparing to transmit";
    case station::RadioControlState::transmitting:
        return "transmitting";
    case station::RadioControlState::restoring:
        return "returning to receive";
    case station::RadioControlState::receive:
        return "in receive";
    case station::RadioControlState::fault:
        return "fault";
    case station::RadioControlState::unknown:
        break;
    }
    return "not known";
}

[[nodiscard]] std::string_view field_text(std::uint16_t field) noexcept
{
    switch (field)
    {
    case station::field_radio_model:
        return "radio model";
    case station::field_radio_baud:
        return "baud rate";
    case station::field_radio_stop_bits:
        return "stop bits";
    case station::field_radio_ptt:
        return "PTT method";
    case station::field_radio_civ_address:
        return "CI-V address";
    case station::field_radio_tuner:
        return "antenna tuner";
    case station::field_radio_audio_path:
        return "audio path";
    default:
        break;
    }
    return {};
}

// What the modem said of the device, appended to a binding line.
[[nodiscard]] std::string with_reason(std::string line, const station::RadioBinding& binding)
{
    if (!binding.reason.empty())
    {
        line += " The modem says: ";
        line += binding.reason.view();
        line += '.';
    }
    return line;
}

[[nodiscard]] std::string usb_text(const station::RadioBinding& binding)
{
    return "USB " + hex(binding.usb_vid, 4U) + ":" + hex(binding.usb_pid, 4U);
}

// The lowest choice a catalog mask offers, which is the one a newly chosen
// model starts with. The firmware's own default audio path is not on the wire.
[[nodiscard]] std::uint8_t lowest_offered(std::uint8_t bits) noexcept
{
    for (std::uint8_t bit = 0U; bit < 8U; ++bit)
    {
        if (station::radio_bit_offered(bits, bit))
        {
            return bit;
        }
    }
    return 0U;
}

// The draft's own value stays visible when the catalog does not offer it, so
// the page shows what is held and the check names the field.
void keep_current(std::vector<RadioChoice>& choices, std::uint32_t value, std::string text)
{
    const bool listed = std::ranges::any_of(choices, [value](const RadioChoice& choice) { return choice.value == value; });
    if (!listed)
    {
        choices.push_back({value, std::move(text) + " (not offered for this radio)"});
    }
}

[[nodiscard]] std::string stop_bits_text(std::uint8_t stop_bits)
{
    return stop_bits == 1U ? std::string{"1 stop bit"} : std::to_string(stop_bits) + " stop bits";
}

} // namespace

std::string radio_protocol_text(std::uint8_t protocol)
{
    switch (protocol)
    {
    case station::radio_protocol_icom_civ:
        return "Icom CI-V";
    case station::radio_protocol_yaesu_cat:
        return "Yaesu CAT";
    default:
        break;
    }
    return "protocol " + std::to_string(protocol);
}

std::string radio_ptt_text(std::uint8_t method)
{
    return method == station::radio_ptt_cat ? std::string{"CAT command"} : "PTT method " + std::to_string(method);
}

std::string radio_audio_path_text(std::uint8_t path)
{
    switch (path)
    {
    case station::radio_audio_own_usb:
        return "USB audio of the radio";
    case station::radio_audio_data_jack:
        return "DATA jack";
    case station::radio_audio_mic_jack:
        return "Microphone jack";
    default:
        break;
    }
    return "audio path " + std::to_string(path);
}

std::string radio_model_text(std::span<const station::RadioModel> catalog, std::uint16_t model)
{
    if (model == station::radio_model_automatic)
    {
        return "Automatic";
    }
    if (const auto* entry = station::find_radio_model(catalog, model))
    {
        return entry->name.empty() ? "Model " + std::to_string(model) : std::string{entry->name.view()};
    }
    return "Model " + std::to_string(model) + " (not in this modem's catalog)";
}

std::string radio_automatic_text(std::span<const station::RadioModel> catalog)
{
    std::string found;
    for (const auto& entry : catalog)
    {
        if (entry.usb_auto)
        {
            found += found.empty() ? "" : ", ";
            found += radio_model_text(catalog, entry.model);
        }
    }
    return "Automatic: the modem picks by USB identity (" + (found.empty() ? std::string{"no radio in its catalog is recognised that way"} : found) + ")";
}

std::string radio_setup_text(std::span<const station::RadioModel> catalog, const station::RadioSetup& setup)
{
    if (setup.model == station::radio_model_automatic)
    {
        return "automatic, picked by the modem from the USB identity";
    }
    std::string text = radio_model_text(catalog, setup.model);
    text += ": " + std::to_string(setup.baud) + " baud, " + stop_bits_text(setup.stop_bits) + ", PTT: " + radio_ptt_text(setup.ptt);
    if (setup.civ_address)
    {
        text += ", CI-V address " + hex(*setup.civ_address, 2U) + "h";
    }
    if (setup.use_tuner)
    {
        text += ", antenna tuner used";
    }
    text += ", audio: " + radio_audio_path_text(setup.audio_path);
    return text;
}

std::string radio_saved_text(const station::RadioInfo& info)
{
    if (!info.saved)
    {
        return "Nothing is saved on the modem. It runs automatic: it picks the radio by USB identity.";
    }
    return "Saved on the modem (revision " + std::to_string(info.saved->revision) + "): " + radio_setup_text(info.catalog.values(), info.saved->setup) + ".";
}

std::string radio_binding_text(const station::RadioInfo& info)
{
    const auto& binding = info.binding;
    const auto catalog = info.catalog.values();
    const bool named = binding.model != station::radio_model_automatic;
    switch (binding.state)
    {
    case station::RadioBindingState::none:
        return with_reason("No radio in use.", binding);
    case station::RadioBindingState::waiting:
        return with_reason("Waiting for " + (named ? radio_model_text(catalog, binding.model) : std::string{"a radio"}) + ": no device the setup accepts is attached to the modem.", binding);
    case station::RadioBindingState::bound:
        return with_reason("In use: " + radio_model_text(catalog, binding.model) + ", " + usb_text(binding) + ", control port " + std::to_string(binding.port) +
                               ". Radio control: " + std::string{control_state_text(binding.radio_state)} + ".",
                           binding);
    case station::RadioBindingState::refused:
        break;
    }
    return with_reason("Refused: " + (named ? radio_model_text(catalog, binding.model) : std::string{"a radio"}) + " (" + usb_text(binding) + ") is attached and could not be used.", binding);
}

std::string radio_field_errors_text(std::span<const station::FieldError> errors)
{
    std::string text;
    for (const auto& error : errors)
    {
        const auto name = field_text(error.field);
        text += text.empty() ? "" : "; ";
        text += name.empty() ? "field " + std::to_string(error.field) : std::string{name};
        text += error.status == station::Status::unsupported ? ": not offered for this radio" : ": not valid";
    }
    return text;
}

bool ModemRadioEditor::take(const ModemRadioView& view)
{
    if (!view.have_info)
    {
        // No records: there is nothing to draft on, whatever was drafted before.
        const bool dropped = mLoaded;
        mLoaded = false;
        mScope = view.edit_scope;
        mCatalog = {};
        mSaved = {};
        mDraft = {};
        return dropped;
    }
    const bool new_scope = !mLoaded || view.edit_scope != mScope;
    const bool unsent = mLoaded && mDraft != mSaved;
    mCatalog = view.info.catalog;
    mSaved = view.info.saved ? view.info.saved->setup : station::RadioSetup{}; // Nothing saved is automatic.
    mScope = view.edit_scope;
    mLoaded = true;
    if (new_scope || !unsent)
    {
        const bool replaced = new_scope || mDraft != mSaved;
        mDraft = mSaved;
        return replaced;
    }
    return false; // The operator's changes stand until applied, reverted or outlived by the session.
}

const station::RadioModel* ModemRadioEditor::model() const noexcept
{
    return mDraft.model == station::radio_model_automatic ? nullptr : station::find_radio_model(mCatalog.values(), mDraft.model);
}

station::BoundedList<station::FieldError, station::max_field_errors> ModemRadioEditor::errors() const noexcept
{
    return station::check_radio_setup(mDraft, mCatalog.values());
}

std::vector<RadioChoice> ModemRadioEditor::models() const
{
    const auto catalog = mCatalog.values();
    std::vector<RadioChoice> choices{{station::radio_model_automatic, radio_automatic_text(catalog)}};
    for (const auto& entry : catalog)
    {
        choices.push_back({entry.model, radio_model_text(catalog, entry.model) + " (" + radio_protocol_text(entry.protocol) + ")"});
    }
    const bool listed = std::ranges::any_of(choices, [this](const RadioChoice& choice) { return choice.value == mDraft.model; });
    if (!listed)
    {
        choices.push_back({mDraft.model, radio_model_text(catalog, mDraft.model)});
    }
    return choices;
}

std::vector<RadioChoice> ModemRadioEditor::bauds() const
{
    std::vector<RadioChoice> choices;
    if (const auto* entry = model())
    {
        for (const auto baud : entry->bauds.values())
        {
            choices.push_back({baud, std::to_string(baud) + " baud"});
        }
        keep_current(choices, mDraft.baud, std::to_string(mDraft.baud) + " baud");
    }
    return choices;
}

std::vector<RadioChoice> ModemRadioEditor::stop_bits() const
{
    std::vector<RadioChoice> choices;
    if (const auto* entry = model())
    {
        for (const std::uint8_t count : {std::uint8_t{1U}, std::uint8_t{2U}})
        {
            if (station::radio_stop_bits_offered(*entry, count))
            {
                choices.push_back({count, stop_bits_text(count)});
            }
        }
        keep_current(choices, mDraft.stop_bits, stop_bits_text(mDraft.stop_bits));
    }
    return choices;
}

std::vector<RadioChoice> ModemRadioEditor::ptt_methods() const
{
    std::vector<RadioChoice> choices;
    if (const auto* entry = model())
    {
        for (std::uint8_t method = 0U; method < 8U; ++method)
        {
            if (station::radio_bit_offered(entry->ptt_methods, method))
            {
                choices.push_back({method, radio_ptt_text(method)});
            }
        }
        keep_current(choices, mDraft.ptt, radio_ptt_text(mDraft.ptt));
    }
    return choices;
}

std::vector<RadioChoice> ModemRadioEditor::audio_paths() const
{
    std::vector<RadioChoice> choices;
    if (const auto* entry = model())
    {
        for (std::uint8_t path = 0U; path < 8U; ++path)
        {
            if (station::radio_bit_offered(entry->audio_paths, path))
            {
                choices.push_back({path, radio_audio_path_text(path)});
            }
        }
        keep_current(choices, mDraft.audio_path, radio_audio_path_text(mDraft.audio_path));
    }
    return choices;
}

bool ModemRadioEditor::takes_address() const noexcept
{
    const auto* entry = model();
    return entry != nullptr && station::radio_takes_civ_address(*entry);
}

bool ModemRadioEditor::offers_tuner() const noexcept
{
    const auto* entry = model();
    return entry != nullptr && entry->tuner;
}

void ModemRadioEditor::choose_model(std::uint16_t model)
{
    if (model == mDraft.model)
    {
        return;
    }
    if (model == mSaved.model)
    {
        mDraft = mSaved; // The model the modem holds comes back with the values it holds.
        return;
    }
    // Automatic carries no other value, and neither does a model the catalog
    // does not list: there is nothing to take defaults from.
    mDraft = {};
    mDraft.model = model;
    if (const auto* entry = station::find_radio_model(mCatalog.values(), model); entry != nullptr && model != station::radio_model_automatic)
    {
        mDraft.baud = entry->default_baud;
        mDraft.stop_bits = entry->default_stop_bits;
        mDraft.ptt = lowest_offered(entry->ptt_methods);
        mDraft.civ_address = station::radio_takes_civ_address(*entry) ? entry->civ_address : std::nullopt;
        mDraft.audio_path = lowest_offered(entry->audio_paths);
    }
}

void ModemRadioEditor::set_civ_address(std::uint8_t address) noexcept
{
    mDraft.civ_address = address == 0U ? std::nullopt : std::optional<std::uint8_t>{address};
}

ModemRadioPanelSnapshot make_modem_radio_panel(bool embedded, std::string target, const ModemRadioView& radio)
{
    ModemRadioPanelSnapshot panel{};
    panel.embedded = embedded;
    panel.target = std::move(target);
    panel.radio = radio;
    if (radio.have_info)
    {
        panel.saved = radio_saved_text(radio.info);
        panel.binding = radio_binding_text(radio.info);
    }
    switch (radio.availability)
    {
    case ModemRadioAvailability::not_connected:
        panel.status = "Connect to the modem on the Modem tab. Its radio is read when it answers.";
        break;
    case ModemRadioAvailability::not_offered:
        panel.status = std::string{modem_radio_not_offered_text()};
        break;
    case ModemRadioAvailability::reading:
        panel.status = "Reading the modem's radio information.";
        break;
    case ModemRadioAvailability::unreadable:
        panel.status = radio.read_fault;
        break;
    case ModemRadioAvailability::known:
        panel.status = !radio.read_fault.empty() ? radio.read_fault + " What is shown was read before." : (radio.reading ? std::string{"Reading the modem's radio information again."} : std::string{});
        break;
    }
    panel.apply_errors = radio_field_errors_text(radio.apply_errors.values());
    return panel;
}

} // namespace modem_app::terminal
