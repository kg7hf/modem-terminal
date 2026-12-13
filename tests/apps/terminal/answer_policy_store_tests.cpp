/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The automatic-answer preference persists on its own, defaults ON (the
// behavior every existing profile already has), and its codec arms nothing:
// loading, saving and every error path only ever read or replace one small
// text file.
#include "answer_policy_store.hpp"

#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>

namespace
{

using modem_app::terminal::AnswerPolicyDraft;
using modem_app::terminal::load_answer_policy;
using modem_app::terminal::save_answer_policy;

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

TEST_CASE("the answer policy round trips and defaults to answering", "[standalone-terminal][standalone-v103]")
{
    modem_system_test::ScratchDirectory scratch{"answer-policy-roundtrip"};
    const auto path = scratch.path() / "answer-policy.txt";

    // The default is ON: an absent file and a default draft agree, so an
    // existing profile keeps its eligible-reply behavior untouched.
    const auto absent = load_answer_policy(scratch.path() / "never-written.txt");
    REQUIRE(absent.has_value());
    CHECK(absent.value().auto_answer);
    CHECK(absent.value() == AnswerPolicyDraft{});

    const AnswerPolicyDraft off{false};
    REQUIRE(save_answer_policy(path, off).is_ok());
    CHECK(read_all(path) == "modem-terminal answer-policy v1\n0\n");
    const auto loaded = load_answer_policy(path);
    REQUIRE(loaded.has_value());
    CHECK_FALSE(loaded.value().auto_answer);

    const AnswerPolicyDraft on{true};
    REQUIRE(save_answer_policy(path, on).is_ok());
    CHECK(read_all(path) == "modem-terminal answer-policy v1\n1\n");
    const auto reloaded = load_answer_policy(path);
    REQUIRE(reloaded.has_value());
    CHECK(reloaded.value().auto_answer);

    // An empty path is a valid no-op, and loading it answers the default.
    CHECK(save_answer_policy(std::filesystem::path{}, off).is_ok());
    const auto empty = load_answer_policy(std::filesystem::path{});
    REQUIRE(empty.has_value());
    CHECK(empty.value().auto_answer);
}

TEST_CASE("a malformed answer policy answers the exact error and is never rewritten", "[standalone-terminal][standalone-v103]")
{
    modem_system_test::ScratchDirectory scratch{"answer-policy-malformed"};
    const auto path = scratch.path() / "answer-policy.txt";

    for (const std::string_view bad : {std::string_view{"something else entirely\n1\n"},                 // wrong header
                                       std::string_view{"modem-terminal answer-policy v1\n"},            // missing value line
                                       std::string_view{"modem-terminal answer-policy v1\n2\n"},         // not a boolean
                                       std::string_view{"modem-terminal answer-policy v1\nyes\n"},       // not 0/1
                                       std::string_view{"modem-terminal answer-policy v1\n1\nextra\n"}}) // trailing content
    {
        write_all(path, bad);
        const auto refused = load_answer_policy(path);
        CHECK_FALSE(refused.has_value());
        // The refusal never repaired or replaced what is on disk.
        CHECK(read_all(path) == bad);
    }
}

} // namespace
