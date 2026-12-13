/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once
namespace modem_app::terminal
{
inline constexpr auto settings_editor_style = R"(
    QDialog#terminalSettingsDialog { background: #f3f6f8; color: #142b40; }
    QLabel { color: #142b40; }
    QLabel#stationSettingsHeading { font-size: 13pt; font-weight: 600; }
    QLabel#stationSettingsApplyReason { color: #496177; }
    QTreeWidget { background: #ffffff; color: #142b40; border: 1px solid #d4dee7; border-radius: 5px; }
    QTreeWidget::item { padding: 8px; }
    QTreeWidget::item:selected { background: #e0f1ee; color: #005952; }
    QListWidget#contactDirectoryList, QListWidget#amdPresetsList {
        background: #ffffff;
        color: #142b40;
        border: 1px solid #d4dee7;
        border-radius: 5px;
        selection-background-color: #e0f1ee;
        selection-color: #005952;
    }
    QListWidget#contactDirectoryList::item, QListWidget#amdPresetsList::item { padding: 4px 6px; }
    QStackedWidget#stationSettingsPages { background: transparent; }
    QScrollArea#stationSettingsScroll { background: #f3f6f8; border: none; }
    QScrollArea#stationSettingsScroll > QWidget > QWidget#stationSettingsPage { background: #f3f6f8; }
    QGroupBox { background: #ffffff; border: 1px solid #d4dee7; border-radius: 6px; margin-top: 12px; padding: 12px; }
    QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 4px; color: #142b40; }
    QLineEdit { background: #ffffff; color: #142b40; border: 1px solid #d4dee7; border-radius: 4px; padding: 6px; }
    QLineEdit:focus { border: 1px solid #00766e; }
    QLineEdit#contactAddress { min-width: 170px; }
    QPushButton { background: #ffffff; color: #142b40; border: 1px solid #b8c9d6; border-radius: 4px; padding: 6px 14px; }
    QPushButton#stationSettingsApply { background: #00766e; color: #ffffff; border-color: #00766e; }
    QPushButton:focus { border: 2px solid #005952; }
    QPushButton:disabled { background: #e9eef2; color: #687c8c; border-color: #d4dee7; }
    QWidget#radioSettingsPage { background: #f3f6f8; color: #142b40; }
    QComboBox, QSpinBox {
        background: #ffffff; color: #142b40;
        border: 1px solid #d4dee7; border-radius: 4px; padding: 4px 6px;
    }
    QComboBox QAbstractItemView {
        background: #ffffff; color: #142b40;
        selection-background-color: #e0f1ee; selection-color: #005952;
    }
    QComboBox:disabled, QSpinBox:disabled { background: #e9eef2; color: #687c8c; border-color: #d4dee7; }
    QCheckBox { color: #142b40; }
    QCheckBox:disabled { color: #8ba0b2; }
)";
}
