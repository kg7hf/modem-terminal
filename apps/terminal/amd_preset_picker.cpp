/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "amd_preset_picker.hpp"

#include <QCoreApplication>
#include <QSignalBlocker>

namespace modem_app::terminal
{
namespace
{

QString from_utf8(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

} // namespace

AmdPresetPicker::AmdPresetPicker(std::function<void(std::string)> selected, QWidget* parent) : QComboBox(parent), mSelected(std::move(selected))
{
    setObjectName(QStringLiteral("amdPresetPicker"));
    // QComboBox::activated is the user's own choice; currentIndexChanged
    // would also fire on every programmatic refresh, so it is never used.
    connect(this, &QComboBox::activated, this, &AmdPresetPicker::activated_by_user);
    set_presets({});
}

void AmdPresetPicker::set_presets(std::span<const AmdPreset> presets)
{
    const QSignalBlocker block{this};
    clear();
    addItem(QCoreApplication::translate("AmdPresetPicker", "Insert preset…"));
    for (const auto& preset : presets)
    {
        // The label is the name; the exact text rides as item data, copied
        // here so the caller's list may be rebuilt or freed at will.
        addItem(from_utf8(preset.name), from_utf8(preset.text));
    }
    setCurrentIndex(0);
    setEnabled(!presets.empty());
}

void AmdPresetPicker::activated_by_user(int index)
{
    if (index <= 0 || !mSelected)
    {
        return; // the placeholder is never a preset
    }
    const auto text = itemData(index).toString().toUtf8();
    // Return to the placeholder first, under a blocker, so the combo never
    // reads as a value and the same preset can be chosen again at once.
    {
        const QSignalBlocker block{this};
        setCurrentIndex(0);
    }
    // A deep copy crosses the callback: std::string, never a view into Qt
    // storage that the combo could invalidate.
    mSelected(std::string{text.constData(), static_cast<std::size_t>(text.size())});
}

} // namespace modem_app::terminal
