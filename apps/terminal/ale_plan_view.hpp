/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ale_station_panel_contract.hpp"
#include "frequency_text.hpp"
#include "settings_page_layout.hpp"

#include <QAbstractItemDelegate>
#include <QCheckBox>
#include <QComboBox>
#include <QInputDialog>
#include <QSignalBlocker>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <optional>

namespace modem_app::terminal
{

namespace ale_plan_style
{
// The page paints its own light panel like every Settings page: the hosting
// dialog hard-sets navy ink, so without an explicit background a dark OS
// palette renders dark-on-dark (Paul's Audio contrast bug). Scoped here only.
inline constexpr auto kStyle = R"(
    #alePlanPage { background-color: #f3f6f8; color: #142b40; }
    #alePlanPage QLabel, #alePlanPage QCheckBox { color: #142b40; }
    #alePlanPage QTableWidget {
        background-color: #ffffff;
        color: #142b40;
        border: 1px solid #d4dee7;
        selection-background-color: #e0f1ee;
        selection-color: #005952;
    }
    #alePlanPage QHeaderView::section { background-color: #eef2f5; color: #142b40; border: 1px solid #d4dee7; padding: 4px; }
    #alePlanPage QSpinBox, #alePlanPage QComboBox, #alePlanPage QLineEdit {
        background-color: #ffffff;
        color: #142b40;
        border: 1px solid #d4dee7;
        padding: 2px 6px;
    }
    #alePlanPage QComboBox QAbstractItemView {
        background-color: #ffffff;
        color: #142b40;
        selection-background-color: #e0f1ee;
        selection-color: #005952;
    }
    #alePlanPage QSpinBox:disabled, #alePlanPage QComboBox:disabled, #alePlanPage QLineEdit:disabled { background-color: #eef2f5; color: #8ba0b2; }
    #alePlanPage QPushButton {
        background-color: #ffffff;
        color: #142b40;
        border: 1px solid #b8c9d6;
        border-radius: 4px;
        padding: 4px 10px;
    }
    #alePlanPage QPushButton:disabled { background-color: #e9eef2; color: #687c8c; border-color: #d4dee7; }
)";
} // namespace ale_plan_style

// The Settings ALE channel-plan editor (frozen ale_station_panel_contract):
// shared channel catalog with named, ordered scan groups. Pure configuration:
// Apply hands the edited StationPlanDraft to configure_channels and NOTHING
// else — it never transmits, scans or claims completion; admission feedback
// says submitted, and the live plan shows on the operator page. Selectable
// state and Apply availability come only from the copied snapshot. Without
// bound commands every control is disabled with the reason shown. Header-only
// so it mounts without a build change; the hosting dialog is Sol's.
class AlePlanView final : public QWidget
{
public:
    explicit AlePlanView(QWidget* parent = nullptr) : AlePlanView(nullptr, parent) {}
    explicit AlePlanView(StationPanelCommands& commands, QWidget* parent = nullptr) : AlePlanView(&commands, parent) {}

    void await_plan()
    {
        setEnabled(false);
        update_persistence({}, {StationPlanPhase::unavailable, "Loading saved channel plan..."});
    }

    // Reset the editor from a copied snapshot's plan and Apply availability.
    void open_plan(const StationPlanDraft& plan, const StationActionState& configure_state)
    {
        setEnabled(true);
        mOpened = plan;
        mConfigureState = configure_state;
        mChannels.clear();
        for (const auto& channel : plan.channels)
        {
            mChannels.push_back({channel.id, from_utf8(channel.name), channel.frequency_hz != 0U ? format_megahertz(channel.frequency_hz) : QString{}, channel.transmit_allowed});
        }
        mGroups = plan.groups;
        mSelectedGroup = plan.selected_group_id;
        mParkVfoB->setChecked(plan.parked_vfo_b_hz.has_value());
        mParkFrequency->setText(plan.parked_vfo_b_hz ? format_megahertz(*plan.parked_vfo_b_hz) : QString{});
        mParkFrequency->setEnabled(plan.parked_vfo_b_hz.has_value());
        render_groups();
        render_channels();
        mAwaitingSave = false;
        mSaveFailureContext = false;
        mSuppressPersistence = false;
        mFeedback->setVisible(false);
        refresh_apply();
        refresh_move_buttons();
    }

