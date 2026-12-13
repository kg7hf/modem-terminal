/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Radio tab of an embedded modem: the page alone against hand-built
// snapshots and a test presenter for its two commands, then the window's choice
// between the PC's radio page and the modem's by the station that runs. No
// modem, radio, serial port or audio device is opened: the window cases run the
// real controller with the remote station module loaded and never connected.
// With TERMINAL_RADIO_PREVIEW_DIR set, the page cases also save PNG pictures of
// the hand-built states.
#include "modem_backend_store.hpp"
#include "modem_radio_page.hpp"
#include "operator_controller.hpp"
#include "terminal_window.hpp"
#include "tests/shared/station/radio_records_fixture.hpp"
#include "tests/support/scratch_directory.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabWidget>

#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace
{

using namespace modem_app::terminal;
namespace st = modem_app::station;

int fail(const char* message)
{
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

template <typename T> T* child(QWidget& parent, const char* name)
{
    return parent.findChild<T*>(QString::fromLatin1(name));
}

void save_preview(QWidget& widget, const char* name)
{
    const auto folder = qEnvironmentVariable("TERMINAL_RADIO_PREVIEW_DIR");
    if (!folder.isEmpty())
    {
        QCoreApplication::processEvents();
        static_cast<void>(widget.grab().save(QDir{folder}.filePath(QLatin1String(name))));
    }
}

struct Calls
{
    unsigned refreshes{};
    std::vector<st::RadioSetup> setups{};
    std::vector<std::uint64_t> scopes{};
    StationCommandResult answer{ModuleStatus::ok, {}};
};

ModemRadioCommands commands_for(Calls& calls)
{
    return {.refresh = [&calls] { ++calls.refreshes; },
            .apply =
                [&calls](const st::RadioSetup& setup, std::uint64_t scope)
            {
                calls.setups.push_back(setup);
                calls.scopes.push_back(scope);
                return calls.answer;
            }};
}

constexpr auto target = "Embedded modem on COM9, firmware modem-firmware-full Dec 5 2026, device 490036001551383438323836";

// The session's view with the board's records held: nothing saved, an IC-9100 in use.
ModemRadioView known_view(std::uint64_t scope = 5U)
{
    ModemRadioView view{};
    view.revision = 1U;
    view.availability = ModemRadioAvailability::known;
    view.have_info = true;
    view.info = modem_test::board_radio_info();
    view.info_serial = 1U;
    view.edit_scope = scope;
    view.can_apply = true;
    return view;
}

ModemRadioPanelSnapshot panel_of(const ModemRadioView& view)
{
    auto panel = make_modem_radio_panel(true, target, view);
    panel.revision = view.revision;
    return panel;
}

struct Fields
{
    QComboBox* model{};
    QComboBox* baud{};
    QComboBox* stop_bits{};
    QComboBox* ptt{};
    QComboBox* audio{};
    QLineEdit* address{};
    QCheckBox* tuner{};
    QPushButton* apply{};
    QPushButton* revert{};
    QPushButton* refresh{};
    QLabel* status{};
    QLabel* saved{};
    QLabel* binding{};
    QLabel* draft{};
    QLabel* reason{};
    QLabel* feedback{};
    QGroupBox* setup{};
    [[nodiscard]] bool complete() const
    {
        return model && baud && stop_bits && ptt && audio && address && tuner && apply && revert && refresh && status && saved && binding && draft && reason && feedback && setup;
    }
};

Fields fields_of(ModemRadioPage& page)
{
    return {child<QComboBox>(page, "modemRadioModel"),     child<QComboBox>(page, "modemRadioBaud"),       child<QComboBox>(page, "modemRadioStopBits"), child<QComboBox>(page, "modemRadioPtt"),
            child<QComboBox>(page, "modemRadioAudioPath"), child<QLineEdit>(page, "modemRadioCivAddress"), child<QCheckBox>(page, "modemRadioTuner"),    child<QPushButton>(page, "modemRadioApply"),
            child<QPushButton>(page, "modemRadioRevert"),  child<QPushButton>(page, "modemRadioRefresh"),  child<QLabel>(page, "modemRadioStatus"),      child<QLabel>(page, "modemRadioSaved"),
            child<QLabel>(page, "modemRadioBinding"),      child<QLabel>(page, "modemRadioDraft"),         child<QLabel>(page, "modemRadioApplyReason"), child<QLabel>(page, "modemRadioFeedback"),
            child<QGroupBox>(page, "modemRadioSetup")};
}

bool choose(QComboBox* combo, std::uint32_t value)
{
    const auto index = combo->findData(QVariant::fromValue(value));
    if (index < 0)
    {
        return false;
    }
    combo->setCurrentIndex(index);
    return true;
}

std::vector<std::uint32_t> values_of(const QComboBox* combo)
{
    std::vector<std::uint32_t> values;
    for (int index = 0; index < combo->count(); ++index)
    {
        values.push_back(combo->itemData(index).toUInt());
    }
    return values;
}

// The page holds nothing of the PC's radio: no port, no PC radio model list, no connect.
bool no_pc_controls(QWidget& page)
{
    for (const char* name : {"radioSettingsPage", "radioSettingsDevice", "radioSettingsModel", "radioSettingsPttDevice", "radioSettingsApply", "radioConnect", "moduleSetupRefresh"})
    {
        if (page.findChild<QWidget*>(QString::fromLatin1(name)) != nullptr)
        {
            return false;
        }
    }
    return true;
}

int check_without_records()
{
    Calls calls;
    ModemRadioPage page(commands_for(calls));
    page.resize(780, 620);
    const auto f = fields_of(page);
    if (!f.complete() || !no_pc_controls(page))
    {
        return fail("The modem's radio page must have its own fields and none of the PC's radio controls.");
    }
    page.show();
    QCoreApplication::processEvents();
    if (calls.refreshes != 0U)
    {
        return fail("A page that is not showing a modem's radio must ask for nothing when opened.");
    }

    // Older firmware: the modem lists no radio operations.
    ModemRadioView old{};
    old.revision = 1U;
    old.availability = ModemRadioAvailability::not_offered;
    old.apply_blocked = std::string{modem_radio_not_offered_text()};
    page.set_snapshot(panel_of(old));
    if (f.setup->isVisibleTo(&page) || f.apply->isEnabled() || f.revert->isEnabled() || !f.status->isVisibleTo(&page) || f.status->text().toStdString() != modem_radio_not_offered_text() ||
        f.model->count() != 0 || !no_pc_controls(page))
    {
        return fail("A modem without the radio operations must show why, offer no setup and no PC controls.");
    }
    save_preview(page, "modem-radio-older-firmware.png");
    f.apply->click();
    if (!calls.setups.empty())
    {
        return fail("Nothing may be sent to a modem that does not offer its radio setup.");
    }

    // Not connected, and a first read under way: still nothing to choose.
    ModemRadioView reading{};
    reading.revision = 2U;
    reading.availability = ModemRadioAvailability::reading;
    reading.reading = true;
    page.set_snapshot(panel_of(reading));
    if (f.setup->isVisibleTo(&page) || f.apply->isEnabled() || f.status->text() != QStringLiteral("Reading the modem's radio information."))
    {
        return fail("While the first read is under way the page shows that and offers no setup.");
    }
    if (!f.refresh->isEnabled())
    {
        return fail("Reading again must be offered whenever the station runs on the modem.");
    }
    f.refresh->click();
    if (calls.refreshes != 1U)
    {
        return fail("The read button must ask once for the modem's radio records.");
    }
    return 0;
}

int check_records_and_choices()
{
    Calls calls;
    ModemRadioPage page(commands_for(calls));
    page.resize(780, 620);
    const auto f = fields_of(page);
    auto view = known_view();
    page.set_snapshot(panel_of(view));
    page.show();
    QCoreApplication::processEvents();
    if (calls.refreshes != 1U)
    {
        return fail("Opening the modem's radio page must ask once for a fresh read.");
    }

    // Nothing saved: the draft is automatic, shown as that, and no radio is assumed.
    if (!f.setup->isVisibleTo(&page) || values_of(f.model) != std::vector<std::uint32_t>{0U, 1U, 2U, 3U} || f.model->currentData().toUInt() != 0U ||
        !f.model->currentText().startsWith(QStringLiteral("Automatic")) || f.baud->isVisibleTo(&page) || f.stop_bits->isVisibleTo(&page) || f.ptt->isVisibleTo(&page) || f.audio->isVisibleTo(&page) ||
        f.address->isVisibleTo(&page) || f.tuner->isVisibleTo(&page))
    {
        return fail("With nothing saved the draft must be the modem's automatic choice, with the catalog's radios offered and none preselected.");
    }
    if (!f.saved->text().startsWith(QStringLiteral("Nothing is saved on the modem.")) || !f.binding->text().startsWith(QStringLiteral("In use: Icom IC-9100")) ||
        !f.draft->text().startsWith(QStringLiteral("The same as the modem holds. Apply saves it again")) || !f.apply->isEnabled() || f.revert->isEnabled())
    {
        return fail("The saved setup and the radio in use must be shown apart, each from the modem's own record.");
    }
    save_preview(page, "modem-radio-automatic-ic9100-in-use.png");

    // The FT-817's entry: its speeds, both stop-bit counts with two as the default, no address, no tuner, two audio paths.
    if (!choose(f.model, 2U) || values_of(f.baud) != std::vector<std::uint32_t>{4800U, 9600U, 38400U} || f.baud->currentData().toUInt() != 4800U ||
        values_of(f.stop_bits) != std::vector<std::uint32_t>{1U, 2U} || f.stop_bits->currentData().toUInt() != 2U || values_of(f.ptt) != std::vector<std::uint32_t>{0U} ||
        values_of(f.audio) != std::vector<std::uint32_t>{1U, 2U} || f.audio->currentData().toUInt() != 1U || f.address->isVisibleTo(&page) || f.tuner->isVisibleTo(&page))
    {
        return fail("Choosing the FT-817 must offer exactly what the modem's catalog lists for it.");
    }
    if (!f.draft->text().startsWith(QStringLiteral("To send: Yaesu FT-817: 4800 baud")) || !f.revert->isEnabled() || !f.apply->isEnabled())
    {
        return fail("A changed draft must be shown as not yet held by the modem.");
    }
    if (!choose(f.baud, 38400U) || !choose(f.audio, 2U))
    {
        return fail("The FT-817's offered values must be selectable.");
    }
    save_preview(page, "modem-radio-ft817-draft.png");
    f.apply->click();
    st::RadioSetup ft817{};
    ft817.model = 2U;
    ft817.baud = 38400U;
    ft817.stop_bits = 2U;
    ft817.ptt = 0U;
    ft817.audio_path = 2U;
    if (calls.setups != std::vector<st::RadioSetup>{ft817} || calls.scopes != std::vector<std::uint64_t>{5U})
    {
        return fail("Apply must hand the drafted FT-817 setup and its edit scope to the modem's station, once.");
    }

    // A fresh read of the same session leaves the operator's unsent changes alone.
    view.revision = 2U;
    view.info_serial = 2U;
    page.set_snapshot(panel_of(view));
    if (f.model->currentData().toUInt() != 2U || f.baud->currentData().toUInt() != 38400U || f.audio->currentData().toUInt() != 2U)
    {
        return fail("A fresh read of the same session must not replace the operator's draft.");
    }

    // The IC-9100's entry: one stop bit, the default bus address, the tuner.
    if (!choose(f.model, 1U) || values_of(f.baud) != std::vector<std::uint32_t>{4800U, 9600U, 19200U} || f.baud->currentData().toUInt() != 19200U ||
        values_of(f.stop_bits) != std::vector<std::uint32_t>{1U} || !f.address->isVisibleTo(&page) || f.address->text() != QStringLiteral("7C") || !f.tuner->isVisibleTo(&page) ||
        f.tuner->isChecked() || values_of(f.audio) != std::vector<std::uint32_t>{0U})
    {
        return fail("Choosing the IC-9100 must offer exactly what the modem's catalog lists for it.");
    }
    f.address->setText(QStringLiteral("ZZ"));
    if (f.apply->isEnabled() || !f.reason->isVisibleTo(&page) || !f.reason->text().startsWith(QStringLiteral("The CI-V address is one or two hexadecimal digits")))
    {
        return fail("Text that is no bus address must block Apply and say why.");
    }
    f.apply->click();
    if (calls.setups.size() != 1U)
    {
        return fail("A blocked Apply must send nothing.");
    }
    f.address->setText(QString{});
    if (f.apply->isEnabled() || !f.reason->text().startsWith(QStringLiteral("This setup does not fit the modem's catalog: CI-V address")))
    {
        return fail("An IC-9100 setup without a bus address must be refused on the page, by the modem's own rule.");
    }
    f.address->setText(QStringLiteral("70"));
    f.tuner->setChecked(true);
    if (!f.apply->isEnabled())
    {
        return fail("A valid IC-9100 setup must be applicable.");
    }
    f.apply->click();
    st::RadioSetup ic9100{};
    ic9100.model = 1U;
    ic9100.baud = 19200U;
    ic9100.stop_bits = 1U;
    ic9100.civ_address = std::uint8_t{0x70U};
    ic9100.use_tuner = true;
    if (calls.setups.size() != 2U || calls.setups.back() != ic9100)
    {
        return fail("Apply must hand over the drafted IC-9100 setup.");
    }

    // Revert returns to what the modem holds.
    f.revert->click();
    if (f.model->currentData().toUInt() != 0U || f.baud->isVisibleTo(&page) || f.revert->isEnabled())
    {
        return fail("Revert must return the draft to what the modem holds.");
    }

    // A new session replaces the draft with the modem's records, whatever was drafted.
    if (!choose(f.model, 3U))
    {
        return fail("The simulator's entry must be selectable.");
    }
    auto next = known_view(6U);
    next.revision = 3U;
    next.info.saved = st::RadioRecord{.revision = 4U, .setup = ft817};
    next.info.binding = {};
    next.info.binding.state = st::RadioBindingState::waiting;
    next.info.binding.model = 2U;
    page.set_snapshot(panel_of(next));
    if (f.model->currentData().toUInt() != 2U || f.baud->currentData().toUInt() != 38400U || f.audio->currentData().toUInt() != 2U || f.revert->isEnabled() ||
        !f.saved->text().startsWith(QStringLiteral("Saved on the modem (revision 4): Yaesu FT-817")) || !f.binding->text().startsWith(QStringLiteral("Waiting for Yaesu FT-817")))
    {
        return fail("A new session must show the modem's saved setup as the draft, and a saved radio that is not attached as waiting, never as in use.");
    }
    f.apply->click();
    if (calls.scopes.back() != 6U)
    {
        return fail("A setup drawn up on the new session must carry the new edit scope.");
    }
    return 0;
}

int check_blocked_refused_and_answered()
{
    Calls calls;
    ModemRadioPage page(commands_for(calls));
    page.resize(780, 620);
    const auto f = fields_of(page);
    page.show();

    // The modem would not admit a setup now: nothing is sent and the reason is shown.
    auto view = known_view();
    view.can_apply = false;
    view.apply_blocked = "The modem is receiving, scanning or transmitting. Stop ALE receive, the scan and any transmission, then apply the radio setup.";
    page.set_snapshot(panel_of(view));
    if (f.apply->isEnabled() || !f.reason->isVisibleTo(&page) || f.reason->text().toStdString() != view.apply_blocked)
    {
        return fail("A busy modem must block Apply with the modem's reason.");
    }
    save_preview(page, "modem-radio-busy.png");
    f.apply->click();
    if (!calls.setups.empty())
    {
        return fail("A busy modem must be sent no setup.");
    }

    // A setup turned down at the press: the reason is shown until something newer is said.
    view.revision = 2U;
    view.can_apply = true;
    view.apply_blocked.clear();
    page.set_snapshot(panel_of(view));
    calls.answer = {ModuleStatus::stale, "The modem's session has changed since this setup was drawn up. Look at what the modem offers now and apply again."};
    f.apply->click();
    if (calls.setups.size() != 1U || !f.feedback->isVisibleTo(&page) || f.feedback->text().toStdString() != calls.answer.detail)
    {
        return fail("A setup refused at the press must show the refusal.");
    }

    // The modem's answers, in its station's words. Saved is not the same as a radio in use.
    calls.answer = {ModuleStatus::ok, {}};
    view.revision = 3U;
    view.apply_phase = ModemRadioApplyPhase::completed;
    view.apply_message = "The modem saved the setup and gave it to its radio service. Whether a radio answered is shown under the radio in use: it is read again over the next 15 seconds, and after "
                         "that with Read from the modem.";
    view.info.binding = {};
    view.info.binding.state = st::RadioBindingState::refused;
    view.info.binding.model = 1U;
    static_cast<void>(view.info.binding.reason.assign("the radio did not answer"));
    page.set_snapshot(panel_of(view));
    if (f.feedback->text().toStdString() != view.apply_message || !f.binding->text().startsWith(QStringLiteral("Refused: Icom IC-9100")) ||
        !f.binding->text().contains(QStringLiteral("the radio did not answer")))
    {
        return fail("A completed setup must be reported as saved, and the binding must still say the radio was refused.");
    }
    save_preview(page, "modem-radio-saved-radio-refused.png");

    // A setup the modem turned down names its fields.
    view.revision = 4U;
    view.apply_phase = ModemRadioApplyPhase::refused;
    view.apply_message = "The modem refused the setup: the radio setup is not valid for this firmware's catalog.";
    static_cast<void>(view.apply_errors.push_back(st::FieldError{.field = 28U, .status = st::Status::unsupported}));
    const auto refused = panel_of(view);
    page.set_snapshot(refused);
    if (refused.apply_errors.empty() || !f.feedback->text().startsWith(QString::fromStdString(view.apply_message)) || !f.feedback->text().contains(QString::fromStdString(refused.apply_errors)))
    {
        return fail("A setup the modem refused must show the modem's reason and the fields it named.");
    }

    // A saved model this version's catalog copy does not list: shown by number, never replaced.
    auto later = known_view(9U);
    later.revision = 5U;
    st::RadioSetup unknown{};
    unknown.model = 9U;
    unknown.baud = 57600U;
    unknown.stop_bits = 1U;
    later.info.saved = st::RadioRecord{.revision = 2U, .setup = unknown};
    page.set_snapshot(panel_of(later));
    if (values_of(f.model) != std::vector<std::uint32_t>{0U, 1U, 2U, 3U, 9U} || f.model->currentData().toUInt() != 9U || !f.model->currentText().startsWith(QStringLiteral("Model 9")) ||
        f.apply->isEnabled())
    {
        return fail("A saved model outside the catalog must be shown by its number and not be applicable as it stands.");
    }
    return 0;
}

template <typename Predicate> bool settled(Predicate predicate)
{
    QElapsedTimer deadline;
    deadline.start();
    do
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (predicate())
        {
            return true;
        }
    } while (deadline.elapsed() < 10000);
    return false;
}

#if defined(TERMINAL_ALE_REMOTE_LIBRARY)
// The window with the real controller: the Radio tab follows the station that runs.
int check_window_routing()
{
    const modem_system_test::ScratchDirectory directory{"modem radio routing"};
    OperatorProviders providers{};
    providers.station_module_remote = TERMINAL_ALE_REMOTE_LIBRARY;
    providers.modem_backend = directory.path() / "modem-backend-v1.conf";
    providers.embedded_modem = true;
    OperatorController controller(std::move(providers));
    modem_app::TerminalWindow window(controller);
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("terminalModuleTabs"));
    auto* stack = window.findChild<QStackedWidget*>(QStringLiteral("radioModulePage"));
    auto* native = window.findChild<QWidget*>(QStringLiteral("radioNativePage"));
    auto* modem = window.findChild<QWidget*>(QStringLiteral("modemRadioPage"));
    if (!tabs || !stack || !native || !modem || tabs->indexOf(stack) < 0 || stack->indexOf(native) < 0 || stack->indexOf(modem) < 0)
    {
        return fail("The Radio tab must hold the PC's radio page and the modem's radio page.");
    }
    window.show();
    tabs->setCurrentWidget(stack);
    if (!settled([&] { return stack->currentWidget() == modem; }))
    {
        return fail("With the station on a modem the Radio tab must show the modem's radio.");
    }
    auto* status = child<QLabel>(*modem, "modemRadioStatus");
    auto* apply = child<QPushButton>(*modem, "modemRadioApply");
    auto* target_line = child<QLabel>(*modem, "modemRadioTarget");
    if (!settled([&] { return status->text() == QStringLiteral("Connect to the modem on the Modem tab. Its radio is read when it answers."); }) || apply->isEnabled() ||
        !target_line->text().startsWith(QStringLiteral("Embedded modem")) || !no_pc_controls(*modem) || native->isVisibleTo(&window))
    {
        return fail("An unconnected modem's radio page must say to connect, offer no setup, and show none of the PC's radio controls.");
    }
    // The PC's radio module was asked for nothing while the modem's page was up.
    const auto pc_radio = controller.radio_snapshot_after(0U);
    if (controller.apply_modem_radio({}, 0U).status == ModuleStatus::ok)
    {
        return fail("A radio setup must be refused while no modem is connected.");
    }
    controller.refresh_modem_radio();
    QCoreApplication::processEvents();
    if (const auto after = controller.radio_snapshot_after(0U);
        pc_radio.has_value() != after.has_value() || (pc_radio && after && (pc_radio->revision != after->revision || pc_radio->state != after->state)))
    {
        return fail("Reading or applying the modem's radio must not touch the PC's radio module.");
    }

    // To this PC: the PC's own radio page comes back, with its setup view intact.
    if (!controller.remember_modem_backend({ModemBackend::local, {}}).empty() || controller.switch_modem_backend().status != ModuleStatus::ok)
    {
        return fail("The station could not be moved to this PC.");
    }
    if (!settled([&] { return stack->currentWidget() == native; }) || native->findChild<QWidget*>(QStringLiteral("radioSettingsPage")) == nullptr ||
        native->findChild<QWidget*>(QStringLiteral("radioWorkspaceRoot")) == nullptr)
    {
        return fail("With the station on this PC the Radio tab must show the PC's radio page, unchanged.");
    }
    if (controller.apply_modem_radio({}, 0U).status != ModuleStatus::unsupported)
    {
        return fail("A modem radio setup must be refused while the station runs on this PC.");
    }
    return 0;
}
#endif

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    if (const auto result = check_without_records(); result != 0)
    {
        return result;
    }
    if (const auto result = check_records_and_choices(); result != 0)
    {
        return result;
    }
    if (const auto result = check_blocked_refused_and_answered(); result != 0)
    {
        return result;
    }
#if defined(TERMINAL_ALE_REMOTE_LIBRARY)
    if (const auto result = check_window_routing(); result != 0)
    {
        return result;
    }
#endif
    return 0;
}
