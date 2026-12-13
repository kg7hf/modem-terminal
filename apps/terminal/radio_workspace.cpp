/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "radio_workspace.hpp"
#include "frequency_text.hpp"

#include <QCoreApplication>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QString>
#include <QToolButton>
#include <QVBoxLayout>

#include <string_view>

namespace modem_app::terminal
{
namespace
{

QString view_text(const char* text)
{
    return QCoreApplication::translate("RadioWorkspace", text);
}

QString from_utf8(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QLabel* plain_label(QWidget* parent, const char* object_name = nullptr)
{
    auto* label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    if (object_name != nullptr)
    {
        label->setObjectName(QLatin1String(object_name));
    }
    return label;
}

QString state_text(RadioPanelState state)
{
    switch (state)
    {
    case RadioPanelState::no_module:
        return view_text("No radio module loaded");
    case RadioPanelState::disconnected:
        return view_text("Disconnected");
    case RadioPanelState::connecting:
        return view_text("Connecting");
    case RadioPanelState::receive_confirmed:
        return view_text("Connected · receive confirmed by the radio");
    case RadioPanelState::preparing_transmit:
        return view_text("Preparing transmit — waiting for radio readiness");
    case RadioPanelState::transmit_confirmed:
        return view_text("Transmitting · TX confirmed by the radio");
    case RadioPanelState::unknown:
        return view_text("Radio state unknown · Disconnect to recover before tuning");
    case RadioPanelState::busy_elsewhere:
        return view_text("Port in use by another program or session");
    case RadioPanelState::stopping:
        return view_text("Stopping");
    case RadioPanelState::stop_retry:
        return view_text("Stop failed · the port is held until Stop succeeds");
    case RadioPanelState::faulted:
        return view_text("Faulted");
    }
    return view_text("Unknown");
}

QString request_text(ModuleStatus status)
{
    switch (status)
    {
    case ModuleStatus::busy:
        return view_text("The radio is still finishing the previous request.");
    case ModuleStatus::unavailable:
    case ModuleStatus::unsupported:
        return view_text("That action is not available in the current radio state.");
    case ModuleStatus::invalid:
        return view_text("The radio module rejected the request as invalid.");
    default:
        return view_text("The request was not accepted.");
    }
}

QString action_text(RadioPanelAction action)
{
    switch (action)
    {
    case RadioPanelAction::connect:
        return view_text("Connect");
    case RadioPanelAction::disconnect:
        return view_text("Disconnect");
    case RadioPanelAction::tune:
        return view_text("Tune");
    case RadioPanelAction::retry_stop:
        return view_text("Retry Stop");
    case RadioPanelAction::count:
        break;
    }
    return {};
}

const char* action_object_name(RadioPanelAction action)
{
    switch (action)
    {
    case RadioPanelAction::connect:
        return "radioConnect";
    case RadioPanelAction::disconnect:
        return "radioDisconnect";
    case RadioPanelAction::tune:
        return "radioTune";
    case RadioPanelAction::retry_stop:
        return "radioRetryStop";
    case RadioPanelAction::count:
        break;
    }
    return "radioAction";
}

constexpr auto kRadioStyle = R"(
    QWidget#radioWorkspaceRoot {
        background-color: #f3f6f8;
        color: #142b40;
    }
    QFrame#radioPanel {
        background-color: #ffffff;
        border: 1px solid #d4dee7;
        border-radius: 6px;
    }
    QLabel { color: #142b40; }
    QLabel#radioCaption, QLabel#radioReason { color: #496177; }
    QLabel#radioReason { font-size: 8pt; }
    QLabel#radioValue, QLabel#radioStateValue, QLabel#radioRequestedValue, QLabel#radioConfirmedValue {
        font-size: 12pt;
        font-weight: 600;
    }
    QLabel#radioNote {
        background-color: #f3f6f8;
        border: 1px solid #d4dee7;
        border-radius: 5px;
        padding: 6px 8px;
        color: #496177;
    }
    QLabel#radioSimulated {
        background-color: #fff4d6;
        color: #6b4e00;
        border: 1px solid #e6c766;
        border-radius: 5px;
        padding: 6px 8px;
        font-weight: 600;
    }
    QLabel#radioFault {
        background-color: #fbeaea;
        color: #8c2f39;
        border: 1px solid #e4b4ba;
        border-radius: 5px;
        padding: 4px 8px;
    }
    QLineEdit#radioFrequencyEntry {
        border: 1px solid #b9c8d5;
        border-radius: 4px;
        padding: 4px 6px;
        background-color: #ffffff;
    }
    QToolButton[radioAction="true"] {
        background-color: #e0f1ee;
        color: #005952;
        border: 1px solid #9fc9c4;
        border-radius: 5px;
        padding: 5px 10px;
    }
    QToolButton[radioAction="true"]:disabled {
        background-color: #eef2f5;
        color: #8ba0b2;
        border-color: #d4dee7;
    }
    QToolButton[radioAction="true"]:hover:enabled {
        background-color: #cfe9e4;
    }
    QScrollArea {
        border: none;
        background: transparent;
    }
)";

