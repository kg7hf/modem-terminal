/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem_radio_page.hpp"
#include "settings_editor_style.hpp"
#include "settings_page_layout.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <optional>
#include <vector>

namespace modem_app::terminal
{

namespace
{

QString text_of(const std::string& value)
{
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

QLabel* wrapped_label(QWidget* parent, const char* name)
{
    auto* label = new QLabel(parent);
    label->setObjectName(QLatin1String(name));
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    return label;
}

QComboBox* make_combo(QWidget* parent, const char* name, const QString& accessible)
{
    auto* combo = new QComboBox(parent);
    combo->setObjectName(QLatin1String(name));
    combo->setAccessibleName(accessible);
    return combo;
}

// One field's allowed values, with the draft's value chosen. The editor lists
// the draft's own value even when the catalog does not offer it, so the value
// is always found.
void fill_combo(QComboBox* combo, const std::vector<RadioChoice>& choices, std::uint32_t current)
{
    const QSignalBlocker block{combo};
    combo->clear();
    for (const auto& choice : choices)
    {
        combo->addItem(text_of(choice.text), QVariant::fromValue(choice.value));
    }
    combo->setCurrentIndex(combo->findData(QVariant::fromValue(current)));
}

void show_row(QLabel* label, QWidget* field, bool shown)
{
    label->setVisible(shown);
    field->setVisible(shown);
}

QString hex_byte(std::uint8_t value)
{
    return QStringLiteral("%1").arg(value, 2, 16, QLatin1Char('0')).toUpper();
}

// What the address field holds: nothing, a bus address, or text that is no
// address. Zero is no address on a CI-V bus, so it reads as nothing.
struct TypedAddress
{
    bool readable{};
    std::optional<std::uint8_t> address{};
};

TypedAddress typed_address(const QString& text)
{
    const auto trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return {true, std::nullopt};
    }
    bool hex = false;
    const auto value = trimmed.toUInt(&hex, 16);
    if (!hex || trimmed.size() > 2 || value > 0xFFU)
    {
        return {false, std::nullopt};
    }
    return {true, value == 0U ? std::nullopt : std::optional<std::uint8_t>{static_cast<std::uint8_t>(value)}};
}

} // namespace

ModemRadioPage::ModemRadioPage(ModemRadioCommands commands, QWidget* parent) : QWidget{parent}, mCommands{std::move(commands)}
{
    setObjectName(QStringLiteral("modemRadioPage"));
    setStyleSheet(QString::fromLatin1(settings_editor_style));
    SettingsPageLayout page_layout{this};
    auto* column = page_layout.content;

    mTarget = wrapped_label(this, "modemRadioTarget");
    column->addWidget(mTarget);
    auto* owner = wrapped_label(this, "modemRadioOwner");
    owner->setText(QStringLiteral("This is the radio connected to the modem board, set up on the board. modem-terminal opens no radio port and no audio "
                                  "device of this PC for it. The radio setup of this PC is kept apart and is used again when the station runs on this PC."));
    column->addWidget(owner);
    mStatus = wrapped_label(this, "modemRadioStatus");
    column->addWidget(mStatus);

    mOnModem = new QGroupBox(QStringLiteral("On the modem now"), this);
    mOnModem->setObjectName(QStringLiteral("modemRadioOnModem"));
    auto* on_modem = new QFormLayout(mOnModem);
    mSaved = wrapped_label(mOnModem, "modemRadioSaved");
    on_modem->addRow(QStringLiteral("Saved setup"), mSaved);
    mBinding = wrapped_label(mOnModem, "modemRadioBinding");
    on_modem->addRow(QStringLiteral("Radio in use"), mBinding);
    column->addWidget(mOnModem);

    mSetup = new QGroupBox(QStringLiteral("Setup to send to the modem"), this);
    mSetup->setObjectName(QStringLiteral("modemRadioSetup"));
    auto* form = new QFormLayout(mSetup);
    mModel = make_combo(mSetup, "modemRadioModel", QStringLiteral("Radio, from the modem's catalog"));
    form->addRow(QStringLiteral("Radio"), mModel);
    mBaudLabel = new QLabel(QStringLiteral("Speed"), mSetup);
    mBaud = make_combo(mSetup, "modemRadioBaud", QStringLiteral("Speed of the radio's control port"));
    form->addRow(mBaudLabel, mBaud);
    mStopBitsLabel = new QLabel(QStringLiteral("Stop bits"), mSetup);
    mStopBits = make_combo(mSetup, "modemRadioStopBits", QStringLiteral("Stop bits of the radio's control port"));
    form->addRow(mStopBitsLabel, mStopBits);
    mPttLabel = new QLabel(QStringLiteral("PTT"), mSetup);
    mPtt = make_combo(mSetup, "modemRadioPtt", QStringLiteral("How the modem keys the radio"));
    form->addRow(mPttLabel, mPtt);
    mAddressLabel = new QLabel(QStringLiteral("CI-V address (hex)"), mSetup);
    mAddress = new QLineEdit(mSetup);
    mAddress->setObjectName(QStringLiteral("modemRadioCivAddress"));
    mAddress->setAccessibleName(QStringLiteral("CI-V address of the radio, in hexadecimal"));
    mAddress->setMaxLength(2);
    form->addRow(mAddressLabel, mAddress);
    mTuner = new QCheckBox(QStringLiteral("Use the radio's antenna tuner"), mSetup);
    mTuner->setObjectName(QStringLiteral("modemRadioTuner"));
    form->addRow(QString{}, mTuner);
    mAudioPathLabel = new QLabel(QStringLiteral("Audio path"), mSetup);
    mAudioPath = make_combo(mSetup, "modemRadioAudioPath", QStringLiteral("Where the radio takes the modem's audio"));
    form->addRow(mAudioPathLabel, mAudioPath);
    mDraft = wrapped_label(mSetup, "modemRadioDraft");
    form->addRow(mDraft);
    column->addWidget(mSetup);
    column->addStretch();

    mApplyReason = wrapped_label(this, "modemRadioApplyReason");
    page_layout.footer->addWidget(mApplyReason);
    mFeedback = wrapped_label(this, "modemRadioFeedback");
    page_layout.footer->addWidget(mFeedback);
    auto* buttons = new QHBoxLayout;
    mRefresh = new QPushButton(QStringLiteral("Read from the modem"), this);
    mRefresh->setObjectName(QStringLiteral("modemRadioRefresh"));
    mRefresh->setAutoDefault(false);
    buttons->addWidget(mRefresh);
    buttons->addStretch();
    mRevert = new QPushButton(QStringLiteral("Revert"), this);
    mRevert->setObjectName(QStringLiteral("modemRadioRevert"));
    mRevert->setAutoDefault(false);
    buttons->addWidget(mRevert);
    mApply = new QPushButton(QStringLiteral("Apply to the modem"), this);
    mApply->setObjectName(QStringLiteral("modemRadioApply"));
    mApply->setAutoDefault(false);
    buttons->addWidget(mApply);
    page_layout.footer->addLayout(buttons);

    connect(mModel, &QComboBox::currentIndexChanged, this, [this](int) { choose_model(); });
    connect(mBaud, &QComboBox::currentIndexChanged, this,
            [this](int)
            {
                mEditor.set_baud(mBaud->currentData().toUInt());
                edited();
            });
    connect(mStopBits, &QComboBox::currentIndexChanged, this,
            [this](int)
            {
                mEditor.set_stop_bits(static_cast<std::uint8_t>(mStopBits->currentData().toUInt()));
                edited();
            });
    connect(mPtt, &QComboBox::currentIndexChanged, this,
            [this](int)
            {
                mEditor.set_ptt(static_cast<std::uint8_t>(mPtt->currentData().toUInt()));
                edited();
            });
    connect(mAudioPath, &QComboBox::currentIndexChanged, this,
            [this](int)
            {
                mEditor.set_audio_path(static_cast<std::uint8_t>(mAudioPath->currentData().toUInt()));
                edited();
            });
    connect(mTuner, &QCheckBox::toggled, this,
            [this](bool use)
            {
                mEditor.set_use_tuner(use);
                edited();
            });
    connect(mAddress, &QLineEdit::textChanged, this, [this](const QString&) { edit_address(); });
    connect(mRefresh, &QPushButton::clicked, this,
            [this]
            {
                if (mCommands.refresh)
                {
                    mCommands.refresh();
                }
            });
    connect(mRevert, &QPushButton::clicked, this,
            [this]
            {
                mEditor.revert();
                mRefusal.clear();
                fill();
                render();
            });
    connect(mApply, &QPushButton::clicked, this, [this] { press_apply(); });

    fill();
    render();
}

void ModemRadioPage::set_snapshot(const ModemRadioPanelSnapshot& snapshot)
{
    mSnapshot = snapshot;
    // The draft is the modem's saved setup until the operator changes it, and
    // the operator's changes outlive a fresh read of the same session.
    const bool replaced = mEditor.take(mSnapshot.radio);
    const bool reread = mSnapshot.radio.info_serial != mInfoSerial;
    mInfoSerial = mSnapshot.radio.info_serial;
    if (replaced || reread)
    {
        fill();
    }
    if (!mRefusal.empty() && mSnapshot.radio.apply_message != mRefusalMessage)
    {
        mRefusal.clear(); // The modem's station has said something newer.
    }
    render();
}

void ModemRadioPage::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (mSnapshot.embedded && mCommands.refresh)
    {
        mCommands.refresh();
    }
}

