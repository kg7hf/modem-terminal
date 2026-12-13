/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The operator's saved radio setup: what is stored, what is refused, and that a
// failed save keeps the last good file. No port is opened anywhere here.
#include "radio_settings_store.hpp"

#include "radio_models.hpp"

#include "platform/file_io.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <string>
#include <string_view>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;
using modem_system_test::ScratchDirectory;

[[nodiscard]] RadioSetupDraft supported(std::string device = "COM4")
{
    RadioSetupDraft setup{};
    setup.model_id = "icom-ic9100";
    setup.device = std::move(device);
    setup.civ_address = std::uint8_t{0x7CU};
    setup.baud = 19200U;
    return setup;
}

[[nodiscard]] std::string contents(const std::filesystem::path& path)
{
    std::array<char, 2048U> buffer{};
    const auto read = modem_app::read_text_file(path, buffer);
    REQUIRE(read);
    return {buffer.data(), read.value()};
}

void write(const std::filesystem::path& path, std::string_view text)
{
    REQUIRE(modem_app::write_text_file_atomic(path, text).is_ok());
}

TEST_CASE("Only the setup the IC-9100 provider applies is valid", "[standalone-terminal][operator-preferences]")
{
    CHECK(valid_radio_setup(supported()));
    auto no_address = supported();
    no_address.civ_address.reset();
    CHECK(valid_radio_setup(no_address));
    auto slow = supported();
    slow.baud = 9600U;
    CHECK(valid_radio_setup(slow));
    CHECK(valid_radio_setup(supported(std::string(31U, 'P'))));

    const auto refused = [](auto change)
    {
        auto setup = supported();
        change(setup);
        return !valid_radio_setup(setup);
    };
    CHECK(refused([](RadioSetupDraft& s) { s.model_id = "icom-ic7300"; }));
    CHECK(refused([](RadioSetupDraft& s) { s.device.clear(); }));
    CHECK(refused([](RadioSetupDraft& s) { s.device = std::string(32U, 'P'); }));
    CHECK(refused([](RadioSetupDraft& s) { s.device = std::string("CO\0M4", 5U); }));
    CHECK(refused([](RadioSetupDraft& s) { s.civ_address = std::uint8_t{0x94U}; }));
    CHECK(refused([](RadioSetupDraft& s) { s.baud = 4800U; }));
    CHECK(refused([](RadioSetupDraft& s) { s.framing = SerialFraming::n82; }));
    CHECK(refused([](RadioSetupDraft& s) { s.flow_control = SerialFlowControl::rts_cts; }));
    CHECK(refused([](RadioSetupDraft& s) { s.ptt = PttMethod::rts; }));
    CHECK(refused([](RadioSetupDraft& s) { s.ptt_device = "COM9"; }));
    CHECK(refused([](RadioSetupDraft& s) { s.data_input = "USB"; }));
    auto tuned = supported();
    tuned.tuner_control = true;
    CHECK(valid_radio_setup(tuned));
    CHECK(refused([](RadioSetupDraft& s) { s.antenna_switch = true; }));
}

TEST_CASE("A saved radio setup loads back exactly", "[standalone-terminal][operator-preferences]")
{
    const ScratchDirectory scratch{"radio-settings"};
    const auto path = scratch.path() / "nested" / "radio-v1.conf";
    CHECK(load_radio_settings(path).error() == ModuleStatus::empty);
    CHECK(load_radio_settings({}).error() == ModuleStatus::empty);

    auto tuned = supported();
    tuned.tuner_control = true;
    for (auto setup : {supported(), supported("/dev/ttyUSB0"), supported("COM 12 (USB CI-V)"), tuned})
    {
        REQUIRE(save_radio_settings(path, setup) == ModuleStatus::ok);
        const auto loaded = load_radio_settings(path);
        REQUIRE(loaded);
        CHECK(*loaded == setup);
        CHECK(contents(path).starts_with("radio-settings-3\n"));
    }
    auto defaulted = supported();
    defaulted.civ_address.reset();
    defaulted.baud = 9600U;
    REQUIRE(save_radio_settings(path, defaulted) == ModuleStatus::ok);
    REQUIRE(load_radio_settings(path));
    CHECK(*load_radio_settings(path) == defaulted);
    // An empty path stores nothing, as the Audio store does.
    CHECK(save_radio_settings({}, supported()) == ModuleStatus::ok);
}

