/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "radio_panel_contract.hpp"

#include <QWidget>

#include <array>

class QLabel;
class QLineEdit;
class QToolButton;

namespace modem_app::terminal
{

// The Radio module tab: a thin view of a copied RadioPanelSnapshot. It shows
// the radio type and connection state, the requested frequency beside the one
// the radio confirmed by read-back, and the connect, tune and stop actions the
// controller currently allows. It owns no radio, port or worker: every button
// goes through RadioPanelCommands. There are no transmit, PTT, scan or mode
// controls, because the radio module offers none. Children are Qt parent owned.
class RadioWorkspace final : public QWidget
{
public:
    explicit RadioWorkspace(RadioPanelCommands commands, QWidget* parent = nullptr);

    void set_snapshot(const RadioPanelSnapshot& snapshot);

private:
    void submit(RadioPanelAction action);
    void show_request_result(ModuleStatus status);

    RadioPanelCommands mCommands;
    RadioPanelSnapshot mSnapshot{};

    QLabel* mSimulatedBanner{};
    QLabel* mTypeValue{};
    QLabel* mStateValue{};
    QLabel* mEndpointValue{};
    QLabel* mStatusLine{};
    QLabel* mFaultBanner{};
    QLabel* mRequestedValue{};
    QLabel* mConfirmedValue{};
    QLabel* mModeValue{};
    QLineEdit* mFrequencyEntry{};
    QLabel* mActionReason{};
    std::array<QToolButton*, radio_panel_action_count> mButtons{};
};

} // namespace modem_app::terminal