void ModemRadioPage::fill()
{
    const bool loaded = mEditor.loaded();
    const auto& draft = mEditor.draft();
    fill_combo(mModel, loaded ? mEditor.models() : std::vector<RadioChoice>{}, draft.model);
    fill_combo(mBaud, mEditor.bauds(), draft.baud);
    fill_combo(mStopBits, mEditor.stop_bits(), draft.stop_bits);
    fill_combo(mPtt, mEditor.ptt_methods(), draft.ptt);
    fill_combo(mAudioPath, mEditor.audio_paths(), draft.audio_path);
    // Automatic, and a model the catalog does not list, carry no other choice.
    show_row(mBaudLabel, mBaud, mBaud->count() != 0);
    show_row(mStopBitsLabel, mStopBits, mStopBits->count() != 0);
    show_row(mPttLabel, mPtt, mPtt->count() != 0);
    show_row(mAudioPathLabel, mAudioPath, mAudioPath->count() != 0);
    show_row(mAddressLabel, mAddress, mEditor.takes_address() || draft.civ_address.has_value());
    // Text the operator is typing stands while it reads as the draft's address.
    if (const auto typed = typed_address(mAddress->text()); !typed.readable || typed.address != draft.civ_address)
    {
        const QSignalBlocker block{mAddress};
        mAddress->setText(draft.civ_address ? hex_byte(*draft.civ_address) : QString{});
    }
    mAddressBad = false;
    {
        const QSignalBlocker block{mTuner};
        mTuner->setChecked(draft.use_tuner);
    }
    mTuner->setVisible(mEditor.offers_tuner() || draft.use_tuner);
}

