/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// What the Radio tab shows and asks for when the ALE station runs on an
// embedded modem: the modem's radio records in words, and the operator's draft
// of a setup to send.
//
// 50K view: with the station on a modem, the radio is the modem's. The Radio
// tab then shows the board it speaks to, the radios that board's firmware can
// drive, the setup the board has saved, and, apart from that, what the board
// actually did with it (waiting for a radio, bound to one, or refused one).
// The operator picks among what the board offers and applies it to the board.
// Nothing here names a radio the board did not list, and nothing here touches
// the radio or the audio devices of this PC.
//
// Detailed view: plain values and text, no Qt and no I/O. The words are built
// from the records of station::RadioInfo. A model, protocol, PTT method or
// audio path this version has no name for is shown by its number, so a later
// firmware's catalog is usable as it is. The editor holds the draft: it starts
// as the modem's saved setup (or automatic when nothing is saved) and never as
// a radio guessed from an adapter or carried over from the PC's own setup. It
// follows the modem's saved setup until the operator changes something, keeps
// the operator's changes across fresh reads of the same session, and is
// replaced by the modem's records when the session changes. Choosing a model
// loads that model's defaults from the catalog; the allowed values of every
// field are the catalog entry's.
//
// 5th-grade view: the box on the cable hands over a menu of radios. This is
// the order pad: it starts with what the box already has, lets a person pick
// only from the menu, and reads the order back in plain words.

#include "modem_radio_session.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// --- The records in words ----------------------------------------------------

[[nodiscard]] std::string radio_protocol_text(std::uint8_t protocol);
[[nodiscard]] std::string radio_ptt_text(std::uint8_t method);
[[nodiscard]] std::string radio_audio_path_text(std::uint8_t path);
// A catalog entry's name, "Automatic" for model 0, or the number of a model
// the catalog does not list.
[[nodiscard]] std::string radio_model_text(std::span<const station::RadioModel> catalog, std::uint16_t model);
// The automatic choice with the radios it can find: those the catalog marks
// as recognised by USB identity.
[[nodiscard]] std::string radio_automatic_text(std::span<const station::RadioModel> catalog);
// One line for a setup: the model and every choice made for it.
[[nodiscard]] std::string radio_setup_text(std::span<const station::RadioModel> catalog, const station::RadioSetup& setup);
// What the modem has saved, or that it has saved nothing and runs automatic.
[[nodiscard]] std::string radio_saved_text(const station::RadioInfo& info);
// What the modem did: none, waiting, bound or refused, with the device and
// the modem's reason. Never derived from the saved setup.
[[nodiscard]] std::string radio_binding_text(const station::RadioInfo& info);
// The fields of a refused setup, by name.
[[nodiscard]] std::string radio_field_errors_text(std::span<const station::FieldError> errors);

// One value the operator may choose for a field, with its words.
struct RadioChoice
{
    std::uint32_t value{};
    std::string text{};
    friend bool operator==(const RadioChoice&, const RadioChoice&) = default;
};

// --- The operator's draft ----------------------------------------------------

class ModemRadioEditor final
{
public:
    // Takes what the session shows now. True when the draft was replaced by
    // the modem's records: a new session, or a fresh read with nothing of the
    // operator's unsent.
    bool take(const ModemRadioView& view);

    [[nodiscard]] bool loaded() const noexcept { return mLoaded; }
    [[nodiscard]] const station::RadioSetup& draft() const noexcept { return mDraft; }
    [[nodiscard]] std::uint64_t edit_scope() const noexcept { return mScope; }
    // The operator changed something the modem does not hold.
    [[nodiscard]] bool edited() const noexcept { return mLoaded && mDraft != mSaved; }
    // The catalog entry of the draft's model; null for automatic and for a
    // model the catalog does not list.
    [[nodiscard]] const station::RadioModel* model() const noexcept;
    // Why the draft would be refused, by the modem's own rules; empty when it fits.
    [[nodiscard]] station::BoundedList<station::FieldError, station::max_field_errors> errors() const noexcept;

    // What may be chosen, from the catalog. The models are automatic, every
    // catalog entry, and the draft's own model when the catalog lacks it.
    [[nodiscard]] std::vector<RadioChoice> models() const;
    [[nodiscard]] std::vector<RadioChoice> bauds() const;
    [[nodiscard]] std::vector<RadioChoice> stop_bits() const;
    [[nodiscard]] std::vector<RadioChoice> ptt_methods() const;
    [[nodiscard]] std::vector<RadioChoice> audio_paths() const;
    [[nodiscard]] bool takes_address() const noexcept;
    [[nodiscard]] bool offers_tuner() const noexcept;

    // The operator's edits. Choosing a model loads its defaults, or the saved
    // values when it is the model the modem holds.
    void choose_model(std::uint16_t model);
    void set_baud(std::uint32_t baud) noexcept { mDraft.baud = baud; }
    void set_stop_bits(std::uint8_t stop_bits) noexcept { mDraft.stop_bits = stop_bits; }
    void set_ptt(std::uint8_t method) noexcept { mDraft.ptt = method; }
    void set_civ_address(std::uint8_t address) noexcept;
    void set_use_tuner(bool use) noexcept { mDraft.use_tuner = use; }
    void set_audio_path(std::uint8_t path) noexcept { mDraft.audio_path = path; }
    // Back to what the modem holds.
    void revert() noexcept { mDraft = mSaved; }

private:
    bool mLoaded{};
    std::uint64_t mScope{};
    station::BoundedList<station::RadioModel, station::max_radio_models> mCatalog{};
    station::RadioSetup mSaved{}; // What the modem holds; automatic when it holds nothing.
    station::RadioSetup mDraft{};
};

// --- What the controller publishes for the tab --------------------------------

struct ModemRadioPanelSnapshot
{
    std::uint64_t revision{};
    bool embedded{};            // This run's station is on the modem: the tab shows the modem's radio.
    std::string target{};       // The board the page speaks to: port, firmware, device.
    ModemRadioView radio{};     // The records and the state of reads and of the last setup.
    std::string saved{};        // radio_saved_text, or empty without records.
    std::string binding{};      // radio_binding_text, or empty without records.
    std::string status{};       // One line on where the page stands: reading, not offered, a read fault.
    std::string apply_errors{}; // The fields of a refused setup, by name.
};

[[nodiscard]] ModemRadioPanelSnapshot make_modem_radio_panel(bool embedded, std::string target, const ModemRadioView& radio);

} // namespace modem_app::terminal
