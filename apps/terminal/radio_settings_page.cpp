/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "radio_settings_page.hpp"
#include "settings_editor_style.hpp"
#include "settings_page_layout.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

QString page_text(const char* text)
{
    return QCoreApplication::translate("RadioSettingsPage", text);
}

QString from_utf8(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

std::string to_utf8(const QString& text)
{
    const auto bytes = text.toUtf8();
    return {bytes.constData(), static_cast<std::size_t>(bytes.size())};
}

constexpr std::uint32_t preferred_baud = 19200U;
// The radio module holds the device name in 32 bytes including the terminator.
constexpr std::size_t device_limit = 31U;

bool valid_device(std::string_view device)
{
    return !device.empty() && device.size() <= device_limit && std::ranges::all_of(device, [](char byte) { return static_cast<unsigned char>(byte) > ' ' && byte != 127; });
}

QString hex_byte(std::uint8_t value)
{
    return QStringLiteral("%1").arg(value, 2, 16, QLatin1Char('0')).toUpper();
}

std::optional<std::uint8_t> parse_hex_byte(std::string_view text)
{
    if (text.empty() || text.size() > 2U)
    {
        return std::nullopt;
    }
    unsigned value = 0U;
    for (const char digit : text)
    {
        value <<= 4U;
        if (digit >= '0' && digit <= '9')
        {
            value |= static_cast<unsigned>(digit - '0');
        }
        else if (digit >= 'A' && digit <= 'F')
        {
            value |= static_cast<unsigned>(digit - 'A' + 10);
        }
        else if (digit >= 'a' && digit <= 'f')
        {
            value |= static_cast<unsigned>(digit - 'a' + 10);
        }
        else
        {
            return std::nullopt;
        }
    }
    return static_cast<std::uint8_t>(value);
}

// Refill one combo with a model's allowed values, keeping the current choice
// when the new list still allows it.
template <typename Value, typename Label> void refill(QComboBox* combo, const std::vector<Value>& values, Label label)
{
    const auto current = combo->currentData();
    combo->clear();
    for (const auto value : values)
    {
        combo->addItem(label(value), QVariant::fromValue(static_cast<int>(value)));
    }
    const auto kept = current.isValid() ? combo->findData(current) : -1;
    combo->setCurrentIndex(kept >= 0 ? kept : 0);
    combo->setEnabled(combo->count() > 1);
}

template <typename Value> void select(QComboBox* combo, Value value)
{
    const auto found = combo->findData(QVariant::fromValue(static_cast<int>(value)));
    if (found >= 0)
    {
        combo->setCurrentIndex(found);
    }
}

QComboBox* make_combo(QWidget* parent, const char* name)
{
    auto* combo = new QComboBox(parent);
    combo->setObjectName(QLatin1String(name));
    return combo;
}

} // namespace