    // Availability-only refresh: eligibility can change while the page stays
    // open, and updating it must never rebuild or lose the edited draft.
    void set_configure_state(const StationActionState& configure_state)
    {
        mConfigureState = configure_state;
        refresh_apply();
    }

    void update_persistence(const StationPlanDraft& confirmed, const StationPlanPersistence& status)
    {
        if (status.phase == StationPlanPhase::saved || status.phase == StationPlanPhase::applied)
        {
            mOpened = confirmed;
            mSaveFailureContext = false;
        }
        // A local refusal belongs to the current draft. Repeated snapshots of
        // the prior save must not put "saved" beside that newer error.
        if (mSuppressPersistence)
        {
            return;
        }
        if (mAwaitingSave && (status.phase == StationPlanPhase::saved || status.phase == StationPlanPhase::applied || status.phase == StationPlanPhase::failed))
        {
            mAwaitingSave = false;
            mFeedback->hide();
        }
        const bool failed = status.phase == StationPlanPhase::failed;
        const auto detail = from_utf8(status.detail);
        mPersistence->setText(failed && mSaveFailureContext ? save_failure_text(detail) : detail);
        mPersistence->setStyleSheet(failed ? QStringLiteral("color: #a12622; font-weight: 600;") : QString{});
        mPersistence->setVisible(failed || !status.detail.empty());
    }

private:
    AlePlanView(StationPanelCommands* commands, QWidget* parent) : QWidget(parent), mCommands(commands)
    {
        setObjectName(QStringLiteral("alePlanPage"));
        setAttribute(Qt::WA_StyledBackground, true);
        setStyleSheet(QString::fromLatin1(ale_plan_style::kStyle));

        SettingsPageLayout page_layout{this};
        auto* column = page_layout.content;
        column->setContentsMargins(16, 16, 16, 12);
        column->setSpacing(8);

        auto* note = new QLabel(text("Choose the group to use after Apply. Scan includes a shared channel in this group; deleting a channel removes it from every group. Apply never starts a scan or changes global TX permission. Enter MHz such as 7.102, with up to six decimal places."), this);
        note->setObjectName(QStringLiteral("alePlanNote"));
        note->setWordWrap(true);
        column->addWidget(note);

        auto* group_label = new QLabel(text("Network / scan group"), this);
        column->addWidget(group_label);
        mGroup = new QComboBox(this);
        mGroup->setObjectName(QStringLiteral("alePlanGroup"));
        mGroup->setMinimumContentsLength(12);
        mGroup->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        column->addWidget(mGroup);
        group_label->setBuddy(mGroup);
        connect(mGroup, &QComboBox::currentIndexChanged, this, [this](int)
        {
            remember_edits();
            mSelectedGroup = utf8(mGroup->currentData().toString());
            render_channels();
        });
        auto* group_buttons = new QHBoxLayout;
        auto* add_group = new QPushButton(text("Add"), this);
        add_group->setObjectName(QStringLiteral("alePlanAddGroup"));
        add_group->setToolTip(text("Add a network / scan group"));
        connect(add_group, &QPushButton::clicked, this, [this] { edit_group_name(true); });
        group_buttons->addWidget(add_group);
        mRenameGroup = new QPushButton(text("Rename"), this);
        mRenameGroup->setObjectName(QStringLiteral("alePlanRenameGroup"));
        connect(mRenameGroup, &QPushButton::clicked, this, [this] { edit_group_name(false); });
        group_buttons->addWidget(mRenameGroup);
        mRemoveGroup = new QPushButton(text("Remove"), this);
        mRemoveGroup->setObjectName(QStringLiteral("alePlanRemoveGroup"));
        mRemoveGroup->setToolTip(text("Remove this group; keep its shared channels"));
        connect(mRemoveGroup, &QPushButton::clicked, this, [this]
        {
            remember_edits();
            std::erase_if(mGroups, [this](const auto& group) { return group.id == mSelectedGroup; });
            mSelectedGroup.clear();
            render_groups();
            render_channels();
        });
        group_buttons->addWidget(mRemoveGroup);
        group_buttons->addStretch();
        column->addLayout(group_buttons);

        mTable = new QTableWidget(0, 4, this);
        mTable->setObjectName(QStringLiteral("alePlanTable"));
        mTable->setHorizontalHeaderLabels({text("Channel name"), text("Frequency (MHz)"), text("Scan"), text("TX")});
        mTable->verticalHeader()->setVisible(false);
        mTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        mTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        mTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        mTable->setSelectionMode(QAbstractItemView::SingleSelection);
        mTable->horizontalHeaderItem(2)->setToolTip(text("Member of the selected scan group"));
        mTable->horizontalHeaderItem(3)->setToolTip(text("Allow this channel to transmit when group TX and Enable TX permit it"));
        column->addWidget(mTable, 1);
        connect(mTable, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item)
        {
            if (!mRendering && item->column() == 1 && mTable->item(item->row(), 0)->text().trimmed().isEmpty())
            {
                const auto frequency = utf8(item->text().trimmed());
                if (parse_megahertz(frequency))
                {
                    mTable->item(item->row(), 0)->setText(item->text().trimmed() + text(" MHz"));
                }
            }
            if (!mRendering)
            {
                refresh_move_buttons();
            }
        });

