/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The remembered global TX selection is independent of operational readiness.
// The strict atomic codec defaults ON only for a missing or unconfigured file.
#include "tx_permission_store.hpp"

#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

namespace
{

using modem_app::terminal::TxPermissionDraft;
using modem_app::terminal::load_tx_permission;
using modem_app::terminal::save_tx_permission;

[[nodiscard]] std::string read_all(const std::filesystem::path& path)
{
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

void write_all(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

TEST_CASE("the TX permission round trips and defaults enabled", "[standalone-terminal][standalone-st04][global-tx]")
{
    modem_system_test::ScratchDirectory scratch{"tx-permission-roundtrip"};
    const auto path = scratch.path() / "tx-permission.txt";

    // The default is ON: an absent file and a default draft agree, so an
    // first-use profile gets the user-requested global permission.
    const auto absent = load_tx_permission(scratch.path() / "never-written.txt");
    REQUIRE(absent.has_value());
    CHECK(absent.value().enabled);
    CHECK(absent.value() == TxPermissionDraft{});

    const TxPermissionDraft off{false};
    REQUIRE(save_tx_permission(path, off).is_ok());
    CHECK(read_all(path) == "modem-terminal tx-permission v1\n0\n");
    const auto loaded = load_tx_permission(path);
    REQUIRE(loaded.has_value());
    CHECK_FALSE(loaded.value().enabled);

    const TxPermissionDraft on{true};
    REQUIRE(save_tx_permission(path, on).is_ok());
    CHECK(read_all(path) == "modem-terminal tx-permission v1\n1\n");
    const auto reloaded = load_tx_permission(path);
    REQUIRE(reloaded.has_value());
    CHECK(reloaded.value().enabled);

    // An empty path is a valid no-op, and loading it answers the default.
    CHECK(save_tx_permission(std::filesystem::path{}, off).is_ok());
    const auto empty = load_tx_permission(std::filesystem::path{});
    REQUIRE(empty.has_value());
    CHECK(empty.value().enabled);
}

TEST_CASE("a malformed TX permission answers the exact error and is never rewritten", "[standalone-terminal][standalone-st04][global-tx]")
{
    modem_system_test::ScratchDirectory scratch{"tx-permission-malformed"};
    const auto path = scratch.path() / "tx-permission.txt";

    for (const std::string_view bad : {std::string_view{"something else entirely\n1\n"},                 // wrong header
                                       std::string_view{"modem-terminal tx-permission v1\n"},            // missing value line
                                       std::string_view{"modem-terminal tx-permission v1\n2\n"},         // not a boolean
                                       std::string_view{"modem-terminal tx-permission v1\nyes\n"},       // not 0/1
                                       std::string_view{"modem-terminal tx-permission v1\n1\nextra\n"}}) // trailing content
    {
        write_all(path, bad);
        const auto refused = load_tx_permission(path);
        CHECK_FALSE(refused.has_value());
        // The refusal never repaired or replaced what is on disk.
        CHECK(read_all(path) == bad);
    }
}

} // namespace
