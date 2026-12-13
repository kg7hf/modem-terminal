/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "contact_picker.hpp"

#include <QString>

#include <utility>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] QString row_text(const AleContact& contact)
{
    // The actual address is always visible; a label leads when there is one.
    return contact.label.empty() ? QString::fromUtf8(contact.address) : QString::fromUtf8(contact.label) + QStringLiteral(" — ") + QString::fromUtf8(contact.address);
}

} // namespace

ContactPicker::ContactPicker(std::function<void(std::string)> selected, QWidget* parent) : QComboBox(parent), mSelected{std::move(selected)}
{
    setObjectName(QStringLiteral("operatorContactPicker"));
    addItem(QStringLiteral("Saved contacts…"));
    setCurrentIndex(0);
    // The user's own activation is the ONLY trigger: currentIndexChanged also
    // fires on programmatic refresh, which must never act for the operator.
    connect(this, &QComboBox::activated, this,
            [this](int index)
            {
                const auto address = itemData(index).toString();
                if (!address.isEmpty() && mSelected)
                {
                    mSelected(address.toStdString()); // the copied address, nothing else
                }
                setCurrentIndex(0); // a picker, not a state holder
            });
}

void ContactPicker::set_contacts(std::span<const AleContact> contacts)
{
    const QSignalBlocker refresh{this}; // never a callback from a refresh
    clear();
    addItem(QStringLiteral("Saved contacts…"));
    for (const auto& contact : contacts)
    {
        addItem(row_text(contact), QString::fromUtf8(contact.address));
    }
    setCurrentIndex(0);
    setEnabled(count() > 1);
}

} // namespace modem_app::terminal