RadioSettingsPage::RadioSettingsPage(std::function<SettingsResult(const RadioSetupDraft&)> apply, QWidget* parent) : QWidget(parent), mApply(std::move(apply))
{
    setObjectName(QStringLiteral("radioSettingsPage"));
    setStyleSheet(QString::fromLatin1(settings_editor_style));
    SettingsPageLayout page_layout{this};
    auto* column = page_layout.content;
    column->setContentsMargins(0, 0, 0, 0);

    auto* form = new QFormLayout;
    mModel = make_combo(this, "radioSettingsModel");
    form->addRow(page_text("Radio"), mModel);
    mDevice = make_combo(this, "radioSettingsDevice");
    mDevice->setEditable(true);
    mDevice->setInsertPolicy(QComboBox::NoInsert);
    mDevice->lineEdit()->setPlaceholderText(QStringLiteral("COM4"));
    mDevice->lineEdit()->setMaxLength(static_cast<int>(device_limit));
    form->addRow(page_text("Port"), mDevice);
    mAddress = new QLineEdit(this);
    mAddress->setObjectName(QStringLiteral("radioSettingsCivAddress"));
    mAddress->setMaxLength(2);
    mAddress->setPlaceholderText(QStringLiteral("7C"));
    mAddressLabel = new QLabel(page_text("CI-V address (hex)"), this);
    form->addRow(mAddressLabel, mAddress);
    mDataInput = make_combo(this, "radioSettingsDataInput");
    mDataInputLabel = new QLabel(page_text("Data input"), this);
    form->addRow(mDataInputLabel, mDataInput);
    mBaud = make_combo(this, "radioSettingsBaud");
    form->addRow(page_text("Baud"), mBaud);
    mFraming = make_combo(this, "radioSettingsFraming");
    form->addRow(page_text("Framing"), mFraming);
    mFlow = make_combo(this, "radioSettingsFlow");
    form->addRow(page_text("Flow control"), mFlow);
    mPtt = make_combo(this, "radioSettingsPtt");
    form->addRow(page_text("PTT"), mPtt);
    // RTS or DTR keying may use a separate PTT interface instead of the radio's port.
    mPttDevice = make_combo(this, "radioSettingsPttDevice");
    mPttDevice->setEditable(true);
    mPttDevice->setInsertPolicy(QComboBox::NoInsert);
    mPttDevice->lineEdit()->setMaxLength(static_cast<int>(device_limit));
    mPttDevice->lineEdit()->setPlaceholderText(page_text("Same as the radio port"));
    mPttDeviceLabel = new QLabel(page_text("PTT device"), this);
    form->addRow(mPttDeviceLabel, mPttDevice);
    mTuner = new QCheckBox(page_text("Use tuner"), this);
    mTuner->setObjectName(QStringLiteral("radioSettingsTuner"));
    form->addRow(QString{}, mTuner);
    mTunerNote = new QLabel(page_text("Use the radio antenna tuner for transmissions. Modem audio waits for checked radio readiness."), this);
    mTunerNote->setObjectName(QStringLiteral("radioSettingsTunerNote"));
    mTunerNote->setTextFormat(Qt::PlainText);
    mTunerNote->setWordWrap(true);
    form->addRow(mTunerNote);
    mAntenna = new QCheckBox(page_text("Antenna switch / PTT-out interface (configured separately)"), this);
    mAntenna->setObjectName(QStringLiteral("radioSettingsAntennaSwitch"));
    form->addRow(QString{}, mAntenna);
    column->addLayout(form);
    mPortStatus = new QLabel(this);
    mPortStatus->setObjectName(QStringLiteral("radioSettingsPortStatus"));
    mPortStatus->setTextFormat(Qt::PlainText);
    mPortStatus->setWordWrap(true);
    column->addWidget(mPortStatus);
    connect(mDevice, &QComboBox::currentTextChanged, this, [this] { update_port_status(); });
    connect(mPttDevice, &QComboBox::currentTextChanged, this, [this] { update_port_status(); });
    connect(mPtt, &QComboBox::currentIndexChanged, this, [this](int) { update_ptt_rows(); });
    mLineKeyedNote = new QLabel(page_text("No commands are sent to this radio: VOX or the selected RTS or DTR line keys it. "
                                          "Tuning and frequency read-back are not available."),
                                this);
    mLineKeyedNote->setObjectName(QStringLiteral("radioSettingsLineKeyedNote"));
    mLineKeyedNote->setTextFormat(Qt::PlainText);
    mLineKeyedNote->setWordWrap(true);
    column->addWidget(mLineKeyedNote);
    connect(mModel, &QComboBox::currentIndexChanged, this, [this](int) { refill_for_model(); });

    auto* hint = new QLabel(page_text("Choose the radio first; serial settings then offer what that radio accepts. Ports list all detected serial devices. "
                                      "The port opens only when you connect from the Radio tab, and changes apply while "
                                      "the radio is disconnected. The ALE station keys the radio by the chosen PTT method "
                                      "through this same connection."),
                            this);
    hint->setTextFormat(Qt::PlainText);
    hint->setWordWrap(true);
    column->addWidget(hint);

    mApplyReason = new QLabel(this);
    mApplyReason->setObjectName(QStringLiteral("radioSettingsApplyReason"));
    mApplyReason->setTextFormat(Qt::PlainText);
    mApplyReason->setWordWrap(true);
    page_layout.footer->addWidget(mApplyReason);
    mFeedback = new QLabel(this);
    mFeedback->setObjectName(QStringLiteral("radioSettingsFeedback"));
    mFeedback->setTextFormat(Qt::PlainText);
    mFeedback->setWordWrap(true);
    page_layout.footer->addWidget(mFeedback);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    auto* cancel = new QPushButton(page_text("Cancel"), this);
    cancel->setObjectName(QStringLiteral("radioSettingsCancel"));
    cancel->setAutoDefault(false);
    connect(cancel, &QPushButton::clicked, this, &RadioSettingsPage::cancel_draft);
    buttons->addWidget(cancel);
    mApplyButton = new QPushButton(page_text("Apply"), this);
    mApplyButton->setObjectName(QStringLiteral("radioSettingsApply"));
    mApplyButton->setAutoDefault(false);
    connect(mApplyButton, &QPushButton::clicked, this, &RadioSettingsPage::apply_draft);
    buttons->addWidget(mApplyButton);
    page_layout.footer->addLayout(buttons);
    column->addStretch();

    set_models({});
    set_apply_state({});
}

