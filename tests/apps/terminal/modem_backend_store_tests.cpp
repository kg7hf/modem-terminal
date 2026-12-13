/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Backend preference storage is portable and never opens a modem.
#include "modem_backend_store.hpp"
#include "tests/support/scratch_directory.hpp"
#include <catch2/catch_test_macros.hpp>
#include <fstream>

namespace modem_app::terminal
{
TEST_CASE("The modem settings file round trips and refuses anything it does not understand", "[remote-serial][modem-tab]")
{
    const auto text = serialize_modem_backend({ModemBackend::embedded, "COM9"});
    CHECK(text == "backend=embedded\nport=COM9\n");
    const auto loaded = parse_modem_backend(text);
    CHECK(loaded.error.empty());
    CHECK(loaded.settings == ModemBackendSettings{ModemBackend::embedded, "COM9"});
    CHECK(parse_modem_backend("").settings == ModemBackendSettings{});
    // A damaged file never selects the modem by accident.
    for (const char* bad : {"backend=modem\n", "backend=embedded\nbackend=local\n", "port=COM 9\n", "backend\n", "colour=red\n"})
    {
        const auto result = parse_modem_backend(bad);
        INFO(bad);
        CHECK_FALSE(result.error.empty());
        CHECK(result.settings.backend == ModemBackend::local);
    }
    CHECK(valid_port_name("COM9"));
    CHECK(valid_port_name("COM12"));
    CHECK_FALSE(valid_port_name(""));
    CHECK_FALSE(valid_port_name("COM9;rm"));
    CHECK_FALSE(valid_port_name(std::string(40U, 'A')));
}

TEST_CASE("The modem settings are saved to their file and read back, and a missing file means this PC", "[remote-serial][modem-tab]")
{
    const modem_system_test::ScratchDirectory directory{"modem backend"};
    const auto file = directory.path() / "modem-backend-v1.conf";
    CHECK(load_modem_backend(file).settings == ModemBackendSettings{});
    CHECK(load_modem_backend(file).error.empty());
    CHECK(save_modem_backend(file, {ModemBackend::embedded, "COM9"}).empty());
    CHECK(load_modem_backend(file).settings == ModemBackendSettings{ModemBackend::embedded, "COM9"});
    CHECK(save_modem_backend(file, {ModemBackend::local, "COM9"}).empty());
    CHECK(load_modem_backend(file).settings.backend == ModemBackend::local);
}

TEST_CASE("Backend settings reads are bounded and failed saves preserve the saved choice", "[remote-serial][modem-tab]")
{
    const modem_system_test::ScratchDirectory directory{"modem backend limits"};
    const auto file = directory.path() / "backend.conf";
    auto text = serialize_modem_backend({ModemBackend::embedded, "COM9"});
    text.resize(512U, '\n');
    { std::ofstream output{file, std::ios::binary}; output << text; }
    REQUIRE(load_modem_backend(file).error.empty());
    { std::ofstream output{file, std::ios::binary | std::ios::app}; output << '\n'; }
    const auto oversized = load_modem_backend(file);
    CHECK(oversized.error == "The modem settings file is too large (maximum 512 bytes).");
    CHECK(oversized.settings.backend == ModemBackend::local);
    REQUIRE(save_modem_backend(file, {ModemBackend::local, "COM3"}).empty());
    REQUIRE(save_modem_backend(file, {ModemBackend::embedded, "COM9"}).empty());
    CHECK_FALSE(save_modem_backend(file, {ModemBackend::local, "bad port"}).empty());
    CHECK(load_modem_backend(file).settings == ModemBackendSettings{ModemBackend::embedded, "COM9"});
    CHECK(load_modem_backend(directory.path()).error == "The modem settings file could not be read.");
    CHECK_FALSE(save_modem_backend(directory.path(), {}).empty());
    CHECK(load_modem_backend(file).settings == ModemBackendSettings{ModemBackend::embedded, "COM9"});
}


} // namespace modem_app::terminal
