/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// F03: the saved-contacts directory round trips through the atomic writer,
// rejects what the rules forbid with the file untouched, and answers the
// host's empty default for a missing file - all on a scratch directory of its
// own, no device or UI anywhere.
#include "shared/station/contact_directory.hpp"

#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

namespace
{

using modem_app::terminal::AleContact;
using modem_app::terminal::contact_directory_capacity;
using modem_app::terminal::ContactDirectory;
using modem_app::terminal::load_contact_directory;
using modem_app::terminal::save_contact_directory;
using modem_app::terminal::validate_contact_directory;

[[nodiscard]] std::string read_all(const std::filesystem::path& path)
{
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

TEST_CASE("contacts round trip with labels, empty labels and the capacity boundary", "[standalone-terminal][standalone-f03]")
{
    modem_system_test::ScratchDirectory scratch{"contact-roundtrip"};
    const auto path = scratch.path() / "contacts.txt";

    ContactDirectory contacts{};
    contacts.push_back({"BRAVO", "Caf\xC3\xA9"});
    contacts.push_back({"NORTH7", ""});                          // label optional
    contacts.push_back({"K7ABC", "club | net ? [exact bytes]"}); // labels need no escaping
    REQUIRE(save_contact_directory(path, contacts).is_ok());

    const auto loaded = load_contact_directory(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded.value() == contacts);

    // The capacity boundary saves and loads exactly; one more never writes.
    ContactDirectory full{};
    for (std::size_t index = 0U; index < contact_directory_capacity; ++index)
    {
        full.push_back({"A" + std::to_string(index), ""});
    }
    REQUIRE(save_contact_directory(path, full).is_ok());
    const auto reloaded = load_contact_directory(path);
    REQUIRE(reloaded.has_value());
    CHECK(reloaded.value().size() == contact_directory_capacity);

    auto over = full;
    over.push_back({"OVERFLOW", ""});
    const auto before = read_all(path);
    CHECK_FALSE(save_contact_directory(path, over).is_ok());
    CHECK(read_all(path) == before); // the previous valid file is untouched

    // Deleting the last contact survives a restart: an empty directory saved
    // to a REAL path persists as empty, never as the old content.
    REQUIRE(save_contact_directory(path, ContactDirectory{}).is_ok());
    const auto emptied = load_contact_directory(path);
    REQUIRE(emptied.has_value());
    CHECK(emptied.value().empty());
}

TEST_CASE("a missing file is the host's empty default and a malformed one is not rewritten", "[standalone-terminal][standalone-f03]")
{
    modem_system_test::ScratchDirectory scratch{"contact-missing"};
    const auto absent = load_contact_directory(scratch.path() / "never-written.txt");
    REQUIRE(absent.has_value());
    CHECK(absent.value().empty());

    const auto empty_path = load_contact_directory(std::filesystem::path{});
    REQUIRE(empty_path.has_value());
    CHECK(empty_path.value().empty());

    // An empty save path is a valid no-op, like the Audio settings store.
    const ContactDirectory one{{"BRAVO", ""}};
    CHECK(save_contact_directory(std::filesystem::path{}, one).is_ok());

    const auto path = scratch.path() / "malformed.txt";
    {
        std::ofstream file{path, std::ios::binary};
        file << "not a contacts file\nBRAVO hello\n";
    }
    const auto before = read_all(path);
    const auto loaded = load_contact_directory(path);
    REQUIRE_FALSE(loaded.has_value());
    CHECK(read_all(path) == before); // load never modifies the file

    // Invalid CONTENT behind a valid header is an error too, not a repair.
    {
        std::ofstream file{path, std::ios::binary};
        file << "modem-terminal contacts v1\nlowercase bad address\n";
    }
    const auto invalid_body = load_contact_directory(path);
    REQUIRE_FALSE(invalid_body.has_value());

    const std::string invalid_utf8{"modem-terminal contacts v1\nBRAVO \xFF\n"};
    {
        std::ofstream file{path, std::ios::binary};
        file << invalid_utf8;
    }
    CHECK_FALSE(load_contact_directory(path).has_value());
    CHECK(read_all(path) == invalid_utf8);
}

TEST_CASE("the directory rule rejects duplicates, bad addresses and oversize labels", "[standalone-terminal][standalone-f03]")
{
    CHECK(validate_contact_directory({}).is_ok()); // empty is a valid directory

    ContactDirectory duplicate{{"BRAVO", "one"}, {"BRAVO", "two"}};
    CHECK_FALSE(validate_contact_directory(duplicate).is_ok());

    for (const auto* address : {"", "lowercase", "WITH SPACE", "TOOLONGADDRESS16", "HY-PHEN"})
    {
        ContactDirectory bad{{address, ""}};
        CHECK_FALSE(validate_contact_directory(bad).is_ok());
    }

    ContactDirectory oversize{{"BRAVO", std::string(64U, 'L')}};
    CHECK_FALSE(validate_contact_directory(oversize).is_ok());
    ContactDirectory control{{"BRAVO", std::string{"line\nbreak"}}};
    CHECK_FALSE(validate_contact_directory(control).is_ok());
    ContactDirectory at_limit{{"BRAVO", std::string(63U, 'L')}};
    CHECK(validate_contact_directory(at_limit).is_ok());

    // An invalid directory never reaches the disk at all.
    modem_system_test::ScratchDirectory scratch{"contact-invalid-save"};
    const auto path = scratch.path() / "contacts.txt";
    CHECK_FALSE(save_contact_directory(path, duplicate).is_ok());
    CHECK_FALSE(std::filesystem::exists(path));
}

} // namespace