        auto* row_buttons = new QHBoxLayout;
        mAddRow = new QPushButton(text("Add channel"), this);
        mAddRow->setObjectName(QStringLiteral("alePlanAddRow"));
        connect(mAddRow, &QPushButton::clicked, this, [this]
        {
            if (mTable->rowCount() >= static_cast<int>(station_channel_capacity))
            {
                show_feedback(text("The plan holds at most %1 channels.").arg(station_channel_capacity));
                return;
            }
            remember_edits();
            const auto id = next_id("ch", mChannels);
            mChannels.push_back({id, {}, {}, false});
            if (auto* group = selected_group())
            {
                group->channel_ids.push_back(id);
            }
            render_channels();
        });
        row_buttons->addWidget(mAddRow);
        // Short labels: at the 580 DIP minimum Settings window the page
        // keeps ~347 DIP, which "Remove selected" alone nearly consumed.
        mRemoveRow = new QPushButton(text("Delete channel"), this);
        mRemoveRow->setObjectName(QStringLiteral("alePlanRemoveRow"));
        mRemoveRow->setToolTip(text("Delete the selected channel from the catalog and all groups"));
        connect(mRemoveRow, &QPushButton::clicked, this, [this]
        {
            const auto row = mTable->currentRow();
            if (row >= 0)
            {
                remember_edits();
                const auto id = utf8(mTable->item(row, 0)->data(Qt::UserRole).toString());
                std::erase_if(mChannels, [&id](const auto& channel) { return channel.id == id; });
                for (auto& group : mGroups)
                {
                    std::erase(group.channel_ids, id);
                }
                render_channels();
            }
            refresh_move_buttons();
        });
        row_buttons->addWidget(mRemoveRow);
        row_buttons->addStretch();
        column->addLayout(row_buttons);