void RadioSettingsPage::set_models(std::vector<RadioModelChoice> models)
{
    mModels = std::move(models);
    const auto current = mModel->currentData().toString();
    const QSignalBlocker block{mModel};
    mModel->clear();
    for (const auto& model : mModels)
    {
        mModel->addItem(from_utf8(model.name), from_utf8(model.id));
    }
    const auto kept = mModel->findData(current);
    mModel->setCurrentIndex(kept >= 0 ? kept : 0);
    mModel->setEnabled(!mModels.empty());
    refill_for_model();
}

void RadioSettingsPage::set_available_ports(const std::vector<std::string>& ports, const std::string& error)
{
    mPortsKnown = true;
    mPortError = error;
    for (auto* combo : {mDevice, mPttDevice})
    {
        const auto typed = combo->currentText();
        const QSignalBlocker block{combo};
        combo->clear();
        for (const auto& port : ports)
        {
            combo->addItem(from_utf8(port));
        }
        combo->setCurrentText(typed);
    }
    update_port_status();
}

void RadioSettingsPage::update_port_status()
{
    if (!mPortsKnown)
    {
        return;
    }
    if (!mPortError.empty())
    {
        mPortStatus->setText(from_utf8(mPortError));
        return;
    }
    QStringList missing;
    for (const auto* combo : {mDevice, mPttDevice})
    {
        const auto typed = combo->currentText();
        if (!typed.isEmpty() && combo->findText(typed) < 0 && !missing.contains(typed))
        {
            missing.push_back(typed);
        }
    }
    mPortStatus->setText(!missing.isEmpty() ? page_text("Not in the current port list: %1. The saved or typed name is kept.").arg(missing.join(QStringLiteral(", ")))
                                          : mDevice->count() == 0 ? page_text("No serial ports were found. You can enter a port name manually.")
                                                                 : page_text("Detected ports are listed; their presence does not identify the radio or mean the port is free."));
}

const RadioModelChoice* RadioSettingsPage::selected_model() const
{
    const auto id = to_utf8(mModel->currentData().toString());
    const auto found = std::ranges::find(mModels, id, &RadioModelChoice::id);
    return found == mModels.end() ? nullptr : &*found;
}

