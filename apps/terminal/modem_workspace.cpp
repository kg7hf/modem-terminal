/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem_workspace.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QVBoxLayout>

namespace modem_app::terminal
{

namespace
{

QString text_of(const std::string& value)
{
    return QString::fromStdString(value);
}

QLabel* wrapped_label(QWidget* parent)
{
    auto* label = new QLabel(parent);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    return label;
}

} // namespace

ModemWorkspace::ModemWorkspace(ModemPanelCommands commands, QWidget* parent) : QWidget{parent}, mCommands{std::move(commands)}
{
    setObjectName(QStringLiteral("modemWorkspace"));
    auto* column = new QVBoxLayout(this);

    auto* where = new QGroupBox(QStringLiteral("Where the ALE station runs"), this);
    auto* where_column = new QVBoxLayout(where);
    mBackend = new QComboBox(where);
    mBackend->setObjectName(QStringLiteral("modemBackend"));
    mBackend->setAccessibleName(QStringLiteral("Where the ALE station runs"));
    mBackend->addItem(QStringLiteral("This PC (uses the Audio and Radio tabs)"), static_cast<int>(ModemBackend::local));
    mBackend->addItem(QStringLiteral("Embedded modem on a COM port"), static_cast<int>(ModemBackend::embedded));
    where_column->addWidget(mBackend);
    mBackendNote = wrapped_label(where);
    where_column->addWidget(mBackendNote);
    mSettingsWarning = wrapped_label(where);
    mSettingsWarning->setObjectName(QStringLiteral("modemSettingsWarning"));
    where_column->addWidget(mSettingsWarning);
    mSwitch = new QPushButton(QStringLiteral("Switch now"), where);
    mSwitch->setObjectName(QStringLiteral("modemSwitch"));
    mSwitch->setVisible(false);
    where_column->addWidget(mSwitch, 0, Qt::AlignLeft);
    column->addWidget(where);

    auto* link = new QGroupBox(QStringLiteral("Embedded modem"), this);
    auto* link_column = new QVBoxLayout(link);
    auto* port_row = new QHBoxLayout;
    port_row->addWidget(new QLabel(QStringLiteral("COM port"), link));
    mPort = new QComboBox(link);
    mPort->setObjectName(QStringLiteral("modemPort"));
    mPort->setAccessibleName(QStringLiteral("COM port of the embedded modem"));
    mPort->setEditable(true);
    mPort->setMinimumContentsLength(10);
    port_row->addWidget(mPort, 1);
    mRefreshPorts = new QPushButton(QStringLiteral("Refresh ports"), link);
    mRefreshPorts->setObjectName(QStringLiteral("modemRefreshPorts"));
    port_row->addWidget(mRefreshPorts);
    link_column->addLayout(port_row);
    auto* button_row = new QHBoxLayout;
    mConnect = new QPushButton(QStringLiteral("Connect"), link);
    mConnect->setObjectName(QStringLiteral("modemConnect"));
    mDisconnect = new QPushButton(QStringLiteral("Disconnect"), link);
    mDisconnect->setObjectName(QStringLiteral("modemDisconnect"));
    mReceive = new QPushButton(QStringLiteral("Enable ALE receive"), link);
    mReceive->setObjectName(QStringLiteral("modemReceive"));
    button_row->addWidget(mConnect);
    button_row->addWidget(mDisconnect);
    button_row->addSpacing(16);
    button_row->addWidget(mReceive);
    mResume = new QPushButton(QStringLiteral("Resume after connection loss"), link);
    mResume->setObjectName(QStringLiteral("modemResume"));
    button_row->addWidget(mResume);
    button_row->addStretch(1);
    link_column->addLayout(button_row);
    mReason = wrapped_label(link);
    link_column->addWidget(mReason);
    mSummary = wrapped_label(link);
    mSummary->setObjectName(QStringLiteral("modemSummary"));
    link_column->addWidget(mSummary);
    mFeedback = wrapped_label(link);
    mFeedback->setObjectName(QStringLiteral("modemFeedback"));
    link_column->addWidget(mFeedback);
    column->addWidget(link);

    // The settings comparison: shown once a modem is connected, with the two choices when
    // the settings differ. Neither side is changed until a choice is made.
    mSettingsGroup = new QGroupBox(QStringLiteral("Settings on the modem and in modem-terminal"), this);
    mSettingsGroup->setObjectName(QStringLiteral("modemSettings"));
    auto* settings_column = new QVBoxLayout(mSettingsGroup);
    mSettingsMessage = wrapped_label(mSettingsGroup);
    mSettingsMessage->setObjectName(QStringLiteral("modemSettingsMessage"));
    mSettingsPc = wrapped_label(mSettingsGroup);
    mSettingsModem = wrapped_label(mSettingsGroup);
    settings_column->addWidget(mSettingsMessage);
    settings_column->addWidget(mSettingsPc);
    settings_column->addWidget(mSettingsModem);
    // Only when neither side has a controller-loss policy: the modem will not start receive or a
    // scan without one, so one is chosen before the PC profile is sent.
    auto* policy_row = new QHBoxLayout;
    mLossPolicyLabel = new QLabel(QStringLiteral("Controller-loss policy"), mSettingsGroup);
    mLossPolicy = new QComboBox(mSettingsGroup);
    mLossPolicy->setObjectName(QStringLiteral("modemLossPolicy"));
    mLossPolicy->setAccessibleName(QStringLiteral("Controller-loss policy to send"));
    mLossPolicy->addItem(QStringLiteral("Choose..."), 0);
    mLossPolicy->addItem(QStringLiteral("Continue operation"), 1);
    mLossPolicy->addItem(QStringLiteral("Receive and scan only"), 2);
    mLossPolicy->addItem(QStringLiteral("Stop ALE"), 3);
    policy_row->addWidget(mLossPolicyLabel);
    policy_row->addWidget(mLossPolicy);
    policy_row->addStretch(1);
    settings_column->addLayout(policy_row);
    auto* choice_row = new QHBoxLayout;
    mUsePc = new QPushButton(QStringLiteral("Use modem-terminal's settings"), mSettingsGroup);
    mUsePc->setObjectName(QStringLiteral("modemUsePcSettings"));
    mKeepModem = new QPushButton(QStringLiteral("Keep the modem's settings"), mSettingsGroup);
    mKeepModem->setObjectName(QStringLiteral("modemKeepSettings"));
    choice_row->addWidget(mUsePc);
    choice_row->addWidget(mKeepModem);
    choice_row->addStretch(1);
    settings_column->addLayout(choice_row);
    mSettingsGroup->setVisible(false);
    column->addWidget(mSettingsGroup);

    mDetails = new QPlainTextEdit(this);
    mDetails->setObjectName(QStringLiteral("modemDetails"));
    mDetails->setAccessibleName(QStringLiteral("What the modem reported"));
    mDetails->setReadOnly(true);
    mDetails->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    column->addWidget(mDetails, 1);

    connect(mBackend, &QComboBox::activated, this, [this] { choose_backend(); });
    connect(mRefreshPorts, &QPushButton::clicked, this, [this] { fill_ports(); });
    connect(mConnect, &QPushButton::clicked, this, [this] { press_connect(); });
    connect(mDisconnect, &QPushButton::clicked, this,
            [this]
            {
                if (mCommands.disconnect)
                {
                    const auto result = mCommands.disconnect();
                    say(result.status == ModuleStatus::ok ? QString{} : text_of(result.detail));
                }
            });
    connect(mReceive, &QPushButton::clicked, this, [this] { press_receive(); });
    connect(mResume, &QPushButton::clicked, this,
            [this]
            {
                if (mCommands.resume)
                {
                    const auto result = mCommands.resume();
                    say(result.status == ModuleStatus::ok ? QString{} : text_of(result.detail));
                }
            });
    connect(mSwitch, &QPushButton::clicked, this, [this] { switch_now(); });
    connect(mUsePc, &QPushButton::clicked, this, [this] { press_settings_choice(true); });
    connect(mKeepModem, &QPushButton::clicked, this, [this] { press_settings_choice(false); });
    connect(mPort, &QComboBox::editTextChanged, this, [this] { mPortChosen = true; });
    render();
}

void ModemWorkspace::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    fill_ports();
}

