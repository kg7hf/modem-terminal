/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/station/contact_directory.hpp"

#include <QComboBox>

#include <functional>
#include <span>
#include <string>

namespace modem_app::terminal
{

// Inline saved-contact selector: an ordinary combo box whose rows show the
// label beside the actual address (the address is always visible). Picking a
// row hands the COPIED address string to the host's callback and nothing
// else happens here - no call, no tune, no directory change. The callback
// fires only on the user's own activation; set_contacts, placeholder resets
// and any other programmatic refresh never fire it.
class ContactPicker final : public QComboBox
{
public:
    explicit ContactPicker(std::function<void(std::string)> selected, QWidget* parent = nullptr);

    // Replace the rows from a copied snapshot of the saved directory; the
    // placeholder row stays on top and the current selection resets to it.
    void set_contacts(std::span<const AleContact> contacts);

private:
    std::function<void(std::string)> mSelected;
};

} // namespace modem_app::terminal