[[nodiscard]] RadioSetupDraft ft817(std::string device = "COM13")
{
    RadioSetupDraft setup{};
    setup.model_id = "yaesu-ft817";
    setup.device = std::move(device);
    setup.baud = 4800U;
    setup.data_input = "DATA jack (DIG)";
    return setup;
}

TEST_CASE("Only the setup the FT-817 provider applies is valid", "[standalone-terminal][operator-preferences]")
{
    CHECK(valid_radio_setup(ft817()));
    for (const auto baud : {4800U, 9600U, 38400U})
    {
        auto setup = ft817();
        setup.baud = baud;
        CHECK(valid_radio_setup(setup));
    }
    auto microphone = ft817();
    microphone.data_input = "Microphone jack (USB)";
    CHECK(valid_radio_setup(microphone));

    const auto refused = [](auto change)
    {
        auto setup = ft817();
        change(setup);
        return !valid_radio_setup(setup);
    };
    CHECK(refused([](RadioSetupDraft& s) { s.baud = 19200U; }));
    CHECK(refused([](RadioSetupDraft& s) { s.baud = 2400U; }));
    CHECK(refused([](RadioSetupDraft& s) { s.data_input.clear(); }));
    CHECK(refused([](RadioSetupDraft& s) { s.data_input = "USB"; }));
    CHECK(refused([](RadioSetupDraft& s) { s.civ_address = std::uint8_t{0x7CU}; }));
    CHECK(refused([](RadioSetupDraft& s) { s.tuner_control = true; })); // the radio has no tuner
    CHECK(refused([](RadioSetupDraft& s) { s.framing = SerialFraming::n82; }));
    CHECK(refused([](RadioSetupDraft& s) { s.flow_control = SerialFlowControl::rts_cts; }));
    CHECK(refused([](RadioSetupDraft& s) { s.ptt = PttMethod::rts; }));
    CHECK(refused([](RadioSetupDraft& s) { s.ptt_device = "COM9"; }));
    CHECK(refused([](RadioSetupDraft& s) { s.antenna_switch = true; }));
    CHECK(refused([](RadioSetupDraft& s) { s.device.clear(); }));
}

TEST_CASE("The Radio tab names the radio the setup chose", "[standalone-terminal][operator-preferences]")
{
    CHECK(radio_display_name("icom-ic9100") == "Icom IC-9100 (CI-V)");
    CHECK(radio_display_name("yaesu-ft817") == "Yaesu FT-817 (CAT)");
    // A setup with no known model keeps showing the IC-9100, as before other radios were offered.
    CHECK(radio_display_name("") == "Icom IC-9100 (CI-V)");
    CHECK(radio_display_name("other-radio") == "Icom IC-9100 (CI-V)");
}

TEST_CASE("An FT-817 setup round-trips with its audio path, and an IC-9100 file from before still loads", "[standalone-terminal][operator-preferences]")
{
    const ScratchDirectory scratch{"radio-settings-ft817"};
    const auto path = scratch.path() / "radio-v1.conf";
    auto microphone = ft817("COM7");
    microphone.baud = 9600U;
    microphone.data_input = "Microphone jack (USB)";
    for (const auto& setup : {ft817(), microphone})
    {
        REQUIRE(save_radio_settings(path, setup) == ModuleStatus::ok);
        const auto loaded = load_radio_settings(path);
        REQUIRE(loaded);
        CHECK(*loaded == setup);
    }

    // Version 2 had no audio path and is read as the IC-9100 setup it always was.
    const std::string_view previous{"radio-settings-2\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n0 0 1\n1\n"};
    write(path, previous);
    const auto loaded = load_radio_settings(path);
    REQUIRE(loaded);
    CHECK(loaded->model_id == "icom-ic9100");
    CHECK(loaded->tuner_control);
    CHECK(loaded->data_input.empty());
    CHECK(contents(path) == previous);

    // An FT-817 file whose audio path is not one the provider offers is refused.
    write(path, "radio-settings-3\n\"yaesu-ft817\"\n\"COM13\"\n0\n4800\n0 0 1\n0\n\"USB\"\n");
    CHECK(load_radio_settings(path).error() == ModuleStatus::invalid);
}

