/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/station/amd_presets.hpp"

#include <QComboBox>

#include <functional>
#include <span>
#include <string>

namespace modem_app::terminal
{

// An inline preset picker for the Call-with-message composer: a combo the
// host places next to the message field, never a modal dialog. Choosing a
// preset only hands its text to the callback, which fills the composer
// draft; this widget never sends a message, starts a call or touches TX
// authority. The callback fires ONLY on the operator's own activation —
// programmatic list refreshes and the placeholder never fire it.
class AmdPresetPicker final : public QComboBox
{
public:
    explicit AmdPresetPicker(std::function<void(std::string)> selected, QWidget* parent = nullptr);

    // Replaces the offered presets; the placeholder stays current and no
    // callback fires. The texts are copied, so the caller's list may go away.
    void set_presets(std::span<const AmdPreset> presets);

private:
    void activated_by_user(int index);

    std::function<void(std::string)> mSelected;
};

} // namespace modem_app::terminal
