/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_workspace.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>

#include <cstdio>
#include <vector>

namespace
{

using namespace modem_app::terminal;

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

int check_workspace()
{
    std::vector<RecordingStartRequest> starts;
    std::vector<RecordingDirection> choices;
    unsigned stops{};
    const auto folder = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("Recordings"));
    const bool folder_existed = QFileInfo::exists(folder);
    RecordingWorkspace view{{.start =
                                 [&](const RecordingStartRequest& request)
                             {
                                 starts.push_back(request);
                                 return AudioActionResult{ModuleStatus::ok, "Start queued."};
                             },
                             .stop =
                                 [&]
                             {
                                 ++stops;
                                 return AudioActionResult{ModuleStatus::ok, {}};
                             },
                             .set_direction =
                                 [&](RecordingDirection direction)
                             {
                                 choices.push_back(direction);
                                 return AudioActionResult{ModuleStatus::ok, {}};
                             }}};
    view.resize(860, 480);
    view.show();
    auto* direction = view.findChild<QComboBox*>(QStringLiteral("recordingDirection"));
    auto* rx = view.findChild<QLineEdit*>(QStringLiteral("recordingRxDestination"));
    auto* tx = view.findChild<QLineEdit*>(QStringLiteral("recordingTxDestination"));
    auto* browse = view.findChild<QPushButton*>(QStringLiteral("recordingTxBrowse"));
    auto* start = view.findChild<QPushButton*>(QStringLiteral("recordingStart"));
    auto* stop = view.findChild<QPushButton*>(QStringLiteral("recordingStop"));
    auto* reason = view.findChild<QLabel*>(QStringLiteral("recordingStartReason"));
    auto* rx_status = view.findChild<QLabel*>(QStringLiteral("recordingRxStatus"));
    auto* tx_status = view.findChild<QLabel*>(QStringLiteral("recordingTxStatus"));
    auto* tx_file = view.findChild<QLabel*>(QStringLiteral("recordingTxFile"));
    if (!direction || !rx || !tx || !browse || !start || !stop || !reason || !rx_status || !tx_status || !tx_file)
    {
        return fail("Recording direction controls are missing");
    }

    const auto initial_rx = rx->text();
    const auto initial_tx = tx->text();
    const QRegularExpression timestamp{QStringLiteral(R"(^\d{4}-\d{2}-\d{2}_\d{2}-\d{2}-\d{2}_RX\.wav$)")};
    if (QFileInfo(initial_rx).absolutePath() != folder || !timestamp.match(QFileInfo(initial_rx).fileName()).hasMatch() || initial_tx != initial_rx.chopped(7) + QStringLiteral("_TX.wav") ||
        QFileInfo::exists(folder) != folder_existed)
    {
        return fail("Recording defaults did not share one timestamp and an untouched app-local directory");
    }

    RecordingPanelSnapshot snapshot;
    snapshot.direction = RecordingDirection::rx;
    snapshot.apply_settings = {true, {}};
    snapshot.rx_source = {{10U, 1U}, 12U, 2U};
    snapshot.rx_source_name = "Capture: USB Audio CODEC";
    snapshot.tx_stream = 14U;
    snapshot.tx_source_name = "USB modem output";
    snapshot.rx_format = AudioFormat{.sample_rate_hz = 8000U, .container_bits = 16U, .valid_bits = 16U, .channels = 1U};
    snapshot.tx_format = AudioFormat{.sample_rate_hz = 48000U, .container_bits = 16U, .valid_bits = 16U, .channels = 1U};
    snapshot.start_actions = {{{true, {}}, {true, {}}, {true, {}}}};
    view.apply_snapshot(snapshot);
    if (!direction->isEnabled() || !rx->isVisibleTo(&view) || tx->isVisibleTo(&view) || !start->isEnabled() || !choices.empty() || !starts.empty())
    {
        return fail("restoring RX did not display the dormant RX choice");
    }
    rx->clear();
    start->click();
    if (starts.size() != 1U || starts.back().direction != RecordingDirection::rx || rx->text() != initial_rx || QString::fromStdU16String(starts.back().rx_path.generic_u16string()) != initial_rx ||
        !starts.back().tx_path.empty())
    {
        return fail("Clearing RX did not use the same visible default on Start");
    }
    starts.clear();

