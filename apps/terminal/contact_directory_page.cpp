/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "contact_directory_page.hpp"
#include "settings_page_layout.hpp"

#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] QString row_text(const AleContact& contact)
{
    return contact.label.empty() ? QString::fromUtf8(contact.address) : QString::fromUtf8(contact.address) + QStringLiteral(" — ") + QString::fromUtf8(contact.label);
}

// One draft with the candidate applied, so every edit is judged by the one
// shared directory rule and its exact reason - never a second validator.
[[nodiscard]] ::modem::common::Status judged(ContactDirectory draft, const AleContact& candidate, std::size_t replace_index)
{
    if (replace_index < draft.size())
    {
        draft[replace_index] = candidate;
    }
    else
    {
        draft.push_back(candidate);
    }
    return validate_contact_directory(draft);
}

} // namespace

ContactDirectoryPage::ContactDirectoryPage(std::function<SettingsResult(const ContactDirectory&)> apply, QWidget* parent) : QWidget(parent), mApply{std::move(apply)}
{
    SettingsPageLayout page_layout{this};
    auto* column = page_layout.content;
    column->setSpacing(4);

    mWarning = new QLabel(this);
    mWarning->setObjectName(QStringLiteral("contactWarning"));
    mWarning->setTextFormat(Qt::PlainText);
    mWarning->setWordWrap(true);
    mWarning->setVisible(false);
    column->addWidget(mWarning);

    mSearch = new QLineEdit(this);
    mSearch->setObjectName(QStringLiteral("contactSearch"));
    mSearch->setPlaceholderText(QStringLiteral("Search contacts"));
    column->addWidget(mSearch);
    connect(mSearch, &QLineEdit::textChanged, this, [this](const QString&) { rebuild_list(); });
    mNoMatch = new QLabel(QStringLiteral("No contacts match the search."), this);
    mNoMatch->setObjectName(QStringLiteral("contactSearchEmpty"));
    mNoMatch->setTextFormat(Qt::PlainText);
    mNoMatch->setVisible(false);
    column->addWidget(mNoMatch);

    mList = new QListWidget(this);
    mList->setObjectName(QStringLiteral("contactDirectoryList"));
    column->addWidget(mList, 1);
    connect(mList, &QListWidget::currentRowChanged, this, [this](int) { selection_changed(); });

    auto* fields = new QHBoxLayout;
    mAddress = new QLineEdit(this);
    mAddress->setObjectName(QStringLiteral("contactAddress"));
    mAddress->setPlaceholderText(QStringLiteral("ADDRESS (1-15 A-Z 0-9)"));
    fields->addWidget(mAddress);
    mLabel = new QLineEdit(this);
    mLabel->setObjectName(QStringLiteral("contactLabel"));
    mLabel->setPlaceholderText(QStringLiteral("Label (optional)"));
    fields->addWidget(mLabel, 1);
    column->addLayout(fields);

    auto* edit_row = new QHBoxLayout;
    mAdd = new QPushButton(QStringLiteral("Add"), this);
    mAdd->setObjectName(QStringLiteral("contactAdd"));
    connect(mAdd, &QPushButton::clicked, this, [this] { add_contact(); });
    edit_row->addWidget(mAdd);
    mUpdate = new QPushButton(QStringLiteral("Update"), this);
    mUpdate->setObjectName(QStringLiteral("contactUpdate"));
    connect(mUpdate, &QPushButton::clicked, this, [this] { update_contact(); });
    edit_row->addWidget(mUpdate);
    mDelete = new QPushButton(QStringLiteral("Delete"), this);
    mDelete->setObjectName(QStringLiteral("contactDelete"));
    connect(mDelete, &QPushButton::clicked, this, [this] { delete_contact(); });
    edit_row->addWidget(mDelete);
    edit_row->addStretch(1);
    column->addLayout(edit_row);

    mError = new QLabel(this);
    mError->setObjectName(QStringLiteral("contactError"));
    mError->setTextFormat(Qt::PlainText);
    mError->setWordWrap(true);
    mError->setVisible(false);
    page_layout.footer->addWidget(mError);

    auto* apply_row = new QHBoxLayout;
    apply_row->addStretch(1);
    mApplyButton = new QPushButton(QStringLiteral("Apply"), this);
    mApplyButton->setObjectName(QStringLiteral("contactApply"));
    connect(mApplyButton, &QPushButton::clicked, this, [this] { apply_draft(); });
    apply_row->addWidget(mApplyButton);
    mCancelButton = new QPushButton(QStringLiteral("Cancel"), this);
    mCancelButton->setObjectName(QStringLiteral("contactCancel"));
    connect(mCancelButton, &QPushButton::clicked, this, [this] { cancel_draft(); });
    apply_row->addWidget(mCancelButton);
    page_layout.footer->addLayout(apply_row);

    selection_changed();
}

void ContactDirectoryPage::open_draft(const ContactDirectory& saved, std::string_view warning)
{
    mOpened = saved;
    mDraft = saved;
    mSelectedAddress.reset();
    mWarning->setText(QString::fromUtf8(warning.data(), static_cast<qsizetype>(warning.size())));
    mWarning->setVisible(!warning.empty());
    show_error({});
    // Unsaved editor text is part of the discarded edit: it never survives a
    // fresh open or a cancel (a selected row refills the fields afterwards).
    mAddress->clear();
    mLabel->clear();
    rebuild_list();
}

void ContactDirectoryPage::cancel_draft()
{
    mDraft = mOpened;
    mSelectedAddress.reset();
    show_error({});
    mAddress->clear();
    mLabel->clear();
    rebuild_list();
}

