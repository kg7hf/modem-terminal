/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "operator_contract.hpp"
#include "shared/station/contact_directory.hpp"

#include <QWidget>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace modem_app::terminal
{

// The saved-contacts page for the framework's single Settings tree, in the
// existing Settings style: everything edits an in-memory DRAFT copy; Apply
// hands the validated draft to the host's callback (which saves), Cancel
// restores the last opened or applied copy. Validation reasons - duplicate
// address, bad address, oversize label, full directory - show verbatim beside
// the editor and nothing is silently normalized, truncated or auto-called.
class ContactDirectoryPage final : public QWidget
{
public:
    explicit ContactDirectoryPage(std::function<SettingsResult(const ContactDirectory&)> apply, QWidget* parent = nullptr);

    // Reset the draft and the list from a copied saved directory; a nonempty
    // warning (for example a malformed file the host left untouched) shows
    // verbatim until the next open or successful apply.
    void open_draft(const ContactDirectory& saved, std::string_view warning = {});
    // Discards edits and restores the copy last opened or applied.
    void cancel_draft();
    // The heard-station entry point: prepares the EDITOR for the given
    // individual address. An address already in the draft is SELECTED, never
    // duplicated; a new one prefills the address field with an empty optional
    // label. Saving stays behind the explicit Add/Apply and the one shared
    // validation; other draft entries and Cancel semantics are untouched.
    void prefill_new_contact(std::string_view address);
    [[nodiscard]] const ContactDirectory& draft() const noexcept { return mDraft; }

private:
    void rebuild_list();
    void selection_changed();
    void add_contact();
    void update_contact();
    void delete_contact();
    void apply_draft();
    void show_error(std::string_view reason);
    [[nodiscard]] AleContact edited() const;
    // The DRAFT index behind the current filtered list row, never the row
    // itself: edit and delete always resolve the stable contact identity.
    [[nodiscard]] std::optional<std::size_t> selected_draft_index() const;

    std::function<SettingsResult(const ContactDirectory&)> mApply;
    ContactDirectory mOpened{};
    ContactDirectory mDraft{};
    // Search is DISPLAY state only: the draft is never filtered, Apply always
    // saves it whole, and nothing about the search persists anywhere.
    std::vector<std::size_t> mVisible{};
    std::optional<std::string> mSelectedAddress{};
    bool mRestoringSelection{};

    QLineEdit* mSearch{};
    QLabel* mNoMatch{};
    QListWidget* mList{};
    QLineEdit* mAddress{};
    QLineEdit* mLabel{};
    QPushButton* mAdd{};
    QPushButton* mUpdate{};
    QPushButton* mDelete{};
    QLabel* mError{};
    QLabel* mWarning{};
    QPushButton* mApplyButton{};
    QPushButton* mCancelButton{};
};

} // namespace modem_app::terminal