TEST_CASE("A malformed or unsupported file is refused and left as it was", "[standalone-terminal][operator-preferences]")
{
    const ScratchDirectory scratch{"radio-settings-bad"};
    const auto path = scratch.path() / "radio-v1.conf";
    for (const std::string_view text : {
             std::string_view{""},
             std::string_view{"radio-settings-9\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n0 0 1\n"},  // unknown version
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n0 0 1\nEXTRA\n"}, // trailing data
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n0 0\n"},       // truncated
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 256\n19200\n0 0 1\n"},     // address out of range
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n2 124\n19200\n0 0 1\n"},     // bad presence flag
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n9 0 1\n"},     // framing out of range
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 124\n4800\n0 0 1\n"},      // unsupported speed
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 148\n19200\n0 0 1\n"},     // another address
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n0 0 2\n"},     // RTS keying
             std::string_view{"radio-settings-1\n\"other-radio\"\n\"COM4\"\n1 124\n19200\n0 0 1\n"},     // unsupported radio
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"\"\n1 124\n19200\n0 0 1\n"},         // no port
             std::string_view{"radio-settings-1\n\"icom-ic9100\"\n\"COM4COM4COM4COM4COM4COM4COM4COM4\"\n1 124\n19200\n0 0 1\n"}}) // 32-byte port
    {
        write(path, text);
        CHECK(load_radio_settings(path).error() == ModuleStatus::invalid);
        CHECK(contents(path) == text);
    }
    const std::string v2_prefix{"radio-settings-2\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n0 0 1\n"};
    for (const std::string_view fields : {"", "2", "-1", "4294967296", "1 5000", "1 EXTRA"})
    {
        const auto text = v2_prefix + std::string{fields} + "\n";
        write(path, text);
        CHECK(load_radio_settings(path).error() == ModuleStatus::invalid);
        CHECK(contents(path) == text);
    }
    // Version 1 remains readable and loading never rewrites its bytes or
    // silently enables the new automatic TX preparation policy.
    const std::string_view good{"radio-settings-1\n\"icom-ic9100\"\n\"COM4\"\n1 124\n19200\n0 0 1\n"};
    write(path, good);
    REQUIRE(load_radio_settings(path));
    CHECK(*load_radio_settings(path) == supported());
    CHECK_FALSE(load_radio_settings(path)->tuner_control);
    CHECK(contents(path) == good);
}

TEST_CASE("An unsupported setup is never saved and a failed save keeps the last good file", "[standalone-terminal][operator-preferences]")
{
    const ScratchDirectory scratch{"radio-settings-save"};
    const auto path = scratch.path() / "radio-v1.conf";
    REQUIRE(save_radio_settings(path, supported("COM4")) == ModuleStatus::ok);
    const auto saved = contents(path);

    auto unsupported = supported("COM5");
    unsupported.antenna_switch = true;
    CHECK(save_radio_settings(path, unsupported) == ModuleStatus::invalid);
    CHECK(contents(path) == saved);

    // A directory where the file should be: the replace fails, nothing is lost.
    const auto blocked = scratch.path() / "blocked.conf";
    std::filesystem::create_directories(blocked / "inside");
    CHECK(save_radio_settings(blocked, supported()) == ModuleStatus::failed);
    CHECK(std::filesystem::is_directory(blocked / "inside"));

    // A destination that cannot be replaced keeps its last saved contents.
#if defined(_WIN32)
    std::filesystem::permissions(path, std::filesystem::perms::owner_write | std::filesystem::perms::group_write | std::filesystem::perms::others_write,
                                 std::filesystem::perm_options::remove);
    CHECK(save_radio_settings(path, supported("COM7")) == ModuleStatus::failed);
    CHECK(contents(path) == saved);
    std::filesystem::permissions(path, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
#else
    if (::geteuid() != 0)
    {
        const auto folder = scratch.path();
        std::filesystem::permissions(folder, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);
        CHECK(save_radio_settings(path, supported("COM7")) == ModuleStatus::failed);
        CHECK(contents(path) == saved);
        std::filesystem::permissions(folder, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    }
#endif
    REQUIRE(load_radio_settings(path));
    CHECK(load_radio_settings(path)->device == "COM4");
}

} // namespace
} // namespace modem_test