void ModemWorkspace::fill_ports()
{
    // Enumeration changes are not user edits. In particular, they must not
    // prevent the first controller snapshot from restoring the saved port.
    const QSignalBlocker block{mPort};
    const auto keep = mPort->currentText();
    mPort->clear();
    if (mCommands.list_ports)
    {
        for (const auto& port : mCommands.list_ports())
        {
            mPort->addItem(text_of(port));
        }
    }
    const auto saved = text_of(mSnapshot.saved.port);
    const auto want = mPortChosen ? keep : saved;
    const auto at = mPort->findText(want);
    if (at >= 0)
    {
        mPort->setCurrentIndex(at);
    }
    else
    {
        mPort->setEditText(want);
    }
}

void ModemWorkspace::say(const QString& text)
{
    mFeedback->setText(text);
}

void ModemWorkspace::set_snapshot(const ModemPanelSnapshot& snapshot)
{
    if (mHaveSnapshot && snapshot.revision == mSnapshot.revision && snapshot.saved == mSnapshot.saved && snapshot.settings_error == mSnapshot.settings_error)
    {
        return;
    }
    mSnapshot = snapshot;
    mHaveSnapshot = true;
    if (!mPortChosen && mPort->currentText() != text_of(snapshot.saved.port))
    {
        const QSignalBlocker block{mPort};
        mPort->setEditText(text_of(snapshot.saved.port));
    }
    render();
}