void RadioSettingsPage::refill_for_model()
{
    static const RadioModelChoice none{};
    const auto& model = selected_model() != nullptr ? *selected_model() : none;
    // Keep the drafted speed if the new list allows it, else prefer 19200, else the first.
    const auto previous_baud = mBaud->currentData();
    refill(mBaud, model.baud_rates, [](std::uint32_t rate) { return QString::number(rate); });
    if (!previous_baud.isValid() || mBaud->findData(previous_baud) < 0)
    {
        select(mBaud, preferred_baud);
    }
    refill(mFraming, model.framings, [](SerialFraming value) { return QLatin1String(framing_label(value)); });
    refill(mFlow, model.flow_controls, [](SerialFlowControl value) { return QLatin1String(flow_label(value)); });
    refill(mPtt, model.ptt_methods, [](PttMethod value) { return QLatin1String(ptt_label(value)); });

    // Radio-specific rows appear only for radios that have them.
    const bool has_address = model.default_civ_address.has_value();
    mAddress->setVisible(has_address);
    mAddressLabel->setVisible(has_address);
    if (has_address)
    {
        mAddress->setText(hex_byte(*model.default_civ_address));
    }
    mAddress->setReadOnly(!model.civ_address_editable);
    const auto input = mDataInput->currentText();
    mDataInput->clear();
    for (const auto& name : model.data_inputs)
    {
        mDataInput->addItem(from_utf8(name));
    }
    const auto kept_input = mDataInput->findText(input);
    mDataInput->setCurrentIndex(kept_input >= 0 ? kept_input : 0);
    const bool has_inputs = !model.data_inputs.empty();
    mDataInput->setVisible(has_inputs);
    mDataInputLabel->setVisible(has_inputs);
    mLineKeyedNote->setVisible(selected_model() != nullptr && !model.sends_commands);
    mTuner->setVisible(model.tuner_control);
    mTunerNote->setVisible(model.tuner_control);
    if (!model.tuner_control)
    {
        mTuner->setChecked(false);
    }
    mAntenna->setVisible(model.antenna_switch);
    if (!model.antenna_switch)
    {
        mAntenna->setChecked(false);
    }
    update_ptt_rows();
    set_apply_state(mApplyState);
}

void RadioSettingsPage::update_ptt_rows()
{
    const auto ptt = static_cast<PttMethod>(mPtt->currentData().toInt());
    const bool line_keyed = mPtt->count() > 0 && (ptt == PttMethod::rts || ptt == PttMethod::dtr);
    mPttDevice->setVisible(line_keyed);
    mPttDeviceLabel->setVisible(line_keyed);
}

void RadioSettingsPage::update_tuner_controls()
{
    const auto* model = selected_model();
    const bool configurable = model != nullptr && model->tuner_control && mApplyState.available && static_cast<bool>(mApply);
    mTuner->setEnabled(configurable);
}

void RadioSettingsPage::open_draft(const RadioSetupDraft& applied, const ActionState& apply_state)
{
    mApplied = applied;
    load(applied);
    mFeedback->clear();
    set_apply_state(apply_state);
}

void RadioSettingsPage::set_apply_state(const ActionState& apply_state)
{
    mApplyState = apply_state;
    update_tuner_controls();
    const bool have_model = selected_model() != nullptr;
    // A radio that describes no allowed value for a setting cannot be configured.
    const bool describable = mBaud->count() > 0 && mFraming->count() > 0 && mFlow->count() > 0 && mPtt->count() > 0;
    mApplyButton->setEnabled(apply_state.available && static_cast<bool>(mApply) && have_model && describable);
    if (!mApply || mModels.empty())
    {
        mApplyReason->setText(page_text("No radio modules are available."));
    }
    else if (have_model && !describable)
    {
        mApplyReason->setText(page_text("This radio does not describe its serial settings; it cannot be configured here."));
    }
    else if (!apply_state.available)
    {
        mApplyReason->setText(apply_state.reason.empty() ? page_text("Disconnect the radio before changing its setup.") : from_utf8(apply_state.reason));
    }
    else
    {
        mApplyReason->clear();
    }
}

void RadioSettingsPage::cancel_draft()
{
    load(mApplied);
    mFeedback->clear();
}

