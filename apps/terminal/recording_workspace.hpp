/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "recording_panel_contract.hpp"

#include <QString>
#include <QWidget>

#include <functional>
#include <optional>

class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace modem_app::terminal
{

class RecordingWorkspace final : public QWidget
{
public:
    explicit RecordingWorkspace(RecordingPanelCommands commands, QWidget* parent = nullptr);
    void apply_snapshot(const RecordingPanelSnapshot& snapshot);

    // Test seam for the native save dialog.
    std::function<QString(RecordingDirection)> save_file_selector_for_tests{};

private:
    struct FileView
    {
        QGroupBox* group{};
        QLabel* source{};
        QLineEdit* destination{};
        QPushButton* browse{};
        QLabel* status{};
        QLabel* recorded_path{};
        QString default_path{};
    };

    [[nodiscard]] RecordingDirection direction() const noexcept;
    [[nodiscard]] FileView make_file_view(RecordingDirection direction, const QString& base_path);
    void update_file_view(const FileView& view, const QString& source, const std::optional<AudioFormat>& format, const AudioRecordingSnapshot& recording);
    void browse_destination(FileView& file, RecordingDirection direction);
    void start_recording();
    void refresh_actions();
    void show_command_feedback(const AudioActionResult& result);

    RecordingPanelCommands mCommands;
    std::optional<RecordingPanelSnapshot> mSnapshot{};
    QComboBox* mDirection{};
    FileView mRx{};
    FileView mTx{};
    QLabel* mTiming{};
    QLabel* mSettingsWarning{};
    QLabel* mStartReason{};
    QPushButton* mStartButton{};
    QPushButton* mStopButton{};
    QLabel* mCommandFeedback{};
};

} // namespace modem_app::terminal