QFrame* panel(QWidget* parent, QVBoxLayout*& column)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("radioPanel"));
    column = new QVBoxLayout(frame);
    column->setContentsMargins(12, 10, 12, 10);
    column->setSpacing(4);
    return frame;
}

QLabel* caption(QWidget* parent, const char* text)
{
    auto* label = plain_label(parent, "radioCaption");
    label->setText(view_text(text));
    return label;
}

} // namespace

RadioWorkspace::RadioWorkspace(RadioPanelCommands commands, QWidget* parent) : QWidget(parent), mCommands(std::move(commands))
{
    setObjectName(QStringLiteral("radioWorkspaceRoot"));
    setStyleSheet(QString::fromLatin1(kRadioStyle));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget(scroll);
    content->setObjectName(QStringLiteral("radioWorkspaceRoot"));
    auto* column = new QVBoxLayout(content);
    column->setContentsMargins(12, 12, 12, 12);
    column->setSpacing(8);
    scroll->setWidget(content);
    root->addWidget(scroll);

    mSimulatedBanner = plain_label(content, "radioSimulated");
    mSimulatedBanner->setText(view_text("SIMULATED DEVICE · fake serial transport. This is not a radio: no port is opened "
                                        "and nothing here is evidence of physical radio control."));
    mSimulatedBanner->setVisible(false);
    column->addWidget(mSimulatedBanner);

    const auto make_button = [this](QWidget* owner, RadioPanelAction action)
    {
        auto* button = new QToolButton(owner);
        button->setObjectName(QLatin1String(action_object_name(action)));
        button->setProperty("radioAction", true);
        button->setText(action_text(action));
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setFocusPolicy(Qt::StrongFocus);
        connect(button, &QToolButton::clicked, this, [this, action] { submit(action); });
        mButtons[static_cast<std::size_t>(action)] = button;
        return button;
    };

    QVBoxLayout* radio_column{};
    auto* radio_panel = panel(content, radio_column);
    radio_column->addWidget(caption(radio_panel, "RADIO"));
    mTypeValue = plain_label(radio_panel, "radioValue");
    radio_column->addWidget(mTypeValue);
    mStateValue = plain_label(radio_panel, "radioStateValue");
    radio_column->addWidget(mStateValue);
    mEndpointValue = plain_label(radio_panel, "radioCaption");
    radio_column->addWidget(mEndpointValue);
    mStatusLine = plain_label(radio_panel, "radioCaption");
    radio_column->addWidget(mStatusLine);
    mFaultBanner = plain_label(radio_panel, "radioFault");
    mFaultBanner->setVisible(false);
    radio_column->addWidget(mFaultBanner);
    auto* connection_row = new QHBoxLayout;
    connection_row->setSpacing(6);
    for (const auto action : {RadioPanelAction::connect, RadioPanelAction::disconnect, RadioPanelAction::retry_stop})
    {
        connection_row->addWidget(make_button(radio_panel, action));
    }
    connection_row->addStretch();
    radio_column->addLayout(connection_row);
    column->addWidget(radio_panel);

    QVBoxLayout* frequency_column{};
    auto* frequency_panel = panel(content, frequency_column);
    frequency_column->addWidget(caption(frequency_panel, "FREQUENCY"));
    // Requested and confirmed side by side, aligned row by row, values on one line.
    auto* values = new QGridLayout;
    values->setHorizontalSpacing(32);
    values->setVerticalSpacing(2);
    values->addWidget(caption(frequency_panel, "Requested"), 0, 0);
    values->addWidget(caption(frequency_panel, "Confirmed by the radio"), 0, 1);
    mRequestedValue = plain_label(frequency_panel, "radioValue");
    mRequestedValue->setObjectName(QStringLiteral("radioRequestedValue"));
    mRequestedValue->setWordWrap(false);
    values->addWidget(mRequestedValue, 1, 0);
    mConfirmedValue = plain_label(frequency_panel, "radioConfirmedValue");
    mConfirmedValue->setWordWrap(false);
    values->addWidget(mConfirmedValue, 1, 1);
    mModeValue = plain_label(frequency_panel, "radioCaption");
    mModeValue->setObjectName(QStringLiteral("radioModeValue"));
    values->addWidget(mModeValue, 2, 1);
    // Room for "54.000000 MHz" in the value font without clipping.
    values->setColumnMinimumWidth(0, mRequestedValue->fontMetrics().horizontalAdvance(QStringLiteral("000.000000 MHz")) * 3 / 2);
    values->setColumnStretch(1, 1);
    frequency_column->addLayout(values);

    auto* tune_row = new QHBoxLayout;
    tune_row->setSpacing(6);
    auto* entry_caption = caption(frequency_panel, "Tune to (MHz, USB)");
    tune_row->addWidget(entry_caption);
    mFrequencyEntry = new QLineEdit(frequency_panel);
    mFrequencyEntry->setObjectName(QStringLiteral("radioFrequencyEntry"));
    mFrequencyEntry->setPlaceholderText(QStringLiteral("7.102000"));
    mFrequencyEntry->setMaximumWidth(140);
    entry_caption->setBuddy(mFrequencyEntry);
    connect(mFrequencyEntry, &QLineEdit::returnPressed, this, [this] { submit(RadioPanelAction::tune); });
    tune_row->addWidget(mFrequencyEntry);
    tune_row->addWidget(make_button(frequency_panel, RadioPanelAction::tune));
    tune_row->addStretch();
    frequency_column->addLayout(tune_row);
    mActionReason = plain_label(frequency_panel, "radioReason");
    mActionReason->setObjectName(QStringLiteral("radioActionReason"));
    frequency_column->addWidget(mActionReason);
    column->addWidget(frequency_panel);

    QVBoxLayout* scope_column{};
    auto* scope_panel = panel(content, scope_column);
    scope_column->addWidget(caption(scope_panel, "SCOPE"));
    auto* scope_note = plain_label(scope_panel, "radioNote");
    scope_note->setText(view_text("This tab connects the radio, tunes it in USB and shows only what the radio confirms. "
                                  "Scanning, soundings and calls run from the ALE tab, which keys the radio through this "
                                  "same connection. Change the radio, port and speed in Setup above."));
    scope_column->addWidget(scope_note);
    column->addWidget(scope_panel);
    column->addStretch();

    set_snapshot(RadioPanelSnapshot{});
}