void ContactDirectoryPage::prefill_new_contact(std::string_view address)
{
    const std::string wanted{address};
    show_error({});
    const auto existing = std::find_if(mDraft.begin(), mDraft.end(), [&](const AleContact& contact) { return contact.address == wanted; });
    if (existing != mDraft.end())
    {
        // Already a contact: select it rather than duplicating. The search is
        // display state only, so clearing it never touches the draft.
        mSelectedAddress = wanted;
        if (!mSearch->text().isEmpty())
        {
            mSearch->clear(); // rebuilds and restores the selection by identity
        }
        else
        {
            rebuild_list();
        }
        // The same-identity restoration path deliberately leaves a mid-edit
        // editor alone; this explicit action reloads the entry's values.
        mAddress->setText(QString::fromUtf8(existing->address));
        mLabel->setText(QString::fromUtf8(existing->label));
        return;
    }
    mSelectedAddress.reset();
    mList->setCurrentRow(-1);
    mAddress->setText(QString::fromUtf8(wanted.data(), static_cast<qsizetype>(wanted.size())));
    mLabel->clear();
    mLabel->setFocus();
}

void ContactDirectoryPage::rebuild_list()
{
    // The filter compares case-insensitively for DISPLAY only; the draft and
    // the transmitted address bytes are never altered by searching.
    const auto needle = mSearch != nullptr ? mSearch->text() : QString{};
    mVisible.clear();
    mList->clear();
    int restore = -1;
    for (std::size_t index = 0U; index < mDraft.size(); ++index)
    {
        const auto& contact = mDraft[index];
        const bool matches = needle.isEmpty() || QString::fromUtf8(contact.address).contains(needle, Qt::CaseInsensitive) || QString::fromUtf8(contact.label).contains(needle, Qt::CaseInsensitive);
        if (!matches)
        {
            continue;
        }
        if (mSelectedAddress && contact.address == *mSelectedAddress)
        {
            restore = static_cast<int>(mVisible.size());
        }
        mVisible.push_back(index);
        mList->addItem(row_text(contact));
    }
    mNoMatch->setVisible(!mDraft.empty() && mVisible.empty());
    // Programmatic SAME-identity restoration: the operator never changed what
    // is selected, so the editor - possibly mid-edit - is theirs and must not
    // be reloaded from the draft. The guard spans the restoring setCurrentRow
    // AND the explicit refresh below, since both reach selection_changed.
    mRestoringSelection = restore >= 0;
    if (restore >= 0)
    {
        mList->setCurrentRow(restore);
    }
    selection_changed();
    mRestoringSelection = false;
}

std::optional<std::size_t> ContactDirectoryPage::selected_draft_index() const
{
    const auto row = mList->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= mVisible.size())
    {
        return std::nullopt;
    }
    return mVisible[static_cast<std::size_t>(row)];
}

void ContactDirectoryPage::selection_changed()
{
    const auto index = selected_draft_index();
    mUpdate->setEnabled(index.has_value());
    mDelete->setEnabled(index.has_value());
    if (index)
    {
        // A real user selection drives the editor and the remembered
        // identity. A selection HIDDEN by the search leaves both as they
        // were, and a programmatic restoration of the SAME identity reloads
        // nothing either - unsaved editor text survives every search change.
        const auto& contact = mDraft[*index];
        if (mRestoringSelection && mSelectedAddress && contact.address == *mSelectedAddress)
        {
            return;
        }
        mSelectedAddress = contact.address;
        mAddress->setText(QString::fromUtf8(contact.address));
        mLabel->setText(QString::fromUtf8(contact.label));
    }
}

AleContact ContactDirectoryPage::edited() const
{
    // Exactly what the operator typed: validation judges it verbatim and the
    // reason shows; nothing is uppercased, trimmed or truncated silently.
    return {mAddress->text().toStdString(), mLabel->text().toStdString()};
}

void ContactDirectoryPage::add_contact()
{
    const auto candidate = edited();
    const auto valid = judged(mDraft, candidate, mDraft.size());
    if (!valid.is_ok())
    {
        show_error(valid.message);
        return;
    }
    mDraft.push_back(candidate);
    show_error({});
    rebuild_list();
}

void ContactDirectoryPage::update_contact()
{
    const auto index = selected_draft_index();
    if (!index)
    {
        return;
    }
    const auto candidate = edited();
    const auto valid = judged(mDraft, candidate, *index);
    if (!valid.is_ok())
    {
        show_error(valid.message);
        return;
    }
    mDraft[*index] = candidate;
    mSelectedAddress = candidate.address; // the identity follows the edit
    show_error({});
    rebuild_list();
}

void ContactDirectoryPage::delete_contact()
{
    const auto index = selected_draft_index();
    if (!index)
    {
        return;
    }
    mDraft.erase(mDraft.begin() + static_cast<std::ptrdiff_t>(*index));
    mSelectedAddress.reset();
    show_error({});
    rebuild_list();
}

void ContactDirectoryPage::apply_draft()
{
    const auto valid = validate_contact_directory(mDraft);
    if (!valid.is_ok())
    {
        show_error(valid.message);
        return;
    }
    if (!mApply)
    {
        show_error("Contact commands are not bound; Apply is unavailable.");
        return;
    }
    const auto result = mApply(mDraft);
    if (!result.applied)
    {
        // The draft is KEPT so nothing typed is lost; the host's reason shows.
        show_error(result.error.empty() ? "The contact directory was not applied." : result.error.c_str());
        return;
    }
    mOpened = mDraft;
    mWarning->setVisible(false);
    show_error({});
}

void ContactDirectoryPage::show_error(std::string_view reason)
{
    mError->setText(QString::fromUtf8(reason.data(), static_cast<qsizetype>(reason.size())));
    mError->setVisible(!reason.empty());
}

} // namespace modem_app::terminal
