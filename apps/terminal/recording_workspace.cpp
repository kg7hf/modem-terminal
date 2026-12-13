/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_workspace.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <utility>

namespace modem_app::terminal
{
namespace
{

QString view_text(const char* text)
{
    return QCoreApplication::translate("RecordingWorkspace", text);
}

QString from_utf8(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QLabel* plain_label(QWidget* parent, const char* object_name)
{
    auto* label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setObjectName(QLatin1String(object_name));
    return label;
}

QString encoding_text(AudioEncoding encoding)
{
    switch (encoding)
    {
    case AudioEncoding::signed_pcm:
        return view_text("PCM");
    case AudioEncoding::unsigned_pcm:
        return view_text("unsigned PCM");
    case AudioEncoding::ieee_float:
        return view_text("float");
    }
    return view_text("unknown encoding");
}

// The exact published format, including valid-vs-container width; padding
// bits are shown, never silently relabeled as acquired precision.
QString format_text(const AudioFormat& format)
{
    auto text = view_text("%1 Hz · %2 %3-bit").arg(format.sample_rate_hz).arg(encoding_text(format.encoding)).arg(format.valid_bits);
    if (format.valid_bits != format.container_bits)
    {
        text += view_text(" in %1-bit").arg(format.container_bits);
    }
    if (format.byte_order == AudioByteOrder::big_endian)
    {
        text += view_text(" BE");
    }
    text += view_text(" · %1 ch").arg(format.channels);
    return text;
}

QString recording_state_text(AudioRecordingState state)
{
    switch (state)
    {
    case AudioRecordingState::stopped:
        return view_text("Not recording.");
    case AudioRecordingState::starting:
        return view_text("Recording starting.");
    case AudioRecordingState::recording:
        return view_text("Recording.");
    case AudioRecordingState::finalizing:
        return view_text("Finalizing recording.");
    case AudioRecordingState::complete:
        return view_text("Recording complete.");
    case AudioRecordingState::partial:
        return view_text("Recording stopped early: the file is partial.");
    case AudioRecordingState::faulted:
        return view_text("Recording faulted.");
    }
    return view_text("Unknown recording state.");
}

QString full_path_text(const std::filesystem::path& path)
{
#if defined(_WIN32)
    return QString::fromStdWString(path.wstring());
#else
    return QString::fromStdString(path.string());
#endif
}

} // namespace

RecordingWorkspace::RecordingWorkspace(RecordingPanelCommands commands, QWidget* parent) : QWidget(parent), mCommands(std::move(commands))
{
    setObjectName(QStringLiteral("recordingWorkspace"));
    auto* column = new QVBoxLayout(this);

    auto* direction_row = new QHBoxLayout;
    auto* direction_label = new QLabel(view_text("Record"), this);
    mDirection = new QComboBox(this);
    mDirection->setObjectName(QStringLiteral("recordingDirection"));
    mDirection->addItem(view_text("RX"));
    mDirection->addItem(view_text("TX"));
    mDirection->addItem(view_text("Both"));
    direction_label->setBuddy(mDirection);
    direction_row->addWidget(direction_label);
    direction_row->addWidget(mDirection);
    direction_row->addStretch();
    column->addLayout(direction_row);

    auto* hint = plain_label(this, "recordingHint");
    hint->setText(view_text("RX uses Audio input. TX saves samples accepted by modem playback. Each direction has its own WAV file."));
    column->addWidget(hint);
    const auto folder = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("Recordings"));
    const auto base_path = QDir(folder).filePath(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss")));
    mRx = make_file_view(RecordingDirection::rx, base_path);
    mTx = make_file_view(RecordingDirection::tx, base_path);
    column->addWidget(mRx.group);
    column->addWidget(mTx.group);

    mTiming = plain_label(this, "recordingTiming");
    mTiming->setTextInteractionFlags(Qt::TextSelectableByMouse);
    column->addWidget(mTiming);
    mSettingsWarning = plain_label(this, "recordingSettingsWarning");
    column->addWidget(mSettingsWarning);
    mStartReason = plain_label(this, "recordingStartReason");
    column->addWidget(mStartReason);
    mCommandFeedback = plain_label(this, "recordingCommandFeedback");
    mCommandFeedback->hide();
    column->addWidget(mCommandFeedback);

    auto* buttons = new QHBoxLayout;
    mStartButton = new QPushButton(view_text("Start recording"), this);
    mStartButton->setObjectName(QStringLiteral("recordingStart"));
    mStartButton->setAutoDefault(false);
    connect(mStartButton, &QPushButton::clicked, this, &RecordingWorkspace::start_recording);
    buttons->addWidget(mStartButton);
    mStopButton = new QPushButton(view_text("Stop recording"), this);
    mStopButton->setObjectName(QStringLiteral("recordingStop"));
    mStopButton->setAutoDefault(false);
    connect(mStopButton, &QPushButton::clicked, this,
            [this]
            {
                if (mCommands.stop && mSnapshot && mSnapshot->stop.available)
                {
                    show_command_feedback(mCommands.stop());
                }
            });
    buttons->addWidget(mStopButton);
    buttons->addStretch();
    column->addLayout(buttons);
    column->addStretch();

    connect(mDirection, &QComboBox::activated, this,
            [this](int)
            {
                if (mCommands.set_direction && mSnapshot && mSnapshot->apply_settings.available)
                {
                    const auto result = mCommands.set_direction(direction());
                    if (result.status == ModuleStatus::ok)
                    {
                        mSnapshot->direction = direction();
                        mSettingsWarning->hide();
                    }
                    else
                    {
                        mDirection->setCurrentIndex(static_cast<int>(mSnapshot->direction));
                    }
                    show_command_feedback(result);
                }
                refresh_actions();
            });
    update_file_view(mRx, view_text("No Audio input"), {}, {});
    update_file_view(mTx, view_text("Select modem output in Audio Settings"), {}, {});
    mTiming->hide();
    mSettingsWarning->hide();
    refresh_actions();
}

RecordingWorkspace::FileView RecordingWorkspace::make_file_view(RecordingDirection direction, const QString& base_path)
{
    const bool rx = direction == RecordingDirection::rx;
    FileView file;
    file.group = new QGroupBox(rx ? view_text("RX audio") : view_text("TX audio"), this);
    auto* form = new QFormLayout(file.group);
    file.source = plain_label(file.group, rx ? "recordingRxSource" : "recordingTxSource");
    form->addRow(view_text("Source"), file.source);

    auto* destination_row = new QHBoxLayout;
    file.destination = new QLineEdit(file.group);
    file.destination->setObjectName(rx ? QStringLiteral("recordingRxDestination") : QStringLiteral("recordingTxDestination"));
    file.default_path = base_path + (rx ? QStringLiteral("_RX.wav") : QStringLiteral("_TX.wav"));
    file.destination->setPlaceholderText(file.default_path);
    file.destination->setText(file.default_path);
    file.browse = new QPushButton(view_text("Browse..."), file.group);
    file.browse->setObjectName(rx ? QStringLiteral("recordingRxBrowse") : QStringLiteral("recordingTxBrowse"));
    file.browse->setAutoDefault(false);
    destination_row->addWidget(file.destination, 1);
    destination_row->addWidget(file.browse);
    form->addRow(view_text("New WAV file"), destination_row);
    connect(file.browse, &QPushButton::clicked, this, [this, direction, rx] { browse_destination(rx ? mRx : mTx, direction); });

    file.status = plain_label(file.group, rx ? "recordingRxStatus" : "recordingTxStatus");
    form->addRow(view_text("Status"), file.status);
    file.recorded_path = plain_label(file.group, rx ? "recordingRxFile" : "recordingTxFile");
    file.recorded_path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(view_text("Session file"), file.recorded_path);
    return file;
}

RecordingDirection RecordingWorkspace::direction() const noexcept
{
    return static_cast<RecordingDirection>(mDirection->currentIndex());
}

void RecordingWorkspace::apply_snapshot(const RecordingPanelSnapshot& snapshot)
{
    mSnapshot = snapshot;
    mDirection->setCurrentIndex(static_cast<int>(snapshot.direction));
    update_file_view(mRx, snapshot.rx_source_name.empty() ? view_text("No Audio input") : from_utf8(snapshot.rx_source_name), snapshot.rx_format, snapshot.rx);
    update_file_view(mTx, snapshot.tx_source_name.empty() ? view_text("Select modem output in Audio Settings") : from_utf8(snapshot.tx_source_name), snapshot.tx_format, snapshot.tx);

    const auto timing = snapshot.timing_path ? view_text("Timing file  %1").arg(full_path_text(*snapshot.timing_path)) : QString{};
    const auto detail = from_utf8(snapshot.timing_detail);
    mTiming->setText(timing.isEmpty() || detail.isEmpty() ? timing + detail : timing + QStringLiteral("\n") + detail);
    mTiming->setVisible(!mTiming->text().isEmpty());
    mSettingsWarning->setText(from_utf8(snapshot.settings_warning));
    mSettingsWarning->setVisible(!mSettingsWarning->text().isEmpty());
    refresh_actions();
}

void RecordingWorkspace::update_file_view(const FileView& view, const QString& source, const std::optional<AudioFormat>& format, const AudioRecordingSnapshot& recording)
{
    view.source->setText(format ? source + QStringLiteral(" · ") + format_text(*format) : source);
    auto status = recording_state_text(recording.state);
    if (recording.state != AudioRecordingState::stopped)
    {
        status += QStringLiteral(" · ") + view_text("%1 frames committed").arg(recording.committed_frames);
        if (recording.format && recording.format->sample_rate_hz > 0U)
        {
            const double seconds = static_cast<double>(recording.committed_frames) / static_cast<double>(recording.format->sample_rate_hz);
            status += QStringLiteral(" · ") + view_text("%1 s").arg(seconds, 0, 'f', 1);
        }
    }
    if (!recording.detail.empty())
    {
        status += QStringLiteral(" · ") + from_utf8(recording.detail);
    }
    view.status->setText(status);
    view.recorded_path->setText(recording.path ? full_path_text(*recording.path) : view_text("None."));
}

void RecordingWorkspace::refresh_actions()
{
    const auto selected = direction();
    const bool rx = records_rx(selected);
    const bool tx = records_tx(selected);
    mRx.group->setVisible(rx);
    mTx.group->setVisible(tx);
    const bool editing = mSnapshot && !mSnapshot->collection_open;
    mDirection->setEnabled(mCommands.set_direction && mSnapshot && mSnapshot->apply_settings.available);
    mRx.destination->setEnabled(editing);
    mRx.browse->setEnabled(editing);
    mTx.destination->setEnabled(editing);
    mTx.browse->setEnabled(editing);
    const auto can_start = mSnapshot && mSnapshot->start(selected).available;
    mStartButton->setEnabled(mCommands.start && can_start);
    mStopButton->setEnabled(mCommands.stop && mSnapshot && mSnapshot->stop.available);

    QString reason;
    if (!mCommands.start || !mCommands.stop)
    {
        reason = view_text("Recording commands are unavailable.");
    }
    else if (!mSnapshot)
    {
        reason = view_text("Waiting for Recording status.");
    }
    else if (!can_start && !mSnapshot->collection_open)
    {
        reason = from_utf8(mSnapshot->start(selected).reason);
    }
    mStartReason->setText(reason);
    mStartReason->setVisible(!reason.isEmpty());
}

void RecordingWorkspace::browse_destination(FileView& file, RecordingDirection direction)
{
    const auto current = file.destination->text();
    const auto path = save_file_selector_for_tests
                          ? save_file_selector_for_tests(direction)
                          : QFileDialog::getSaveFileName(this, view_text("Record to WAV file"), current.trimmed().isEmpty() ? file.default_path : current, view_text("WAV files (*.wav)"));
    if (!path.isEmpty())
    {
        file.destination->setText(path);
    }
}

void RecordingWorkspace::start_recording()
{
    const auto selected = direction();
    if (!mCommands.start || !mSnapshot || !mSnapshot->start(selected).available)
    {
        return;
    }
    const auto destination = [](const QString& text)
    {
#if defined(_WIN32)
        return std::filesystem::path{text.toStdWString()};
#else
        return std::filesystem::path{text.toStdString()};
#endif
    };
    const auto selected_path = [&destination](FileView& file)
    {
        const auto entered = file.destination->text();
        if (entered.trimmed().isEmpty())
        {
            file.destination->setText(file.default_path);
            return destination(file.default_path);
        }
        return destination(entered);
    };
    show_command_feedback(mCommands.start({.direction = selected,
                                           .rx_source = mSnapshot->rx_source,
                                           .tx_stream = mSnapshot->tx_stream,
                                           .rx_path = records_rx(selected) ? selected_path(mRx) : std::filesystem::path{},
                                           .tx_path = records_tx(selected) ? selected_path(mTx) : std::filesystem::path{}}));
}

void RecordingWorkspace::show_command_feedback(const AudioActionResult& result)
{
    mCommandFeedback->setText(result.status == ModuleStatus::ok ? QString{} : from_utf8(result.detail));
    mCommandFeedback->setVisible(!mCommandFeedback->text().isEmpty());
}

} // namespace modem_app::terminal
