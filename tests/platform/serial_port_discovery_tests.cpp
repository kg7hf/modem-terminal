/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "platform/serial_port_discovery.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Serial inventory keeps every COM port in numeric order without profile filtering", "[serial-discovery]")
{
    constexpr wchar_t names[] = L"COM8\0COM3\0COM10\0COM2\0COM256\0COM4\0COM5\0COM3\0LPT1\0COMx\0COM9extra\0COM\0COM42949672960\0\0";
    const auto ports = modem_app::serial_discovery_detail::ports_from_dos_names(names);
    REQUIRE(ports);
    CHECK(ports.value() == std::vector<std::string>{"COM2", "COM3", "COM4", "COM5", "COM8", "COM10", "COM256"});
}

TEST_CASE("Serial inventory distinguishes an empty list from an incomplete query", "[serial-discovery]")
{
    constexpr wchar_t empty[] = L"\0";
    const auto ports = modem_app::serial_discovery_detail::ports_from_dos_names(empty);
    REQUIRE(ports);
    CHECK(ports.value().empty());
    constexpr wchar_t truncated[] = {L'C', L'O', L'M', L'4'};
    CHECK_FALSE(modem_app::serial_discovery_detail::ports_from_dos_names(truncated));
    constexpr wchar_t missing_end[] = {L'C', L'O', L'M', L'4', L'\0'};
    CHECK_FALSE(modem_app::serial_discovery_detail::ports_from_dos_names(missing_end));
}