void RadioWorkspace::set_snapshot(const RadioPanelSnapshot& snapshot)
{
    mSnapshot = snapshot;
    mSimulatedBanner->setVisible(snapshot.simulated);
    const bool loaded = snapshot.state != RadioPanelState::no_module;
    mTypeValue->setText(snapshot.radio_type.empty() ? view_text("No radio module loaded") : from_utf8(snapshot.radio_type));
    mStateValue->setText(state_text(snapshot.state));
    if (!loaded || snapshot.setup.device.empty())
    {
        mEndpointValue->setText(view_text("No radio port configured · choose the radio and port in Setup above"));
    }
    else
    {
        const auto& setup = snapshot.setup;
        mEndpointValue->setText(view_text("Port %1 · %2 baud · %3 · flow %4 · PTT %5")
                                    .arg(from_utf8(setup.device))
                                    .arg(setup.baud)
                                    .arg(QLatin1String(framing_label(setup.framing)))
                                    .arg(QLatin1String(flow_label(setup.flow_control)))
                                    .arg(QLatin1String(ptt_label(setup.ptt))));
    }
    mStatusLine->setText(from_utf8(snapshot.status));
    mStatusLine->setVisible(!snapshot.status.empty());
    mFaultBanner->setText(from_utf8(snapshot.fault));
    mFaultBanner->setVisible(!snapshot.fault.empty());

    mRequestedValue->setText(snapshot.requested_hz ? format_megahertz(*snapshot.requested_hz) + QStringLiteral(" MHz") : view_text("None"));
    if (snapshot.confirmed_hz)
    {
        mConfirmedValue->setText(format_megahertz(*snapshot.confirmed_hz) + QStringLiteral(" MHz"));
        mModeValue->setText(snapshot.state == RadioPanelState::transmit_confirmed ? view_text("USB · transmitting, confirmed by read-back")
                                                                                   : view_text("USB · confirmed by read-back"));
    }
    else
    {
        mConfirmedValue->setText(view_text("Not confirmed"));
        mModeValue->setText(snapshot.requested_hz ? view_text("The radio has not confirmed the last request") : QString{});
    }

    for (std::size_t index = 0U; index < mButtons.size(); ++index)
    {
        const auto& state = snapshot.actions[index];
        mButtons[index]->setEnabled(state.available);
        const auto reason = from_utf8(state.reason);
        mButtons[index]->setToolTip(reason.isEmpty() ? mButtons[index]->text() : reason);
    }
    // The line under the tuning row explains Tune only; the connection buttons
    // carry their reasons as tooltips.
    const auto& tune = snapshot.action(RadioPanelAction::tune);
    mFrequencyEntry->setEnabled(tune.available);
    const bool explain = loaded && !tune.available && !tune.reason.empty();
    mActionReason->setText(explain ? from_utf8(tune.reason) : QString{});
    mActionReason->setVisible(explain);
}

void RadioWorkspace::submit(RadioPanelAction action)
{
    if (!mSnapshot.action(action).available || !mCommands.submit)
    {
        return;
    }
    std::optional<std::uint64_t> frequency;
    if (action == RadioPanelAction::tune)
    {
        const auto text = mFrequencyEntry->text().toUtf8();
        frequency = parse_megahertz(std::string_view{text.constData(), static_cast<std::size_t>(text.size())});
        if (!frequency)
        {
            mActionReason->setText(view_text("Enter a frequency in MHz with up to six decimals, for example 7.102."));
            mActionReason->setVisible(true);
            return;
        }
    }
    show_request_result(mCommands.submit(action, frequency));
}

void RadioWorkspace::show_request_result(ModuleStatus status)
{
    if (status == ModuleStatus::ok)
    {
        return;
    }
    mActionReason->setText(request_text(status));
    mActionReason->setVisible(true);
}

} // namespace modem_app::terminal