void ModemWorkspace::choose_backend()
{
    ModemBackendSettings next = mSnapshot.saved;
    next.backend = static_cast<ModemBackend>(mBackend->currentData().toInt());
    if (!mCommands.remember)
    {
        return;
    }
    const auto error = mCommands.remember(next);
    if (!error.empty())
    {
        say(text_of(error));
        render(); // Restore the last successfully saved choice.
        return;
    }
    say(QString{});
    // The controller publishes the saved choice with the next snapshot; show it now.
    mSnapshot.saved = next;
    render();
    if (next.backend != mSnapshot.running)
    {
        switch_now();
    }
}

void ModemWorkspace::press_settings_choice(bool use_pc)
{
    StationCommandResult result{ModuleStatus::unsupported, {}};
    if (use_pc)
    {
        if (!mCommands.use_pc_settings)
        {
            return;
        }
        // The policy box is read only when the modem and the PC both lack a policy.
        result = mCommands.use_pc_settings(mSnapshot.sync.needs_loss_policy ? static_cast<std::uint8_t>(mLossPolicy->currentData().toInt()) : std::uint8_t{0U});
    }
    else
    {
        if (!mCommands.keep_modem_settings)
        {
            return;
        }
        result = mCommands.keep_modem_settings();
    }
    say(result.status == ModuleStatus::ok ? QString{} : text_of(result.detail));
}