    rx->setText(QStringLiteral("D:/captures/RX path.wav"));
    direction->setCurrentIndex(static_cast<int>(RecordingDirection::both));
    Q_EMIT direction->activated(direction->currentIndex());
    if (choices != std::vector{RecordingDirection::both} || !tx->isVisibleTo(&view) || !start->isEnabled() || tx->text() != initial_tx || !starts.empty())
    {
        return fail("Choosing Both lost the prefilled TX path or started recording.");
    }
    view.save_file_selector_for_tests = [](RecordingDirection selected) { return selected == RecordingDirection::tx ? QStringLiteral("D:/captures/TX path.wav") : QString{}; };
    browse->click();
    if (!start->isEnabled() || !starts.empty())
    {
        return fail("selecting a WAV destination did not leave Start under operator control");
    }
    start->click();
    if (starts.size() != 1U || starts.back().direction != RecordingDirection::both || starts.back().rx_source != snapshot.rx_source || starts.back().tx_stream != snapshot.tx_stream ||
        starts.back().rx_path != std::filesystem::path{"D:/captures/RX path.wav"} || starts.back().tx_path != std::filesystem::path{"D:/captures/TX path.wav"})
    {
        return fail("the Both request lost a path, direction or source scope");
    }

    snapshot.direction = RecordingDirection::both;
    snapshot.collection_open = true;
    snapshot.apply_settings = {false, "Finish Recording first."};
    snapshot.start_actions = {{{false, "Already recording."}, {false, "Already recording."}, {false, "Already recording."}}};
    snapshot.stop = {true, {}};
    snapshot.rx = {.state = AudioRecordingState::recording, .committed_frames = 8000U, .format = snapshot.rx_format};
    snapshot.tx = {.state = AudioRecordingState::recording, .path = std::filesystem::path{"D:/captures/actual TX.wav"}, .committed_frames = 48000U, .format = snapshot.tx_format};
    snapshot.tx_format->sample_rate_hz = 96000U; // now configured elsewhere; TX duration belongs to the actual file
    view.apply_snapshot(snapshot);
    if (direction->isEnabled() || rx->isEnabled() || tx->isEnabled() || start->isEnabled() || !stop->isEnabled() || !rx_status->text().contains(QStringLiteral("1.0 s")) ||
        !tx_status->text().contains(QStringLiteral("1.0 s")) || tx_file->text() != QStringLiteral("D:/captures/actual TX.wav") || tx->text() != QStringLiteral("D:/captures/TX path.wav"))
    {
        return fail("the live snapshot changed a draft, allowed a new Start or used the wrong WAV clock");
    }
    stop->click();
    if (stops != 1U)
    {
        return fail("Stop did not dispatch exactly once");
    }
    snapshot.collection_open = false;
    snapshot.apply_settings = {true, {}};
    snapshot.stop = {};
    snapshot.tx.state = AudioRecordingState::partial;
    snapshot.tx.detail = "Recorded prefix";
    snapshot.start_actions[static_cast<std::size_t>(RecordingDirection::both)] = {false, "TX needs modem playback."};
    view.apply_snapshot(snapshot);
    start->click();
    const auto* tx_source = view.findChild<QLabel*>(QStringLiteral("recordingTxSource"));
    if (starts.size() != 1U || stop->isEnabled() || !reason->text().contains(QStringLiteral("TX needs modem playback.")) || !tx_status->text().contains(QStringLiteral("Recorded prefix")) ||
        !tx_source || !tx_source->text().contains(QStringLiteral("USB modem output")) || choices.size() != 1U)
    {
        return fail("direction eligibility, source name or partial file result is not bound to the copied snapshot");
    }

    RecordingWorkspace unbound{RecordingPanelCommands{}};
    unbound.apply_snapshot(snapshot);
    if (unbound.findChild<QPushButton*>(QStringLiteral("recordingStart"))->isEnabled() || unbound.findChild<QPushButton*>(QStringLiteral("recordingStop"))->isEnabled())
    {
        return fail("an unbound workspace offered commands");
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    return check_workspace();
}