void RadioSettingsPage::load(const RadioSetupDraft& setup)
{
    const auto model = mModel->findData(from_utf8(setup.model_id));
    if (model >= 0)
    {
        mModel->setCurrentIndex(model);
    }
    refill_for_model();
    mDevice->setCurrentText(from_utf8(setup.device));
    if (setup.civ_address && mAddress->isVisibleTo(this) && !mAddress->isReadOnly())
    {
        mAddress->setText(hex_byte(*setup.civ_address));
    }
    const auto input = mDataInput->findText(from_utf8(setup.data_input));
    if (input >= 0)
    {
        mDataInput->setCurrentIndex(input);
    }
    select(mBaud, setup.baud);
    select(mFraming, setup.framing);
    select(mFlow, setup.flow_control);
    select(mPtt, setup.ptt);
    mPttDevice->setCurrentText(from_utf8(setup.ptt_device));
    mTuner->setChecked(setup.tuner_control && mTuner->isVisibleTo(this));
    update_tuner_controls();
    mAntenna->setChecked(setup.antenna_switch && mAntenna->isVisibleTo(this));
    update_ptt_rows();
}

void RadioSettingsPage::apply_draft()
{
    const auto* model = selected_model();
    if (!mApplyState.available || !mApply || model == nullptr)
    {
        return;
    }
    RadioSetupDraft draft;
    draft.model_id = model->id;
    draft.device = to_utf8(mDevice->currentText().trimmed());
    const auto ptt = static_cast<PttMethod>(mPtt->currentData().toInt());
    const bool line_keyed = ptt == PttMethod::rts || ptt == PttMethod::dtr;
    if (line_keyed)
    {
        draft.ptt_device = to_utf8(mPttDevice->currentText().trimmed());
        if (!draft.ptt_device.empty() && !valid_device(draft.ptt_device))
        {
            mFeedback->setText(page_text("Enter the PTT device port in 1 to 31 characters without spaces, or leave it empty to key the radio port."));
            return;
        }
    }
    // The radio port carries commands, or the keying line when no separate
    // PTT device does. A fixed radio keyed by VOX or by a separate PTT device
    // needs no radio port at all.
    const bool port_needed = model->sends_commands || (line_keyed && draft.ptt_device.empty());
    if (port_needed ? !valid_device(draft.device) : !(draft.device.empty() || valid_device(draft.device)))
    {
        mFeedback->setText(page_text("Enter the port name, such as COM4 or /dev/ttyUSB0, in 1 to 31 characters without spaces."));
        return;
    }
    draft.tuner_control = model->tuner_control && mTuner->isChecked();
    draft.antenna_switch = model->antenna_switch && mAntenna->isChecked();
    if (mBaud->count() == 0 || mFraming->count() == 0 || mFlow->count() == 0 || mPtt->count() == 0)
    {
        mFeedback->setText(page_text("This radio does not describe its serial settings; it cannot be configured here."));
        return;
    }
    if (model->default_civ_address && !model->civ_address_editable)
    {
        draft.civ_address = model->default_civ_address;
    }
    else if (model->default_civ_address)
    {
        const auto address = parse_hex_byte(to_utf8(mAddress->text().trimmed()));
        if (!address)
        {
            mFeedback->setText(page_text("Enter the CI-V address as one or two hex digits, such as 7C or 94."));
            return;
        }
        draft.civ_address = address;
    }
    if (!model->data_inputs.empty())
    {
        draft.data_input = to_utf8(mDataInput->currentText());
    }
    draft.baud = static_cast<std::uint32_t>(mBaud->currentData().toInt());
    draft.framing = static_cast<SerialFraming>(mFraming->currentData().toInt());
    draft.flow_control = static_cast<SerialFlowControl>(mFlow->currentData().toInt());
    draft.ptt = static_cast<PttMethod>(mPtt->currentData().toInt());
    const auto result = mApply(draft);
    if (result.applied)
    {
        mApplied = draft;
        // Saved is not connected: the port opens only on Connect.
        mFeedback->setText(page_text("Radio setup saved. It is used the next time you connect from the Radio tab."));
    }
    else
    {
        mFeedback->setText(result.error.empty() ? page_text("The radio setup was not applied.") : from_utf8(result.error));
    }
}

} // namespace modem_app::terminal
