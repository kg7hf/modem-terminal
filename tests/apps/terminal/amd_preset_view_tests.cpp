/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// F52: focused acceptance for the AMD preset editor page and the inline
// picker alone. The apply callback below is a TEST-ONLY recorder; no store,
// controller, link or window code is involved, and the proof here is that
// choosing a preset only hands text onward — nothing can send or start a
// call from these widgets.
#include "amd_preset_picker.hpp"
#include "amd_presets_page.hpp"

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>

#include <cstdio>
#include <string>
#include <vector>

namespace
{

using namespace modem_app::terminal;

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

std::string utf8(const QString& text)
{
    const auto bytes = text.toUtf8();
    return {bytes.constData(), static_cast<std::size_t>(bytes.size())};
}

int check_page()
{
    // TEST-ONLY recorder: every applied list, with a configurable answer.
    std::vector<AmdPresets> applied;
    SettingsResult next{true, {}};
    AmdPresetsPage page([&](const AmdPresets& presets)
                        {
                            applied.push_back(presets);
                            return next;
                        });
    auto* list = page.findChild<QListWidget*>(QStringLiteral("amdPresetsList"));
    auto* name = page.findChild<QLineEdit*>(QStringLiteral("amdPresetName"));
    auto* text = page.findChild<QLineEdit*>(QStringLiteral("amdPresetText"));
    auto* add = page.findChild<QPushButton*>(QStringLiteral("amdPresetsAdd"));
    auto* remove = page.findChild<QPushButton*>(QStringLiteral("amdPresetsDelete"));
    auto* apply = page.findChild<QPushButton*>(QStringLiteral("amdPresetsApply"));
    auto* cancel = page.findChild<QPushButton*>(QStringLiteral("amdPresetsCancel"));
    auto* warning = page.findChild<QLabel*>(QStringLiteral("amdPresetsWarning"));
    auto* feedback = page.findChild<QLabel*>(QStringLiteral("amdPresetsFeedback"));
    if (list == nullptr || name == nullptr || text == nullptr || add == nullptr || remove == nullptr || apply == nullptr ||
        cancel == nullptr || warning == nullptr || feedback == nullptr)
    {
        return fail("page children missing");
    }

    // A fresh empty page has nothing the fields could edit: they are
    // disabled so typed text is never silently dropped; Apply stays alive.
    if (name->isEnabled() || text->isEnabled() || !apply->isEnabled())
    {
        return fail("an empty page did not disable the edit fields");
    }

    // Opening shows the stored presets and the host's restore warning.
    const AmdPresets stored{{"CQ", "CQ CQ DE KG7HF"}, {"Grid", "QTH GRID DN06"}};
    page.open_draft(stored, "the AMD presets file is malformed; it was preserved unchanged");
    if (list->count() != 2 || utf8(list->item(0)->text()) != "CQ" || !warning->isVisibleTo(&page) || applied.size() != 0U)
    {
        return fail("open_draft did not load the stored presets without applying");
    }

    // Editing the selected row and applying hands the host the edited list.
    list->setCurrentRow(1);
    text->setText(QStringLiteral("QTH GRID DN06 PWR 100W"));
    apply->click();
    if (applied.size() != 1U || applied[0].size() != 2U || applied[0][1].text != "QTH GRID DN06 PWR 100W" || applied[0][0] != stored[0])
    {
        return fail("apply did not hand the edited draft to the host");
    }
    // A successful apply resolves the restore warning; nothing fabricated,
    // the host said applied.
    if (warning->isVisibleTo(&page) || feedback->text().isEmpty())
    {
        return fail("a successful apply did not clear the warning and confirm");
    }

    // A refused apply shows the host's reason verbatim and keeps the draft.
    next = {false, "the station is sending; try again at idle"};
    name->setText(QStringLiteral("Grid square"));
    apply->click();
    if (applied.size() != 2U || utf8(feedback->text()) != "the station is sending; try again at idle")
    {
        return fail("a refused apply did not show the host reason");
    }
    next = {true, {}};
    apply->click();
    if (applied.size() != 3U || applied[2][1].name != "Grid square")
    {
        return fail("the refused draft was not kept for correction");
    }

    // An invalid draft never reaches the host: the one shared validator's
    // reason is shown instead. A long paste is kept exactly, not truncated.
    const std::string pasted(91U, 'M');
    text->setText(QString::fromUtf8(pasted.data(), static_cast<qsizetype>(pasted.size())));
    if (utf8(text->text()) != pasted)
    {
        return fail("a pasted text was truncated by the widget");
    }
    apply->click();
    if (applied.size() != 3U || feedback->text().isEmpty())
    {
        return fail("an invalid draft reached the host or showed no reason");
    }

    // Cancel restores the list last applied, edits discarded.
    cancel->click();
    if (utf8(text->text()) != "CQ CQ DE KG7HF" || list->currentRow() != 0)
    {
        return fail("cancel did not restore the applied presets");
    }

    // Add and delete; deleting the last preset applies as an EMPTY list, so
    // the host persists the deletion (an empty list, not a no-op).
    add->click();
    if (!name->isEnabled() || !text->isEnabled())
    {
        return fail("add did not enable the edit fields");
    }
    name->setText(QStringLiteral("Third"));
    text->setText(QStringLiteral("THIRD TEXT"));
    if (list->count() != 3 || utf8(list->item(2)->text()) != "Third")
    {
        return fail("add did not append an editable preset");
    }
    while (list->count() > 0)
    {
        remove->click();
    }
    if (name->isEnabled() || text->isEnabled() || !apply->isEnabled())
    {
        return fail("deleting every preset did not disable the edit fields");
    }
    apply->click();
    if (applied.size() != 4U || !applied[3].empty())
    {
        return fail("deleting every preset did not apply an empty list");
    }
    return 0;
}

int check_picker()
{
    // The picker only fills: the proof is that the ONLY thing it can do is
    // call this recorder with a copied text, and only on user activation.
    std::vector<std::string> filled;
    AmdPresetPicker picker([&](std::string text) { filled.push_back(std::move(text)); });
    if (picker.count() != 1 || picker.isEnabled())
    {
        return fail("an empty picker is not a disabled placeholder");
    }

    // A programmatic list refresh never fires the callback.
    const AmdPresets presets{{"CQ", "CQ CQ DE KG7HF"}, {"Grid", "QTH GRID DN06 PWR 100W"}};
    picker.set_presets(presets);
    picker.set_presets(presets);
    if (!filled.empty() || picker.count() != 3 || picker.currentIndex() != 0 || !picker.isEnabled())
    {
        return fail("a list refresh fired the callback or lost the placeholder");
    }
    if (utf8(picker.itemText(1)) != "CQ" || utf8(picker.itemText(2)) != "Grid")
    {
        return fail("items are not labelled with the preset names");
    }

    // The operator's own activation hands over the exact text (spaces and
    // digits preserved) and returns the combo to the placeholder, so the
    // same preset can be inserted twice in a row.
    Q_EMIT picker.activated(2);
    Q_EMIT picker.activated(2);
    if (filled.size() != 2U || filled[0] != "QTH GRID DN06 PWR 100W" || filled[1] != filled[0] || picker.currentIndex() != 0)
    {
        return fail("activation did not hand over the exact copied text");
    }

    // Activating the placeholder is not a preset.
    Q_EMIT picker.activated(0);
    if (filled.size() != 2U)
    {
        return fail("the placeholder fired the callback");
    }

    // Shrinking the list keeps the placeholder current and fires nothing.
    picker.set_presets({});
    if (filled.size() != 2U || picker.count() != 1 || picker.isEnabled())
    {
        return fail("clearing the presets fired the callback");
    }
    return 0;
}

int check_all()
{
    if (const int page = check_page(); page != 0)
    {
        return page;
    }
    return check_picker();
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    int result = 1;
    QTimer::singleShot(0, &app,
                       [&app, &result]
                       {
                           result = check_all();
                           app.exit(result);
                       });
    static_cast<void>(app.exec());
    return result;
}
