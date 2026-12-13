/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// F03 focused Qt checks: the contact editor edits a DRAFT with visible,
// verbatim validation reasons and Apply/Cancel semantics, and the inline
// picker only ever hands the host a copied address on the user's own
// activation - a programmatic refresh fires nothing and nothing here calls,
// tunes or saves by itself.
#include "contact_directory_page.hpp"
#include "contact_picker.hpp"

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMetaObject>
#include <QPushButton>
#include <QTimer>

#include <cstdio>
#include <string>
#include <vector>

namespace
{

using modem_app::terminal::AleContact;
using modem_app::terminal::ContactDirectory;
using modem_app::terminal::ContactDirectoryPage;
using modem_app::terminal::ContactPicker;
using modem_app::terminal::SettingsResult;

int fail(const char* message)
{
    std::fprintf(stderr, "FAIL: %s\n", message);
    return 1;
}

int check_editor()
{
    std::vector<ContactDirectory> applied{};
    SettingsResult next{true, {}};
    ContactDirectoryPage page(
        [&applied, &next](const ContactDirectory& draft)
        {
            applied.push_back(draft);
            return next;
        });

    auto* list = page.findChild<QListWidget*>(QStringLiteral("contactDirectoryList"));
    auto* address = page.findChild<QLineEdit*>(QStringLiteral("contactAddress"));
    auto* label = page.findChild<QLineEdit*>(QStringLiteral("contactLabel"));
    auto* add = page.findChild<QPushButton*>(QStringLiteral("contactAdd"));
    auto* update = page.findChild<QPushButton*>(QStringLiteral("contactUpdate"));
    auto* remove = page.findChild<QPushButton*>(QStringLiteral("contactDelete"));
    auto* error = page.findChild<QLabel*>(QStringLiteral("contactError"));
    auto* warning = page.findChild<QLabel*>(QStringLiteral("contactWarning"));
    auto* apply = page.findChild<QPushButton*>(QStringLiteral("contactApply"));
    auto* cancel = page.findChild<QPushButton*>(QStringLiteral("contactCancel"));
    if (!list || !address || !label || !add || !update || !remove || !error || !warning || !apply || !cancel)
    {
        return fail("Contact editor widgets were not found by object name.");
    }

    const ContactDirectory saved{{"BRAVO", "Second rig"}, {"NORTH", ""}};
    page.open_draft(saved, "The saved file was malformed and left untouched.");
    if (list->count() != 2 || !warning->isVisibleTo(&page) || !warning->text().contains(QStringLiteral("left untouched")))
    {
        return fail("open_draft did not render the saved copy and the verbatim warning.");
    }

    // A duplicate shows its reason verbatim and changes nothing.
    address->setText(QStringLiteral("BRAVO"));
    label->setText(QStringLiteral("dup"));
    add->click();
    if (list->count() != 2 || !error->isVisibleTo(&page) || !error->text().contains(QStringLiteral("unique")))
    {
        return fail("A duplicate address was not rejected visibly.");
    }

    // Lowercase is invalid as typed: no silent normalization to uppercase.
    address->setText(QStringLiteral("bravo2"));
    add->click();
    if (list->count() != 2 || !error->text().contains(QStringLiteral("uppercase")))
    {
        return fail("An invalid address was normalized or accepted silently.");
    }

    // A valid add lands in the draft and clears the reason.
    address->setText(QStringLiteral("K7ABC"));
    label->setText(QStringLiteral("Club"));
    add->click();
    if (list->count() != 3 || error->isVisibleTo(&page) || page.draft().size() != 3U)
    {
        return fail("A valid contact did not join the draft.");
    }

    // Edit the selected row; delete another; all on the draft only.
    list->setCurrentRow(1);
    label->setText(QStringLiteral("Home"));
    update->click();
    if (page.draft()[1] != AleContact{"NORTH", "Home"})
    {
        return fail("Updating the selected contact did not take.");
    }
    list->setCurrentRow(0);
    remove->click();
    if (list->count() != 2 || page.draft().front().address != "NORTH")
    {
        return fail("Deleting the selected contact did not take.");
    }
    if (!applied.empty())
    {
        return fail("Editing the draft reached the host before Apply.");
    }

    // Cancel restores the opened copy exactly, stale editor text included:
    // what was typed but never added really disappears.
    address->setText(QStringLiteral("TYPEDNOTADDED"));
    label->setText(QStringLiteral("stale"));
    list->setCurrentRow(-1);
    cancel->click();
    if (page.draft() != saved || list->count() != 2 || !address->text().isEmpty() || !label->text().isEmpty())
    {
        return fail("Cancel did not restore the opened copy and clear stale editor text.");
    }

    // Apply hands the exact validated draft to the callback; a callback
    // failure keeps the draft and shows the host's reason verbatim.
    address->setText(QStringLiteral("K7ABC"));
    label->setText(QStringLiteral("Club"));
    add->click();
    next = {false, "The disk is read-only."};
    apply->click();
    if (applied.size() != 1U || applied.front().size() != 3U || !error->text().contains(QStringLiteral("read-only")) || page.draft().size() != 3U)
    {
        return fail("A failed apply lost the draft or hid the host's reason.");
    }
    next = {true, {}};
    apply->click();
    if (applied.size() != 2U || error->isVisibleTo(&page) || warning->isVisibleTo(&page))
    {
        return fail("A successful apply did not clear the reason and warning.");
    }
    cancel->click();
    if (page.draft().size() != 3U)
    {
        return fail("Cancel after a successful apply fell behind the applied copy.");
    }
    return 0;
}

// Search filters the DISPLAY only: edits and deletes resolve the stable
// contact behind the filtered row, Apply saves the whole draft with hidden
// contacts intact, a hidden selection disables actions without touching the
// typed editor text, and clearing the search restores everything.
int check_search()
{
    std::vector<ContactDirectory> applied{};
    SettingsResult next{true, {}};
    ContactDirectoryPage page(
        [&applied, &next](const ContactDirectory& draft)
        {
            applied.push_back(draft);
            return next;
        });

    auto* search = page.findChild<QLineEdit*>(QStringLiteral("contactSearch"));
    auto* no_match = page.findChild<QLabel*>(QStringLiteral("contactSearchEmpty"));
    auto* list = page.findChild<QListWidget*>(QStringLiteral("contactDirectoryList"));
    auto* address = page.findChild<QLineEdit*>(QStringLiteral("contactAddress"));
    auto* label = page.findChild<QLineEdit*>(QStringLiteral("contactLabel"));
    auto* update = page.findChild<QPushButton*>(QStringLiteral("contactUpdate"));
    auto* remove = page.findChild<QPushButton*>(QStringLiteral("contactDelete"));
    auto* apply = page.findChild<QPushButton*>(QStringLiteral("contactApply"));
    if (!search || !no_match || !list || !address || !label || !update || !remove || !apply)
    {
        return fail("Search widgets were not found by object name.");
    }

    const ContactDirectory saved{{"BRAVO", "Second rig"}, {"NORTH", "Home"}, {"K7ABC", "Club bravo"}};
    page.open_draft(saved);

    // Case-insensitive, address OR label: "bravo" matches BRAVO (address)
    // and K7ABC (label), never NORTH - and the draft stays whole.
    search->setText(QStringLiteral("bravo"));
    if (list->count() != 2 || no_match->isVisibleTo(&page) || page.draft().size() != 3U)
    {
        return fail("The search filtered the draft instead of the display.");
    }

    // Editing through the FILTERED view changes the real K7ABC entry, not a
    // positional neighbor (row 1 of the filter is draft index 2).
    list->setCurrentRow(1);
    label->setText(QStringLiteral("Clubhouse"));
    update->click();
    if (page.draft()[2] != AleContact{"K7ABC", "Clubhouse"} || page.draft()[1] != AleContact{"NORTH", "Home"})
    {
        return fail("A filtered edit retargeted the wrong contact.");
    }

    // Narrow the search until the selection is hidden: actions disable, and
    // the typed editor text stays exactly as typed - nothing retargets.
    address->setText(QStringLiteral("TYPEDDRAFT"));
    label->setText(QStringLiteral("typed label"));
    search->setText(QStringLiteral("north"));
    if (list->count() != 1 || update->isEnabled() || remove->isEnabled() || address->text() != QStringLiteral("TYPEDDRAFT") || label->text() != QStringLiteral("typed label"))
    {
        return fail("Hiding the selection cleared typed text or kept actions armed.");
    }

    // Apply with the filter active saves the ENTIRE draft, hidden included.
    apply->click();
    if (applied.size() != 1U || applied.front().size() != 3U || applied.front()[2].label != "Clubhouse")
    {
        return fail("Apply under a filter dropped hidden contacts.");
    }

    // Deleting through the filtered view removes the real NORTH entry.
    list->setCurrentRow(0);
    remove->click();
    if (page.draft().size() != 2U || page.draft()[0].address != "BRAVO" || page.draft()[1].address != "K7ABC")
    {
        return fail("A filtered delete removed the wrong contact.");
    }

    // No match is said out loud; clearing the search restores the full list.
    search->setText(QStringLiteral("zzz nothing"));
    if (list->count() != 0 || !no_match->isVisibleTo(&page))
    {
        return fail("An empty match was not stated visibly.");
    }
    search->clear();
    if (list->count() != 2 || no_match->isVisibleTo(&page))
    {
        return fail("Clearing the search did not restore the full list.");
    }

    // A mid-edit survives EVERY search change: select BRAVO, type an unsaved
    // label, then (a) a search that keeps it visible restores the same
    // selection WITHOUT reloading the editor, (b) hiding it leaves the text,
    // (c) clearing the filter restores selection and the text still stands,
    // and Update then lands the typed edit on the same contact.
    list->setCurrentRow(0); // BRAVO
    label->setText(QStringLiteral("unsaved label"));
    search->setText(QStringLiteral("bra")); // still matches BRAVO
    if (list->currentRow() != 0 || !update->isEnabled() || label->text() != QStringLiteral("unsaved label"))
    {
        return fail("A same-identity restoration reloaded the mid-edit editor.");
    }
    search->setText(QStringLiteral("k7"));
    if (update->isEnabled() || label->text() != QStringLiteral("unsaved label"))
    {
        return fail("Hiding the selection cleared the mid-edit text.");
    }
    search->clear();
    if (list->currentRow() < 0 || !update->isEnabled() || label->text() != QStringLiteral("unsaved label") || address->text() != QStringLiteral("BRAVO"))
    {
        return fail("Clearing the filter lost the restored selection or the mid-edit.");
    }
    update->click();
    if (page.draft()[0] != AleContact{"BRAVO", "unsaved label"})
    {
        return fail("The surviving mid-edit did not land on the same contact.");
    }
    return 0;
}

int check_prefill()
{
    std::vector<ContactDirectory> applied{};
    SettingsResult next{true, {}};
    ContactDirectoryPage page(
        [&applied, &next](const ContactDirectory& draft)
        {
            applied.push_back(draft);
            return next;
        });
    auto* search = page.findChild<QLineEdit*>(QStringLiteral("contactSearch"));
    auto* list = page.findChild<QListWidget*>(QStringLiteral("contactDirectoryList"));
    auto* address = page.findChild<QLineEdit*>(QStringLiteral("contactAddress"));
    auto* label = page.findChild<QLineEdit*>(QStringLiteral("contactLabel"));
    auto* add = page.findChild<QPushButton*>(QStringLiteral("contactAdd"));
    auto* apply = page.findChild<QPushButton*>(QStringLiteral("contactApply"));
    auto* cancel = page.findChild<QPushButton*>(QStringLiteral("contactCancel"));
    auto* error = page.findChild<QLabel*>(QStringLiteral("contactError"));
    if (!search || !list || !address || !label || !add || !apply || !cancel || !error)
    {
        return fail("Contact prefill widgets were not found by object name.");
    }

    page.open_draft({{"AAA111", "Anna"}, {"BBB222", ""}});

    // A NEW address prefills the editor only: nothing is added or applied.
    page.prefill_new_contact("CCC333");
    if (address->text() != QStringLiteral("CCC333") || !label->text().isEmpty() || page.draft().size() != 2U || !applied.empty())
    {
        return fail("Prefilling a new station changed more than the editor.");
    }
    if (list->currentRow() >= 0)
    {
        return fail("Prefilling a new station kept an unrelated selection.");
    }
    // Cancel discards the prefill and preserves the saved directory.
    cancel->click();
    if (!address->text().isEmpty() || page.draft().size() != 2U || !applied.empty())
    {
        return fail("Cancel after a prefill did not preserve the saved directory.");
    }
    // The explicit Add + Apply path saves it, with the page's own validation.
    page.prefill_new_contact("CCC333");
    label->setText(QStringLiteral("Heard station"));
    add->click();
    apply->click();
    if (applied.size() != 1U || applied.front().size() != 3U || applied.front().back() != AleContact{"CCC333", "Heard station"})
    {
        return fail("The prefilled station did not save through Add and Apply.");
    }
    // An EXISTING address selects that entry rather than duplicating, even
    // when the search would hide it.
    search->setText(QStringLiteral("zzz"));
    page.prefill_new_contact("AAA111");
    if (!search->text().isEmpty() || list->currentRow() < 0 || address->text() != QStringLiteral("AAA111") || label->text() != QStringLiteral("Anna"))
    {
        return fail("Prefilling an existing contact did not select it.");
    }
    add->click(); // the duplicate is judged by the one shared rule and shows verbatim
    if (page.draft().size() != 3U || !error->isVisibleTo(&page))
    {
        return fail("A duplicate add after prefill was not refused with a visible reason.");
    }
    // A failing host apply keeps the draft and shows the reason verbatim.
    page.prefill_new_contact("DDD444");
    add->click();
    next = SettingsResult{false, "disk unavailable"};
    apply->click();
    if (applied.size() != 2U || !error->isVisibleTo(&page) || error->text() != QStringLiteral("disk unavailable") || page.draft().size() != 4U)
    {
        return fail("A failing apply after prefill lost the draft or its reason.");
    }
    return 0;
}

int check_picker()
{
    std::vector<std::string> picked{};
    ContactPicker picker([&picked](std::string address) { picked.push_back(std::move(address)); });

    const ContactDirectory contacts{{"BRAVO", "Second rig"}, {"NORTH", ""}};
    picker.set_contacts(contacts);
    picker.set_contacts(contacts); // refreshes and placeholder resets fire nothing
    picker.setCurrentIndex(2);
    picker.setCurrentIndex(0);
    if (!picked.empty())
    {
        return fail("A programmatic refresh or index change invoked the pick callback.");
    }
    if (picker.count() != 3 || !picker.itemText(1).contains(QStringLiteral("BRAVO")) || !picker.itemText(1).contains(QStringLiteral("Second rig")) || picker.itemText(2) != QStringLiteral("NORTH"))
    {
        return fail("Picker rows do not show the label beside the actual address.");
    }

    // The user's own activation hands over the COPIED address and nothing else.
    QMetaObject::invokeMethod(&picker, "activated", Q_ARG(int, 1));
    if (picked.size() != 1U || picked.front() != "BRAVO" || picker.currentIndex() != 0)
    {
        return fail("User activation did not yield exactly the picked address.");
    }
    QMetaObject::invokeMethod(&picker, "activated", Q_ARG(int, 0)); // the placeholder picks nothing
    if (picked.size() != 1U)
    {
        return fail("Activating the placeholder invoked the pick callback.");
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    int result = 1;
    QTimer::singleShot(0,
                       [&app, &result]
                       {
                           result = check_editor();
                           if (result == 0)
                           {
                               result = check_search();
                           }
                           if (result == 0)
                           {
                               result = check_prefill();
                           }
                           if (result == 0)
                           {
                               result = check_picker();
                           }
                           app.exit(result);
                       });
    static_cast<void>(app.exec());
    return result;
}
