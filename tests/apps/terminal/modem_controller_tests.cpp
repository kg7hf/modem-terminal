/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Modem tab's controller side: where the station runs, the saved choice, and the
// connection to an embedded modem through the loaded remote station module. Nothing here
// opens a real serial port except the hidden hardware case, which is run by name.
#include "modem_backend_store.hpp"
#include "operator_controller.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <thread>

namespace modem_app::terminal
{
namespace
{

using namespace std::chrono_literals;

template <typename Predicate> bool settled(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    do
    {
        if (predicate())
        {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

OperatorProviders embedded_providers(const std::filesystem::path& settings_file)
{
    OperatorProviders providers{};
    providers.station_module_remote = TERMINAL_ALE_REMOTE_LIBRARY;
    providers.modem_backend = settings_file;
    providers.embedded_modem = true;
    return providers;
}

} // namespace

TEST_CASE("The Modem tab retains load and save failures until a successful save", "[remote-serial][modem-tab]")
{
    const modem_system_test::ScratchDirectory directory{"modem backend warning"};
    const auto file = directory.path() / "backend.conf";
    { std::ofstream output{file}; output << "backend=damaged\n"; }
    OperatorProviders providers{};
    providers.modem_backend = file;
    // main hands the same read to the controller that selected local fallback.
    providers.modem_backend_loaded = load_modem_backend(file);
    OperatorController controller(providers);
    CHECK(controller.modem_snapshot().running == ModemBackend::local);
    CHECK_FALSE(controller.modem_snapshot().settings_error.empty());
    REQUIRE(controller.remember_modem_backend({ModemBackend::local, "COM3"}).empty());
    CHECK(controller.modem_snapshot().settings_error.empty());
    std::filesystem::remove(file);
    std::filesystem::create_directory(file);
    REQUIRE_FALSE(controller.remember_modem_backend({ModemBackend::local, "COM9"}).empty());
    CHECK(controller.modem_snapshot().saved.port == "COM3");
    CHECK_FALSE(controller.modem_snapshot().settings_error.empty());
    std::filesystem::remove(file);
    REQUIRE(controller.remember_modem_backend({ModemBackend::local, "COM9"}).empty());
    CHECK(controller.modem_snapshot().settings_error.empty());
    CHECK(controller.modem_snapshot().saved.port == "COM9");
}

TEST_CASE("A run on this PC shows the Modem tab as not in use and refuses connection", "[remote-serial][modem-tab]")
{
    OperatorController controller({});
    const auto panel = controller.modem_snapshot();
    CHECK(panel.running == ModemBackend::local);
    CHECK_FALSE(panel.connect.available);
    CHECK_FALSE(panel.set_receive.available);
    CHECK(controller.connect_modem("COM9").status == ModuleStatus::unsupported);
    CHECK(controller.set_modem_receive(true).status == ModuleStatus::unsupported);
    CHECK_FALSE(controller.embedded_modem());
    REQUIRE(settled([&] { return controller.snapshot_after(0U).has_value(); }));
    CHECK_FALSE(controller.snapshot_after(0U)->station_on_modem); // The ALE tab shows the station on this PC.
}

TEST_CASE("The embedded choice is saved only when the package offers the modem, and only with a valid port", "[remote-serial][modem-tab]")
{
    const modem_system_test::ScratchDirectory directory{"modem choice"};
    const auto file = directory.path() / "modem-backend-v1.conf";
    OperatorProviders without;
    without.modem_backend = file;
    OperatorController plain(std::move(without));
    CHECK_FALSE(plain.remember_modem_backend({ModemBackend::embedded, "COM9"}).empty()); // No provider shipped.
    CHECK(plain.remember_modem_backend({ModemBackend::local, "COM9"}).empty());

    auto providers = embedded_providers(file);
    providers.embedded_modem = false; // This run is on the PC; the package still offers the modem.
    OperatorController controller(std::move(providers));
    CHECK(controller.remember_modem_backend({ModemBackend::embedded, "COM9"}).empty());
    CHECK_FALSE(controller.remember_modem_backend({ModemBackend::embedded, "COM 9"}).empty());
    CHECK(load_modem_backend(file).settings == ModemBackendSettings{ModemBackend::embedded, "COM9"});
    const auto panel = controller.modem_snapshot();
    CHECK(panel.running == ModemBackend::local); // A run is never moved under the operator.
    CHECK(panel.saved.backend == ModemBackend::embedded);
    CHECK(panel.embedded_offered);
}

TEST_CASE("An embedded run starts unconnected, sends nothing, and says why the station is unavailable", "[remote-serial][modem-tab]")
{
    const modem_system_test::ScratchDirectory directory{"modem unconnected"};
    OperatorController controller(embedded_providers(directory.path() / "modem-backend-v1.conf"));
    REQUIRE(settled([&] { return controller.modem_snapshot().revision != 0U; }));
    const auto panel = controller.modem_snapshot();
    CHECK(panel.running == ModemBackend::embedded);
    CHECK(panel.phase == RemoteLinkPhase::idle);
    CHECK(panel.connect.available);
    CHECK_FALSE(panel.disconnect.available);
    CHECK_FALSE(panel.set_receive.available);
    CHECK(panel.summary == "Modem: not connected");
    // The ALE tab says where the station runs.
    const auto screen = controller.snapshot_after(0U);
    REQUIRE(screen.has_value());
    CHECK(screen->station_on_modem);
    CHECK(screen->station_source == "Embedded modem");
    CHECK(screen->station_detail == "Modem: not connected");
    // The ALE screen's station actions say to connect, and never ask for PC Audio or Radio.
    const auto station = controller.station_snapshot_after(0U);
    REQUIRE(station.has_value());
    for (const auto& action : station->actions)
    {
        CHECK_FALSE(action.available);
        CHECK(action.reason == "Connect to the modem on the Modem tab.");
    }
}

TEST_CASE("Disable TX reports that it could not reach an unconnected modem", "[remote-serial][modem-tab][tx-failure]")
{
    const modem_system_test::ScratchDirectory directory{"modem disable unavailable"};
    auto providers = embedded_providers(directory.path() / "backend.conf");
    providers.tx_permission = directory.path() / "tx.conf";
    OperatorController controller{providers};
    REQUIRE(settled([&] { return controller.modem_snapshot().revision != 0U; }));
    REQUIRE(controller.set_transmit_enabled(false).status == ModuleStatus::ok); // queued for the worker
    REQUIRE(settled(
        [&]
        {
            const auto view = controller.station_snapshot_after(0U);
            return view && !view->transmit_permission_fault.empty();
        }));
    const auto view = controller.station_snapshot_after(0U);
    CHECK(view->transmit_permission_fault.find("Disable TX") != std::string::npos);
    CHECK(view->transmit_permission_fault.find("not") != std::string::npos);
    CHECK(controller.modem_snapshot().phase == RemoteLinkPhase::idle);
}

TEST_CASE("Connecting to a port that does not exist fails clearly and can be tried again", "[remote-serial][modem-tab]")
{
    const modem_system_test::ScratchDirectory directory{"modem connect failure"};
    OperatorController controller(embedded_providers(directory.path() / "modem-backend-v1.conf"));
    REQUIRE(settled([&] { return controller.modem_snapshot().revision != 0U; }));
    CHECK(controller.connect_modem("").status == ModuleStatus::invalid);
    REQUIRE(controller.connect_modem("COM_NO_SUCH_PORT").status == ModuleStatus::ok);
    REQUIRE(settled([&] { return controller.modem_snapshot().phase == RemoteLinkPhase::failed; }));
    auto panel = controller.modem_snapshot();
    CHECK(panel.port == "COM_NO_SUCH_PORT");
    CHECK(panel.diagnostic.find("The port does not exist") != std::string::npos);
    CHECK(panel.summary == "Modem: connection lost");
    CHECK(panel.connect.available); // The connection ended; it can be made again.
    CHECK_FALSE(panel.set_receive.available);
    CHECK(controller.set_modem_receive(true).status == ModuleStatus::unavailable);
    REQUIRE(controller.connect_modem("COM_NO_SUCH_PORT_2").status == ModuleStatus::ok);
    REQUIRE(settled([&] { return controller.modem_snapshot().port == "COM_NO_SUCH_PORT_2"; }));
    // Disconnect with nothing connected is harmless.
    CHECK(controller.disconnect_modem().status == ModuleStatus::ok);
}

TEST_CASE("The station moves between this PC and the modem without a restart, and only when idle", "[remote-serial][modem-tab]")
{
    const modem_system_test::ScratchDirectory directory{"modem switch"};
    auto providers = embedded_providers(directory.path() / "modem-backend-v1.conf");
    providers.station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY;
    OperatorController controller(std::move(providers));
    REQUIRE(settled([&] { return controller.modem_snapshot().revision != 0U; }));
    REQUIRE(controller.embedded_modem());
    CHECK(controller.switch_modem_backend().status == ModuleStatus::ok); // Already where the saved choice says.

    // To this PC: the modem is not connected, so the embedded station is retired and the
    // local one started in the same running terminal.
    REQUIRE(controller.remember_modem_backend({ModemBackend::local, {}}).empty());
    REQUIRE(controller.switch_modem_backend().status == ModuleStatus::ok);
    REQUIRE(settled([&] { return !controller.embedded_modem() && controller.modem_snapshot().running == ModemBackend::local; }));
    REQUIRE(settled([&] { return controller.snapshot_after(0U).has_value() && !controller.snapshot_after(0U)->station_on_modem; }));
    CHECK(controller.modem_snapshot().summary == "Station: this PC");
    CHECK(controller.connect_modem("COM9").status == ModuleStatus::unsupported);

    // And back to the modem.
    REQUIRE(controller.remember_modem_backend({ModemBackend::embedded, {}}).empty());
    REQUIRE(controller.switch_modem_backend().status == ModuleStatus::ok);
    REQUIRE(settled([&] { return controller.embedded_modem() && controller.modem_snapshot().running == ModemBackend::embedded && controller.modem_snapshot().phase == RemoteLinkPhase::idle; }));
    REQUIRE(settled([&] { return controller.snapshot_after(0U).has_value() && controller.snapshot_after(0U)->station_on_modem; }));
    CHECK(controller.modem_snapshot().connect.available);
    CHECK(controller.modem_snapshot().summary == "Modem: not connected");
}

TEST_CASE("An unconnected modem's radio is shown as the modem's, offers no setup and takes none", "[remote-serial][modem-tab][modem-radio]")
{
    const modem_system_test::ScratchDirectory directory{"modem radio unconnected"};
    OperatorController controller(embedded_providers(directory.path() / "modem-backend-v1.conf"));
    REQUIRE(settled([&] { return controller.modem_radio_snapshot().embedded; }));
    const auto pc_radio = controller.radio_snapshot_after(0U);
    const auto panel = controller.modem_radio_snapshot();
    CHECK(panel.target == "Embedded modem (not connected)");
    CHECK(panel.radio.availability == ModemRadioAvailability::not_connected);
    CHECK_FALSE(panel.radio.have_info);
    CHECK_FALSE(panel.radio.can_apply);
    CHECK(panel.radio.apply_blocked == "Connect to the modem to set up its radio.");
    CHECK(panel.status == "Connect to the modem on the Modem tab. Its radio is read when it answers.");
    CHECK(panel.saved.empty()); // Nothing is shown as saved or in use that the modem did not report.
    CHECK(panel.binding.empty());

    // A setup is refused at the press, with the reason, and a refresh has nothing to read.
    station::RadioSetup setup{};
    setup.model = 1U;
    setup.baud = 19200U;
    setup.stop_bits = 1U;
    setup.civ_address = std::uint8_t{0x7CU};
    const auto refused = controller.apply_modem_radio(setup, panel.radio.edit_scope);
    CHECK(refused.status == ModuleStatus::unavailable);
    CHECK(refused.detail == "Connect to the modem to set up its radio.");
    controller.refresh_modem_radio();
    std::this_thread::sleep_for(300ms);
    const auto later = controller.modem_radio_snapshot();
    CHECK(later.revision == panel.revision); // At rest nothing is read and nothing is republished.
    CHECK(later.radio.apply_phase == ModemRadioApplyPhase::none);

    // The radio module of this PC was asked for nothing.
    const auto pc_radio_after = controller.radio_snapshot_after(0U);
    REQUIRE(pc_radio.has_value() == pc_radio_after.has_value());
    if (pc_radio && pc_radio_after)
    {
        CHECK(pc_radio->revision == pc_radio_after->revision);
        CHECK(pc_radio->state == pc_radio_after->state);
    }
}

TEST_CASE("The modem's radio panel follows the station between this PC and the modem", "[remote-serial][modem-tab][modem-radio]")
{
    const modem_system_test::ScratchDirectory directory{"modem radio switch"};
    auto providers = embedded_providers(directory.path() / "modem-backend-v1.conf");
    providers.station_module = std::filesystem::current_path() / TERMINAL_ALE_LOCAL_LIBRARY;
    OperatorController controller(std::move(providers));
    REQUIRE(settled([&] { return controller.modem_radio_snapshot().embedded; }));
    const auto on_modem = controller.modem_radio_snapshot();

    // On this PC there is no modem radio: the panel says so, and both commands are refused or idle.
    REQUIRE(controller.remember_modem_backend({ModemBackend::local, {}}).empty());
    REQUIRE(controller.switch_modem_backend().status == ModuleStatus::ok);
    REQUIRE(settled([&] { return !controller.modem_radio_snapshot().embedded; }));
    const auto on_pc = controller.modem_radio_snapshot();
    CHECK(on_pc.revision != on_modem.revision);
    CHECK(on_pc.target.empty());
    CHECK_FALSE(on_pc.radio.have_info);
    CHECK_FALSE(on_pc.radio.can_apply);
    const auto refused = controller.apply_modem_radio({}, on_pc.radio.edit_scope);
    CHECK(refused.status == ModuleStatus::unsupported);
    CHECK_FALSE(refused.detail.empty());
    controller.refresh_modem_radio();
    std::this_thread::sleep_for(200ms);
    CHECK(controller.modem_radio_snapshot().revision == on_pc.revision);

    // Back on the modem: the modem's panel again, and a draft from before the move is stale.
    REQUIRE(controller.remember_modem_backend({ModemBackend::embedded, {}}).empty());
    REQUIRE(controller.switch_modem_backend().status == ModuleStatus::ok);
    REQUIRE(settled([&] { return controller.modem_radio_snapshot().embedded; }));
    const auto back = controller.modem_radio_snapshot();
    CHECK(back.radio.availability == ModemRadioAvailability::not_connected);
    CHECK(controller.apply_modem_radio({}, on_modem.radio.edit_scope).status != ModuleStatus::ok);
}

// Hidden: run by name with TERMINAL_REMOTE_PORT set to the COM port of a modem. The real
// controller connects, shows the modem's identity, state and operations, and disconnects.
// It never turns receive on or changes a setting.
TEST_CASE("A real modem is connected through the controller and shown on the Modem tab", "[.][remote-serial][hardware][modem-tab]")
{
    const char* port = std::getenv("TERMINAL_REMOTE_PORT");
    REQUIRE(port != nullptr);
    const modem_system_test::ScratchDirectory directory{"modem hardware"};
    OperatorController controller(embedded_providers(directory.path() / "modem-backend-v1.conf"));
    REQUIRE(settled([&] { return controller.modem_snapshot().revision != 0U; }));
    REQUIRE(controller.connect_modem(port).status == ModuleStatus::ok);
    REQUIRE(settled([&] { return controller.modem_snapshot().phase == RemoteLinkPhase::connected && controller.modem_snapshot().have_state; }));
    const auto panel = controller.modem_snapshot();
    std::printf("summary: %s\n", panel.summary.c_str());
    std::printf("device %s firmware '%s' station '%s' utc %d\n", panel.device_id.c_str(), panel.firmware.c_str(), panel.station_revision.c_str(), panel.utc_synchronized ? 1 : 0);
    for (const auto& operation : panel.operations)
    {
        std::printf("  offers: %s\n", operation.c_str());
    }
    for (const auto& line : panel.state_lines)
    {
        std::printf("  state: %s\n", line.c_str());
    }
    std::printf("receive switch: %s %s\n", panel.set_receive.available ? "available" : "unavailable", panel.set_receive.reason.c_str());
    std::printf("resume: %s %s (holding %d)\n", panel.resume.available ? "available" : "unavailable", panel.resume.reason.c_str(), panel.holding ? 1 : 0);
    CHECK(panel.have_modem);
    CHECK_FALSE(panel.operations.empty());
    const auto station = controller.station_snapshot_after(0U);
    REQUIRE(station.has_value());
    for (std::size_t index = 0U; index < station->actions.size(); ++index)
    {
        std::printf("  action %zu: %s %s\n", index, station->actions[index].available ? "available" : "unavailable", station->actions[index].reason.c_str());
    }
    REQUIRE(controller.disconnect_modem().status == ModuleStatus::ok);
    REQUIRE(settled([&] { return controller.modem_snapshot().phase == RemoteLinkPhase::closed; }));
    std::printf("after disconnect: %s\n", controller.modem_snapshot().summary.c_str());
}

} // namespace modem_app::terminal
