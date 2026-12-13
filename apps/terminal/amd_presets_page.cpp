/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "amd_presets_page.hpp"
#include "settings_page_layout.hpp"

#include <QCoreApplication>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace modem_app::terminal
{
namespace
{

QString page_text(const char* text)
{
    return QCoreApplication::translate("AmdPresetsPage", text);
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

QString row_label(const AmdPreset& preset)
{
    return from_utf8(preset.name);
}

} // namespace

AmdPresetsPage::AmdPresetsPage(std::function<SettingsResult(const AmdPresets&)> apply, QWidget* parent) : QWidget(parent), mApply(std::move(apply))
{
    setObjectName(QStringLiteral("amdPresetsPage"));
    SettingsPageLayout page_layout{this};
    auto* column = page_layout.content;
    column->setContentsMargins(0, 0, 0, 0);

    auto* hint = new QLabel(page_text("Named messages for the Call with message composer. Selecting a preset there only "
                                      "fills the draft; nothing is sent from this page. Texts use the AMD character set: "
                                      "1 to 90 characters, uppercase letters, digits and basic punctuation."),
                            this);
    hint->setTextFormat(Qt::PlainText);
    hint->setWordWrap(true);
    column->addWidget(hint);

    mWarning = new QLabel(this);
    mWarning->setObjectName(QStringLiteral("amdPresetsWarning"));
    mWarning->setTextFormat(Qt::PlainText);
    mWarning->setWordWrap(true);
    mWarning->setVisible(false);
    column->addWidget(mWarning);

    mList = new QListWidget(this);
    mList->setObjectName(QStringLiteral("amdPresetsList"));
    mList->setSelectionMode(QAbstractItemView::SingleSelection);
    column->addWidget(mList);
    connect(mList, &QListWidget::currentRowChanged, this, &AmdPresetsPage::select_row);

    auto* form = new QFormLayout;
    mName = new QLineEdit(this);
    mName->setObjectName(QStringLiteral("amdPresetName"));
    // No widget length cap: a cap would silently truncate a paste. The text
    // is kept exactly as entered and the one shared validator judges it on
    // Apply, with its reason shown.
    mName->setPlaceholderText(page_text("Preset name"));
    form->addRow(page_text("Name"), mName);
    mText = new QLineEdit(this);
    mText->setObjectName(QStringLiteral("amdPresetText"));
    mText->setPlaceholderText(QStringLiteral("QTH GRID DN06"));
    form->addRow(page_text("Message"), mText);
    column->addLayout(form);
    // textChanged fires on programmatic loads too, so every load above runs
    // under mLoading; what remains here is the operator's own editing.
    connect(mName, &QLineEdit::textChanged, this, &AmdPresetsPage::edit_selected);
    connect(mText, &QLineEdit::textChanged, this, &AmdPresetsPage::edit_selected);

    auto* edit_buttons = new QHBoxLayout;
    mAdd = new QPushButton(page_text("Add"), this);
    mAdd->setObjectName(QStringLiteral("amdPresetsAdd"));
    mAdd->setAutoDefault(false);
    connect(mAdd, &QPushButton::clicked, this, &AmdPresetsPage::add_preset);
    edit_buttons->addWidget(mAdd);
    mRemove = new QPushButton(page_text("Delete"), this);
    mRemove->setObjectName(QStringLiteral("amdPresetsDelete"));
    mRemove->setAutoDefault(false);
    connect(mRemove, &QPushButton::clicked, this, &AmdPresetsPage::remove_preset);
    edit_buttons->addWidget(mRemove);
    edit_buttons->addStretch();
    column->addLayout(edit_buttons);

    mFeedback = new QLabel(this);
    mFeedback->setObjectName(QStringLiteral("amdPresetsFeedback"));
    mFeedback->setTextFormat(Qt::PlainText);
    mFeedback->setWordWrap(true);
    page_layout.footer->addWidget(mFeedback);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    auto* cancel = new QPushButton(page_text("Cancel"), this);
    cancel->setObjectName(QStringLiteral("amdPresetsCancel"));
    cancel->setAutoDefault(false);
    connect(cancel, &QPushButton::clicked, this, &AmdPresetsPage::cancel_draft);
    buttons->addWidget(cancel);
    mApplyButton = new QPushButton(page_text("Apply"), this);
    mApplyButton->setObjectName(QStringLiteral("amdPresetsApply"));
    mApplyButton->setAutoDefault(false);
    connect(mApplyButton, &QPushButton::clicked, this, &AmdPresetsPage::apply_draft);
    buttons->addWidget(mApplyButton);
    page_layout.footer->addLayout(buttons);
    column->addStretch();

    load({});
}

void AmdPresetsPage::open_draft(const AmdPresets& presets, std::string_view warning)
{
    mApplied = presets;
    load(presets);
    mFeedback->clear();
    mWarning->setText(QString::fromUtf8(warning.data(), static_cast<qsizetype>(warning.size())));
    mWarning->setVisible(!warning.empty());
}

void AmdPresetsPage::cancel_draft()
{
    load(mApplied);
    mFeedback->clear();
}

void AmdPresetsPage::load(const AmdPresets& presets)
{
    mLoading = true;
    mDraft = presets;
    {
        const QSignalBlocker block{mList};
        mList->clear();
        for (const auto& preset : mDraft)
        {
            mList->addItem(row_label(preset));
        }
        mList->setCurrentRow(mDraft.empty() ? -1 : 0);
    }
    mLoading = false;
    select_row(mList->currentRow());
}

void AmdPresetsPage::select_row(int row)
{
    // Loading the fields for the newly selected row is a refresh, not an edit.
    mLoading = true;
    const bool have = row >= 0 && static_cast<std::size_t>(row) < mDraft.size();
    mName->setText(have ? from_utf8(mDraft[static_cast<std::size_t>(row)].name) : QString{});
    mText->setText(have ? from_utf8(mDraft[static_cast<std::size_t>(row)].text) : QString{});
    // With no row selected there is nothing the fields could edit, so typing
    // there would be silently dropped; disabled is the honest state. Apply
    // stays available: applying an emptied list is the intentional way to
    // delete every preset.
    mName->setEnabled(have);
    mText->setEnabled(have);
    mLoading = false;
    update_actions();
}

void AmdPresetsPage::add_preset()
{
    if (mDraft.size() >= amd_preset_capacity)
    {
        mFeedback->setText(page_text("The preset list is full; delete one before adding another."));
        return;
    }
    mDraft.push_back({});
    {
        const QSignalBlocker block{mList};
        mList->addItem(QString{});
        mList->setCurrentRow(mList->count() - 1);
    }
    select_row(mList->currentRow());
    mFeedback->clear();
    mName->setFocus();
}

void AmdPresetsPage::remove_preset()
{
    const int row = mList->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= mDraft.size())
    {
        return;
    }
    mDraft.erase(mDraft.begin() + row);
    {
        const QSignalBlocker block{mList};
        delete mList->takeItem(row);
        mList->setCurrentRow(mDraft.empty() ? -1 : std::min(row, mList->count() - 1));
    }
    select_row(mList->currentRow());
    mFeedback->clear();
}

void AmdPresetsPage::edit_selected()
{
    const int row = mList->currentRow();
    if (mLoading || row < 0 || static_cast<std::size_t>(row) >= mDraft.size())
    {
        return;
    }
    auto& preset = mDraft[static_cast<std::size_t>(row)];
    // No silent case conversion or truncation: the text is kept exactly as
    // typed and the one shared validator judges it on Apply.
    preset.name = to_utf8(mName->text());
    preset.text = to_utf8(mText->text());
    mList->item(row)->setText(row_label(preset));
    update_actions();
}

void AmdPresetsPage::update_actions()
{
    mAdd->setEnabled(mDraft.size() < amd_preset_capacity);
    mRemove->setEnabled(mList->currentRow() >= 0);
    mApplyButton->setEnabled(static_cast<bool>(mApply));
}

void AmdPresetsPage::apply_draft()
{
    if (!mApply)
    {
        return;
    }
    // One validation, one reason: the same check the store runs, shown here
    // before anything is handed to the host.
    if (const auto validation = validate_amd_presets(mDraft); !validation.is_ok())
    {
        mFeedback->setText(QString::fromUtf8(validation.message));
        return;
    }
    const auto result = mApply(mDraft);
    if (result.applied)
    {
        mApplied = mDraft;
        mFeedback->setText(page_text("AMD presets saved."));
        // A restore warning from opening (a preserved malformed file) is
        // resolved once a good list is stored.
        mWarning->clear();
        mWarning->setVisible(false);
    }
    else
    {
        // The host's reason verbatim; the draft is kept for correction.
        mFeedback->setText(result.error.empty() ? page_text("The AMD presets were not applied.") : from_utf8(result.error));
    }
}

} // namespace modem_app::terminal