        // The move pair gets its own short row: in the 580 DIP minimum
        // Settings window the content keeps only ~390 DIP after the
        // navigation, and four buttons on one line do not fit it.
        // Scan order is the row order the operator chose: moves reorder the
        // draft only and never touch the station (no scan, tune or arm);
        // only Apply submits, through the one existing configure command.
        auto* move_buttons = new QHBoxLayout;
        mMoveUp = new QPushButton(text("Move up"), this);
        mMoveUp->setObjectName(QStringLiteral("alePlanMoveUp"));
        connect(mMoveUp, &QPushButton::clicked, this, [this] { move_selected(-1); });
        move_buttons->addWidget(mMoveUp);
        mMoveDown = new QPushButton(text("Move down"), this);
        mMoveDown->setObjectName(QStringLiteral("alePlanMoveDown"));
        connect(mMoveDown, &QPushButton::clicked, this, [this] { move_selected(+1); });
        move_buttons->addWidget(mMoveDown);
        connect(mTable, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) { refresh_move_buttons(); });
        move_buttons->addStretch();
        column->addLayout(move_buttons);

        // The dwell sits on its own row: inside the Settings dialog the page
        // gets roughly 390 DIP of content width, and four buttons plus the
        // dwell on one line would clip there.
        auto* dwell_row = new QHBoxLayout;
        auto* dwell_label = new QLabel(text("Dwell (ms)"), this);
        dwell_label->setToolTip(text("Scan dwell per channel, in milliseconds"));
        dwell_row->addWidget(dwell_label);
        mDwell = new QSpinBox(this);
        mDwell->setObjectName(QStringLiteral("alePlanDwell"));
        // The host revalidates; this range only keeps typing sane. The frozen
        // default (1200 ms) covers safe first-word acquisition without an
        // early carrier detector.
        mDwell->setRange(1, 60000);
        mDwell->setValue(1200);
        dwell_row->addWidget(mDwell);
        dwell_row->addStretch();
        column->addLayout(dwell_row);
        mGroupTx = new QCheckBox(text("Allow TX in this group"), this);
        mGroupTx->setObjectName(QStringLiteral("alePlanGroupTx"));
        column->addWidget(mGroupTx);
        mGroupSounding = new QCheckBox(text("Allow sounding in this group"), this);
        mGroupSounding->setObjectName(QStringLiteral("alePlanGroupSounding"));
        mGroupSounding->setToolTip(text("Sounding also requires group TX, channel TX and Enable TX."));
        column->addWidget(mGroupSounding);

        // These options belong to the station, not the edited group. Group
        // switching leaves their raw draft untouched; only Apply submits it.
        mRadioOptions = new QWidget(this);
        mRadioOptions->setObjectName(QStringLiteral("alePlanRadioOptions"));
        auto* radio_options = new QVBoxLayout(mRadioOptions);
        radio_options->setContentsMargins(0, 8, 0, 0);
        auto* options_title = new QLabel(text("VFO scan options (all groups)"), mRadioOptions);
        auto title_font = options_title->font();
        title_font.setBold(true);
        options_title->setFont(title_font);
        radio_options->addWidget(options_title);
        mParkVfoB = new QCheckBox(text("Park VFO B while scanning VFO A"), mRadioOptions);
        mParkVfoB->setObjectName(QStringLiteral("alePlanParkVfoB"));
        radio_options->addWidget(mParkVfoB);
        auto* parked_row = new QHBoxLayout;
        auto* parked_label = new QLabel(text("B park (MHz)"), mRadioOptions);
        parked_row->addWidget(parked_label);
        mParkFrequency = new QLineEdit(mRadioOptions);
        mParkFrequency->setObjectName(QStringLiteral("alePlanParkFrequency"));
        mParkFrequency->setPlaceholderText(text("e.g. 10.1455"));
        mParkFrequency->setEnabled(false);
        parked_label->setBuddy(mParkFrequency);
        parked_row->addWidget(mParkFrequency, 1);
        radio_options->addLayout(parked_row);
        connect(mParkVfoB, &QCheckBox::toggled, mParkFrequency, &QWidget::setEnabled);
        auto* park_note = new QLabel(text("Use a park frequency outside the active scan group. Split is enabled when Scan starts."), mRadioOptions);
        park_note->setWordWrap(true);
        radio_options->addWidget(park_note);
        auto* tuner_note = new QLabel(text("Use tuner is configured in Settings → Radio."), mRadioOptions);
        tuner_note->setWordWrap(true);
        radio_options->addWidget(tuner_note);
        column->addWidget(mRadioOptions);

        auto* apply_row = new QHBoxLayout;
        mApply = new QPushButton(text("Apply plan"), this);
        mApply->setObjectName(QStringLiteral("alePlanApply"));
        connect(mApply, &QPushButton::clicked, this, [this] { apply_plan(); });
        apply_row->addWidget(mApply);
        mCancel = new QPushButton(text("Cancel"), this);
        mCancel->setObjectName(QStringLiteral("alePlanCancel"));
        connect(mCancel, &QPushButton::clicked, this, [this] { open_plan(mOpened, mConfigureState); });
        apply_row->addWidget(mCancel);
        apply_row->addStretch();
        page_layout.footer->addLayout(apply_row);

        // Diagnostic and validation text carries channel names verbatim, so
        // these labels render plain text only, never interpreted markup.
        mApplyReason = new QLabel(this);
        mApplyReason->setObjectName(QStringLiteral("alePlanApplyReason"));
        mApplyReason->setTextFormat(Qt::PlainText);
        mApplyReason->setWordWrap(true);
        page_layout.footer->addWidget(mApplyReason);
        mFeedback = new QLabel(this);
        mFeedback->setObjectName(QStringLiteral("alePlanFeedback"));
        mFeedback->setTextFormat(Qt::PlainText);
        mFeedback->setWordWrap(true);
        mFeedback->setVisible(false);
        page_layout.footer->addWidget(mFeedback);
        mPersistence = new QLabel(this);
        mPersistence->setObjectName(QStringLiteral("alePlanPersistence"));
        mPersistence->setTextFormat(Qt::PlainText);
        mPersistence->setWordWrap(true);
        mPersistence->hide();
        page_layout.footer->addWidget(mPersistence);

        refresh_apply();
        refresh_move_buttons();
    }

    [[nodiscard]] static QString text(const char* source)
    {
        return QCoreApplication::translate("AlePlanView", source);
    }

    struct ChannelEdit
    {
        std::string id;
        QString name;
        QString frequency;
        bool transmit_allowed{};
    };

    static QString from_utf8(std::string_view value)
    {
        return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
    }

    static std::string utf8(const QString& value)
    {
        const auto bytes = value.toUtf8();
        return {bytes.constData(), static_cast<std::size_t>(bytes.size())};
    }

    template<class Entries>
    static std::string next_id(const char* prefix, const Entries& entries)
    {
        for (unsigned index = 1U;; ++index)
        {
            auto id = std::string{prefix} + std::to_string(index);
            if (std::none_of(entries.begin(), entries.end(), [&id](const auto& entry) { return entry.id == id; }))
            {
                return id;
            }
        }
    }

    StationScanGroup* selected_group()
    {
        const auto found = std::find_if(mGroups.begin(), mGroups.end(), [this](const auto& group) { return group.id == mSelectedGroup; });
        return found == mGroups.end() ? nullptr : &*found;
    }

    // Keep raw cell text until Apply: even an incomplete MHz edit survives
    // group switches, and every group shares the same channel record.
    void remember_edits()
    {
        settle_active_editor();
        auto* group = selected_group();
        if (group)
        {
            group->channel_ids.clear();
            group->dwell_ms = static_cast<std::uint32_t>(mDwell->value());
            group->transmit_allowed = mGroupTx->isChecked();
            group->sounding_allowed = mGroupSounding->isChecked();
        }
        for (int row = 0; row < mTable->rowCount(); ++row)
        {
            const auto id = utf8(mTable->item(row, 0)->data(Qt::UserRole).toString());
            const auto found = std::find_if(mChannels.begin(), mChannels.end(), [&id](const auto& channel) { return channel.id == id; });
            if (found != mChannels.end())
            {
                found->name = mTable->item(row, 0)->text();
                found->frequency = mTable->item(row, 1)->text();
                found->transmit_allowed = mTable->item(row, 3)->checkState() == Qt::Checked;
                if (group && mTable->item(row, 2)->checkState() == Qt::Checked)
                {
                    group->channel_ids.push_back(id);
                }
            }
        }
    }

    void render_groups()
    {
        const QSignalBlocker blocked{mGroup};
        mGroup->clear();
        mGroup->addItem(text("No group selected"), QString{});
        for (const auto& group : mGroups)
        {
            mGroup->addItem(from_utf8(group.name), from_utf8(group.id));
        }
        mGroup->setCurrentIndex(std::max(0, mGroup->findData(from_utf8(mSelectedGroup))));
    }

    void render_channels()
    {
        mRendering = true;
        mTable->setRowCount(0);
        auto* group = selected_group();
        if (group)
        {
            for (const auto& id : group->channel_ids)
            {
                const auto found = std::find_if(mChannels.begin(), mChannels.end(), [&id](const auto& channel) { return channel.id == id; });
                if (found != mChannels.end())
                {
                    append_row(*found, true);
                }
            }
        }
        for (const auto& channel : mChannels)
        {
            if (!group || std::find(group->channel_ids.begin(), group->channel_ids.end(), channel.id) == group->channel_ids.end())
            {
                append_row(channel, false);
            }
        }
        mDwell->setValue(group ? static_cast<int>(group->dwell_ms) : 1200);
        mGroupTx->setChecked(group && group->transmit_allowed);
        mGroupSounding->setChecked(group && group->sounding_allowed);
        for (auto* control : {static_cast<QWidget*>(mDwell), static_cast<QWidget*>(mGroupTx), static_cast<QWidget*>(mGroupSounding),
                              static_cast<QWidget*>(mRenameGroup), static_cast<QWidget*>(mRemoveGroup)})
        {
            control->setEnabled(group != nullptr);
        }
        mRendering = false;
        refresh_move_buttons();
    }

    void edit_group_name(bool add)
    {
        remember_edits();
        if (add && mGroups.size() >= station_group_capacity)
        {
            show_feedback(text("The plan holds at most %1 groups.").arg(station_group_capacity));
            return;
        }
        const auto* current = selected_group();
        if (!add && !current)
        {
            return;
        }
        QInputDialog prompt{this};
        prompt.setObjectName(QStringLiteral("alePlanGroupNameDialog"));
        prompt.setWindowTitle(add ? text("Add scan group") : text("Rename scan group"));
        prompt.setLabelText(text("Network / scan group name"));
        prompt.setTextValue(add ? text("Group %1").arg(mGroups.size() + 1U) : from_utf8(current->name));
        prompt.setStyleSheet(QStringLiteral(
            "QInputDialog { background-color: #f3f6f8; color: #142b40; }"
            "QInputDialog QLabel { color: #142b40; }"
            "QInputDialog QLineEdit, QInputDialog QPushButton { background-color: #ffffff; color: #142b40; }"));
        if (prompt.exec() != QDialog::Accepted || prompt.textValue().trimmed().isEmpty())
        {
            return;
        }
        const auto name = prompt.textValue().trimmed();
        if (add)
        {
            mSelectedGroup = next_id("group", mGroups);
            mGroups.push_back({.id = mSelectedGroup, .name = utf8(name), .channel_ids = {}});
        }
        else
        {
            selected_group()->name = utf8(name);
        }
        render_groups();
        render_channels();
    }

    void append_row(const ChannelEdit& channel, bool member)
    {
        const auto row = mTable->rowCount();
        mTable->insertRow(row);
        auto* name = new QTableWidgetItem(channel.name);
        name->setData(Qt::UserRole, from_utf8(channel.id));
        mTable->setItem(row, 0, name);
        mTable->setItem(row, 1, new QTableWidgetItem(channel.frequency));
        auto* scan = new QTableWidgetItem;
        scan->setFlags(selected_group() ? Qt::ItemIsEnabled | Qt::ItemIsUserCheckable : Qt::NoItemFlags);
        scan->setCheckState(member ? Qt::Checked : Qt::Unchecked);
        mTable->setItem(row, 2, scan);
        auto* transmit = new QTableWidgetItem;
        transmit->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        transmit->setCheckState(channel.transmit_allowed ? Qt::Checked : Qt::Unchecked);
        mTable->setItem(row, 3, transmit);
    }

    // Commit the open cell editor, if any, so raw typed text - including a
    // temporarily invalid frequency - moves with its row instead of being
    // lost with the editor. The delegate's own commit/close signals do it.
    void settle_active_editor()
    {
        for (auto* editor : mTable->viewport()->findChildren<QLineEdit*>())
        {
            // Q_EMIT, not the lowercase keyword: the coordinated terminal
            // builds with QT_NO_KEYWORDS (core has DiagnosticService::emit).
            Q_EMIT mTable->itemDelegate()->commitData(editor);
            Q_EMIT mTable->itemDelegate()->closeEditor(editor, QAbstractItemDelegate::NoHint);
        }
    }

    void move_selected(int delta)
    {
        settle_active_editor();
        const int row = mTable->currentRow();
        const int target = adjacent_member(row, delta);
        if (row < 0 || target < 0 || target >= mTable->rowCount())
        {
            return; // the buttons are disabled at the boundaries anyway
        }
        // All four items move TOGETHER: the raw unsaved cell text (even a
        // temporarily invalid frequency) and both check states stay with
        // their channel. mOpened is untouched, so Cancel still restores the
        // original order; dwell is unchanged.
        mRendering = true;
        QList<QTableWidgetItem*> moving;
        QList<QTableWidgetItem*> displaced;
        for (int column = 0; column < mTable->columnCount(); ++column)
        {
            moving.append(mTable->takeItem(row, column));
        }
        for (int column = 0; column < mTable->columnCount(); ++column)
        {
            displaced.append(mTable->takeItem(target, column));
        }
        for (int column = 0; column < mTable->columnCount(); ++column)
        {
            mTable->setItem(target, column, moving[column]);
            mTable->setItem(row, column, displaced[column]);
        }
        // The selection follows the channel the operator is placing.
        mTable->setCurrentCell(target, 0);
        mRendering = false;
        refresh_move_buttons();
    }

    int adjacent_member(int row, int delta) const
    {
        if (row < 0 || !mTable->item(row, 2) || mTable->item(row, 2)->checkState() != Qt::Checked)
        {
            return -1;
        }
        for (int next = row + delta; next >= 0 && next < mTable->rowCount(); next += delta)
        {
            if (mTable->item(next, 2)->checkState() == Qt::Checked)
            {
                return next;
            }
        }
        return -1;
    }

    void refresh_move_buttons()
    {
        if (mRendering)
        {
            return;
        }
        const int row = mTable->currentRow();
        mMoveUp->setEnabled(adjacent_member(row, -1) >= 0);
        mMoveDown->setEnabled(adjacent_member(row, +1) >= 0);
        mRemoveRow->setEnabled(row >= 0);
    }

    void refresh_apply()
    {
        const bool usable = mConfigureState.available && mCommands != nullptr;
        mApply->setEnabled(usable);
        mRadioOptions->setEnabled(usable);
        if (mCommands == nullptr)
        {
            mApplyReason->setText(text("Typed ALE commands are not bound; the editor is display-only."));
        }
        else
        {
            mApplyReason->setText(QString::fromUtf8(mConfigureState.reason.data(), static_cast<qsizetype>(mConfigureState.reason.size())));
        }
        mApplyReason->setVisible(!mApplyReason->text().isEmpty());
    }

    static QString save_failure_text(QString detail)
    {
        detail = detail.trimmed();
        if (detail.isEmpty())
        {
            detail = text("The host gave no reason");
        }
        if (!detail.endsWith(QLatin1Char('.')) && !detail.endsWith(QLatin1Char('!')) && !detail.endsWith(QLatin1Char('?')))
        {
            detail += QLatin1Char('.');
        }
        return text("Plan not saved: %1 Previous saved plan unchanged.").arg(detail);
    }

    void show_feedback(const QString& message)
    {
        mFeedback->setStyleSheet({});
        mFeedback->setText(message);
        mFeedback->setVisible(true);
    }

    void show_save_failure(const QString& detail)
    {
        mAwaitingSave = false;
        mSuppressPersistence = true;
        mPersistence->hide();
        show_feedback(save_failure_text(detail));
        mFeedback->setStyleSheet(QStringLiteral("color: #a12622; font-weight: 600;"));
    }

    void apply_plan()
    {
        if (mCommands == nullptr)
        {
            return;
        }
        remember_edits();
        StationPlanDraft draft{};
        draft.groups = mGroups;
        draft.selected_group_id = mSelectedGroup;
        if (mParkVfoB->isChecked())
        {
            draft.parked_vfo_b_hz = parse_megahertz(utf8(mParkFrequency->text().trimmed()));
            if (!draft.parked_vfo_b_hz)
            {
                show_save_failure(text("B park: enter MHz with up to six decimal places, for example 10.1455."));
                return;
            }
        }
        for (const auto& edited : mChannels)
        {
            const auto name = edited.name.trimmed();
            const auto frequency = parse_megahertz(utf8(edited.frequency.trimmed()));
            if (!frequency)
            {
                show_save_failure(text("Channel %1: enter MHz with up to six decimal places, for example 7.102.").arg(name.isEmpty() ? from_utf8(edited.id) : name));
                return;
            }
            // A blank label is useful for a quick frequency-only entry.
            const auto label = name.isEmpty() ? format_megahertz(*frequency) + text(" MHz") : name;
            draft.channels.push_back({.id = edited.id, .name = utf8(label), .frequency_hz = *frequency, .transmit_allowed = edited.transmit_allowed});
        }
        // configure_channels and nothing else: no transmit, no scan, and the
        // return is admission only — the confirmed plan arrives by snapshot.
        const auto result = mCommands->configure_channels(draft);
        if (result.status == ModuleStatus::ok)
        {
            // Admission synchronously publishes pending in the controller;
            // subsequent GUI polls read that or this request's terminal state.
            mAwaitingSave = true;
            mSaveFailureContext = true;
            mSuppressPersistence = false;
            mPersistence->hide();
            show_feedback(result.detail.empty() ? text("Plan submitted. Wait for the save confirmation.")
                                                : QString::fromUtf8(result.detail.data(), static_cast<qsizetype>(result.detail.size())));
        }
        else
        {
            show_save_failure(from_utf8(result.detail));
        }
    }

    StationPanelCommands* mCommands{};
    StationPlanDraft mOpened{};
    std::vector<ChannelEdit> mChannels;
    std::vector<StationScanGroup> mGroups;
    std::string mSelectedGroup;
    QComboBox* mGroup{};
    QPushButton* mRenameGroup{};
    QPushButton* mRemoveGroup{};
    QCheckBox* mGroupTx{};
    QCheckBox* mGroupSounding{};
    bool mRendering{};
    QWidget* mRadioOptions{};
    QCheckBox* mParkVfoB{};
    QLineEdit* mParkFrequency{};
    StationActionState mConfigureState{};
    QTableWidget* mTable{};
    QPushButton* mAddRow{};
    QPushButton* mRemoveRow{};
    QPushButton* mMoveUp{};
    QPushButton* mMoveDown{};
    QSpinBox* mDwell{};
    QPushButton* mApply{};
    QPushButton* mCancel{};
    QLabel* mApplyReason{};
    QLabel* mFeedback{};
    QLabel* mPersistence{};
    bool mAwaitingSave{};
    bool mSaveFailureContext{}; // Retain save attribution across repeated failure snapshots.
    bool mSuppressPersistence{};
};

} // namespace modem_app::terminal