// The question, once per difference found: closing it without choosing changes nothing on
// either side, and the Settings box on this tab keeps the same two choices.
void ModemWorkspace::offer_settings_choice()
{
    auto* box = new QMessageBox(this);
    box->setObjectName(QStringLiteral("modemSettingsPopup"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setIcon(QMessageBox::Question);
    box->setWindowTitle(QStringLiteral("Modem settings differ"));
    box->setText(QStringLiteral("The embedded modem's settings differ from modem-terminal's. Which do you want to use?"));
    box->setInformativeText(QStringLiteral("modem-terminal: %1\nThe modem: %2").arg(text_of(mSnapshot.sync.pc_summary), text_of(mSnapshot.sync.modem_summary)));
    auto* use_pc = box->addButton(QStringLiteral("Use modem-terminal's settings"), QMessageBox::AcceptRole);
    auto* keep = box->addButton(QStringLiteral("Keep the modem's settings"), QMessageBox::AcceptRole);
    box->addButton(QStringLiteral("Decide later"), QMessageBox::RejectRole);
    box->setDefaultButton(use_pc);
    connect(box, &QMessageBox::buttonClicked, this,
            [this, use_pc, keep](QAbstractButton* clicked)
            {
                if (clicked == use_pc)
                {
                    press_settings_choice(true);
                }
                else if (clicked == keep)
                {
                    press_settings_choice(false);
                }
            });
    box->open();
}

void ModemWorkspace::switch_now()
{
    if (!mCommands.switch_now)
    {
        return;
    }
    const auto result = mCommands.switch_now();
    say(result.status == ModuleStatus::ok ? QString{} : text_of(result.detail) + QStringLiteral(" Then press Switch now."));
}

void ModemWorkspace::press_connect()
{
    if (!mCommands.connect)
    {
        return;
    }
    const auto port = mPort->currentText().trimmed().toStdString();
    const auto result = mCommands.connect(port);
    if (result.status != ModuleStatus::ok)
    {
        say(text_of(result.detail));
        return;
    }
    say(QStringLiteral("Connecting..."));
    if (mCommands.remember)
    {
        // Keep the port for next time; where the station runs is left as saved.
        auto settings = mSnapshot.saved;
        settings.port = port;
        const auto error = mCommands.remember(settings);
        if (!error.empty())
        {
            say(QStringLiteral("Connecting, but the port was not saved: ") + text_of(error));
        }
    }
}

void ModemWorkspace::press_receive()
{
    if (!mCommands.set_receive)
    {
        return;
    }
    const auto result = mCommands.set_receive(!mSnapshot.receiving);
    say(result.status == ModuleStatus::ok ? QString{} : text_of(result.detail));
}

void ModemWorkspace::render()
{
    mSettingsWarning->setText(text_of(mSnapshot.settings_error));
    mSettingsWarning->setVisible(!mSnapshot.settings_error.empty());
    const bool embedded = mSnapshot.running == ModemBackend::embedded;
    const bool offered = mSnapshot.embedded_offered;
    // The two choices, as saved. A package with no modem provider offers only this PC.
    const int want = static_cast<int>(mSnapshot.saved.backend);
    const int at = mBackend->findData(want);
    mBackend->blockSignals(true);
    mBackend->setCurrentIndex(at >= 0 ? at : 0);
    mBackend->blockSignals(false);
    mBackend->setEnabled(true);
    if (!offered && mSnapshot.saved.backend == ModemBackend::local)
    {
        mBackendNote->setText(QStringLiteral("This package does not include the embedded modem provider."));
    }
    else if (mSnapshot.saved.backend != mSnapshot.running)
    {
        mBackendNote->setText(QStringLiteral("Saved. The station is still %1 until it can be switched.").arg(embedded ? QStringLiteral("on the embedded modem") : QStringLiteral("on this PC")));
    }
    else
    {
        mBackendNote->setText(embedded ? QStringLiteral("This run uses the embedded modem. The Audio and Radio tabs are not used for the station.")
                                       : QStringLiteral("This run uses the station on this PC."));
    }

    // A different choice is saved but not yet in use: one press switches when the station is idle.
    mSwitch->setVisible(offered && mSnapshot.saved.backend != mSnapshot.running && static_cast<bool>(mCommands.switch_now));
    mPort->setEnabled(embedded);
    mRefreshPorts->setEnabled(embedded);
    mConnect->setEnabled(embedded && mSnapshot.connect.available);
    mDisconnect->setEnabled(embedded && mSnapshot.disconnect.available);
    mReceive->setEnabled(embedded && mSnapshot.set_receive.available);
    mResume->setEnabled(embedded && mSnapshot.resume.available);
    mReceive->setText(mSnapshot.receiving ? QStringLiteral("Disable ALE receive") : QStringLiteral("Enable ALE receive"));
    QStringList reasons;
    if (!mSnapshot.connect.available && !mSnapshot.connect.reason.empty() && !embedded)
    {
        reasons << text_of(mSnapshot.connect.reason);
    }
    if (embedded && mSnapshot.holding)
    {
        reasons << QStringLiteral("The modem is holding after it lost its controller. Resume clears the hold and restores what it was doing; it starts no transmission.");
    }
    if (embedded && !mSnapshot.set_receive.available && !mSnapshot.set_receive.reason.empty() && !mSnapshot.holding)
    {
        reasons << QStringLiteral("Receive: ") + text_of(mSnapshot.set_receive.reason);
    }
    mReason->setText(reasons.join(QLatin1Char('\n')));
    mSummary->setText(text_of(mSnapshot.summary));
    const auto& sync = mSnapshot.sync;
    const bool show_settings = embedded && sync.phase != SyncPhase::idle && sync.phase != SyncPhase::waiting;
    mSettingsGroup->setVisible(show_settings);
    mSettingsMessage->setText(text_of(sync.message));
    mSettingsPc->setText(sync.pc_summary.empty() ? QString{} : QStringLiteral("modem-terminal: ") + text_of(sync.pc_summary));
    mSettingsModem->setText(sync.modem_summary.empty() ? QString{} : QStringLiteral("The modem: ") + text_of(sync.modem_summary));
    mLossPolicyLabel->setVisible(sync.needs_loss_policy);
    mLossPolicy->setVisible(sync.needs_loss_policy);
    mUsePc->setEnabled(sync.can_use_pc);
    mKeepModem->setEnabled(sync.can_use_modem);
    mUsePc->setVisible(sync.phase == SyncPhase::differs || sync.phase == SyncPhase::modem_empty || sync.can_use_pc);
    mKeepModem->setVisible(sync.phase == SyncPhase::differs || sync.can_use_modem);
    if (embedded && sync.phase == SyncPhase::differs && sync.serial != mPopupSerial)
    {
        mPopupSerial = sync.serial;
        offer_settings_choice();
    }
    if (mSnapshot.phase != RemoteLinkPhase::connecting && mFeedback->text() == QStringLiteral("Connecting..."))
    {
        mFeedback->clear(); // The connection has settled; the summary says how.
    }

    QStringList details;
    if (embedded)
    {
        QString connection;
        switch (mSnapshot.phase)
        {
        case RemoteLinkPhase::idle:
            connection = QStringLiteral("Not connected.");
            break;
        case RemoteLinkPhase::connecting:
            connection = QStringLiteral("Connecting on %1...").arg(text_of(mSnapshot.port));
            break;
        case RemoteLinkPhase::connected:
            connection = QStringLiteral("Connected on %1. UTC %2.")
                             .arg(text_of(mSnapshot.port), mSnapshot.utc_synchronized ? QStringLiteral("synchronised from this PC") : QStringLiteral("not yet synchronised"));
            break;
        case RemoteLinkPhase::ending:
            connection = QStringLiteral("Disconnecting...");
            break;
        case RemoteLinkPhase::closed:
            connection = QStringLiteral("Disconnected.");
            break;
        case RemoteLinkPhase::failed:
            connection = QStringLiteral("The connection ended: ") + text_of(mSnapshot.diagnostic);
            break;
        }
        details << connection;
        if (mSnapshot.phase != RemoteLinkPhase::failed && !mSnapshot.diagnostic.empty())
        {
            details << text_of(mSnapshot.diagnostic);
        }
        if (mSnapshot.have_modem)
        {
            details << QString{};
            details << QStringLiteral("Modem");
            details << QStringLiteral("  Device ID: %1").arg(text_of(mSnapshot.device_id));
            details << QStringLiteral("  Firmware: %1").arg(mSnapshot.firmware.empty() ? QStringLiteral("not reported") : text_of(mSnapshot.firmware));
            details << QStringLiteral("  Station: %1").arg(mSnapshot.station_revision.empty() ? QStringLiteral("not reported") : text_of(mSnapshot.station_revision));
            if (!mSnapshot.core_revision.empty())
            {
                details << QStringLiteral("  Core: %1").arg(text_of(mSnapshot.core_revision));
            }
            details << QStringLiteral("  Operations it offers:");
            for (const auto& operation : mSnapshot.operations)
            {
                details << QStringLiteral("    - ") + text_of(operation);
            }
            if (mSnapshot.operations.empty())
            {
                details << QStringLiteral("    (none)");
            }
        }
        if (mSnapshot.have_state)
        {
            details << QString{};
            details << QStringLiteral("State");
            for (const auto& line : mSnapshot.state_lines)
            {
                details << QStringLiteral("  ") + text_of(line);
            }
        }
        if (!mSnapshot.receive_fault.empty())
        {
            details << QString{};
            details << QStringLiteral("Last modem command: ") + text_of(mSnapshot.receive_fault);
        }
    }
    else
    {
        details << QStringLiteral("The station on this PC runs with the Audio and Radio tabs.");
        details << QStringLiteral("To use the embedded modem, choose it above.");
    }
    const auto joined = details.join(QLatin1Char('\n'));
    if (mDetails->toPlainText() != joined)
    {
        mDetails->setPlainText(joined);
    }
}

} // namespace modem_app::terminal