void ModemRadioPage::render()
{
    const auto& radio = mSnapshot.radio;
    const bool loaded = mEditor.loaded();
    mTarget->setText(text_of(mSnapshot.target));
    mTarget->setVisible(!mSnapshot.target.empty());
    mStatus->setText(text_of(mSnapshot.status));
    mStatus->setVisible(!mSnapshot.status.empty());
    mOnModem->setVisible(radio.have_info);
    mSaved->setText(text_of(mSnapshot.saved));
    mBinding->setText(text_of(mSnapshot.binding));
    mSetup->setVisible(loaded);

    std::string reason;
    bool may_apply = false;
    if (!loaded)
    {
        reason = mSnapshot.status;
        mDraft->clear();
    }
    else
    {
        mDraft->setText(mEditor.edited() ? text_of("To send: " + radio_setup_text(radio.info.catalog.values(), mEditor.draft()) + ". The modem does not hold this yet.")
                                         : QStringLiteral("The same as the modem holds. Apply saves it again, and the modem sets up its radio again."));
        const auto errors = mEditor.errors();
        if (mAddressBad)
        {
            reason = "The CI-V address is one or two hexadecimal digits, such as 7C.";
        }
        else if (!errors.empty())
        {
            reason = "This setup does not fit the modem's catalog: " + radio_field_errors_text(errors.values()) + ".";
        }
        else if (!radio.can_apply)
        {
            reason = radio.apply_blocked;
        }
        else
        {
            may_apply = true;
        }
    }
    mApply->setEnabled(may_apply);
    mApply->setToolTip(text_of(reason));
    mRevert->setEnabled(loaded && (mEditor.edited() || mAddressBad));
    mRefresh->setEnabled(mSnapshot.embedded);
    // With no records the status line above already says why; it is not said twice.
    mApplyReason->setText(loaded ? text_of(reason) : QString{});
    mApplyReason->setVisible(loaded && !reason.empty());

    auto feedback = mRefusal;
    if (feedback.empty())
    {
        feedback = radio.apply_message;
        if (!mSnapshot.apply_errors.empty())
        {
            feedback += " Fields: " + mSnapshot.apply_errors + ".";
        }
    }
    mFeedback->setText(text_of(feedback));
    mFeedback->setVisible(!feedback.empty());
}

void ModemRadioPage::choose_model()
{
    if (mModel->currentIndex() < 0)
    {
        return;
    }
    mEditor.choose_model(static_cast<std::uint16_t>(mModel->currentData().toUInt()));
    mRefusal.clear();
    fill();
    render();
}

void ModemRadioPage::edit_address()
{
    const auto typed = typed_address(mAddress->text());
    mAddressBad = !typed.readable;
    if (typed.readable)
    {
        mEditor.set_civ_address(typed.address.value_or(std::uint8_t{0U}));
    }
    edited();
}

void ModemRadioPage::edited()
{
    mRefusal.clear();
    render();
}

void ModemRadioPage::press_apply()
{
    if (!mCommands.apply || !mEditor.loaded() || mAddressBad)
    {
        return;
    }
    const auto result = mCommands.apply(mEditor.draft(), mEditor.edit_scope());
    mRefusal.clear();
    if (result.status != ModuleStatus::ok)
    {
        mRefusal = result.detail.empty() ? std::string{"The setup was not sent."} : result.detail;
        mRefusalMessage = mSnapshot.radio.apply_message;
    }
    render();
}

} // namespace modem_app::terminal
