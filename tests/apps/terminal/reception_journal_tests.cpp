/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reception_journal.hpp"

#include "framework/identity.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace modem_app::terminal
{
namespace
{

using namespace std::chrono_literals;

template <typename Predicate> bool eventually(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do
    {
        if (predicate()) { return true; }
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

AleRxObservation heard_call()
{
    AleRxObservation observation{};
    observation.session = {44U, 2U};
    observation.kind = AleRxObservationKind::call;
    observation.source_kind = AudioSourceKind::device;
    observation.sequence = 9U;
    observation.sample_index = 48000U;
    observation.confirmed_frequency_hz = 18106000U;
    const auto utc = std::chrono::sys_days{std::chrono::year{2024}/1/2} + 3h + 4min + 5s + 123ms;
    observation.observed_utc_unix_milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(utc.time_since_epoch()).count();
    std::ranges::copy(std::string_view{"KG7HF"}, observation.origin_address.begin());
    std::ranges::copy(std::string_view{"W1AW"}, observation.destination_address.begin());
    observation.frame.emplace();
    observation.frame->origin_complete = true;
    observation.frame->destination_complete = true;
    observation.frame->conclusion = AleConclusion::tis;
    observation.frame->command_count = 1U;
    observation.frame->commands.front().kind = AleCommandKind::amd;
    observation.frame->commands.front().valid = true;
    std::ranges::copy(std::string_view{"PRIVATE AMD PAYLOAD"}, observation.frame->commands.front().text.begin());
    return observation;
}

void close(ReceptionJournal& journal)
{
    ModuleStatus status{ModuleStatus::busy};
    REQUIRE(eventually([&] { status = journal.stop(); return status != ModuleStatus::busy; }));
    REQUIRE(status == ModuleStatus::ok);
    CHECK_FALSE(journal.snapshot().active);
}

std::string read(const std::filesystem::path& path)
{
    std::ifstream file{path, std::ios::binary};
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

TEST_CASE("Reception journal writes live facts independently of diagnostic filtering", "[standalone-terminal][standalone-st04][reception-journal]")
{
    const modem_system_test::ScratchDirectory scratch{"reception journal"};
    ModuleRegistry registry;
    const auto diagnostic = registry.load(TERMINAL_LOGGING_TEST_LIBRARY);
    REQUIRE(diagnostic);
    const SessionStamp diagnostic_session{detail::issue_identity(), 1U};
    REQUIRE(registry.create(*diagnostic, diagnostic_session, ModuleRole::logging) == ModuleStatus::ok);
    REQUIRE(registry.start(*diagnostic) == ModuleStatus::ok);
    REQUIRE(registry.set_logging_filter(*diagnostic, diagnostic_session, LogLevel::off, LogCategory::audio) == ModuleStatus::ok);

    ReceptionJournal journal;
    const auto folder = scratch.path() / "Logs";
    CHECK_FALSE(std::filesystem::exists(folder));
    REQUIRE(journal.start(registry, TERMINAL_LOGGING_TEST_LIBRARY, folder) == ModuleStatus::ok);
    REQUIRE(eventually([&] { journal.poll(); return journal.snapshot().active; }));
    auto event = heard_call();
    journal.append(event);
    event.origin_address.fill('X'); // a queued record owns the original bytes

    event = heard_call();
    event.source_kind = AudioSourceKind::file;
    journal.append(event);
    event.source_kind = AudioSourceKind::device;
    event.kind = AleRxObservationKind::discontinuity;
    journal.append(event);
    event.kind = AleRxObservationKind::partial_frame;
    journal.append(event);
    event.kind = AleRxObservationKind::call;
    event.frame->chain_broken = true;
    journal.append(event);

    event = heard_call();
    event.kind = AleRxObservationKind::sounding;
    event.frame->conclusion = AleConclusion::twas;
    event.observed_utc_unix_milliseconds.reset();
    event.confirmed_frequency_hz.reset();
    event.declared_frequency_hz = 7102000U; // must never substitute for confirmation
    event.destination_address = {};
    journal.append(event);
    close(journal); // queued records are drained before Release
    const auto final = journal.snapshot();
    CHECK(final.written == 2U);
    CHECK(final.dropped == 0U);
    CHECK(final.error.empty());
    const auto content = read(final.path);
    CHECK(content.find("UTC=2024-01-02T03:04:05.123Z Hz=18106000 CALL KG7HF>W1AW") != std::string::npos);
    CHECK(content.find("UTC=unknown Hz=unknown TWAS KG7HF") != std::string::npos);
    CHECK(content.find("PRIVATE AMD PAYLOAD") == std::string::npos);
    CHECK(content.find("7102000") == std::string::npos);
    CHECK(std::count(content.begin(), content.end(), '\n') == 2);
    const auto diagnostic_state = registry.logging_snapshot(*diagnostic, diagnostic_session);
    REQUIRE(diagnostic_state);
    CHECK(diagnostic_state->accepted == 0U);
    REQUIRE(eventually([&] { return registry.close(*diagnostic) == ModuleStatus::ok; }));
}

TEST_CASE("Reception journal restart chooses a new file and preserves the previous log", "[standalone-terminal][standalone-st04][reception-journal]")
{
    const modem_system_test::ScratchDirectory scratch{"reception journal restart"};
    ModuleRegistry registry;
    ReceptionJournal journal;
    REQUIRE(journal.start(registry, TERMINAL_LOGGING_TEST_LIBRARY, scratch.path()) == ModuleStatus::ok);
    REQUIRE(eventually([&] { journal.poll(); return journal.snapshot().active; }));
    // A burst larger than the host queue loses only the excess; accepted
    // copies survive Stop even when the provider briefly refuses admission.
    for (std::uint64_t i = 0U; i < 33U; ++i)
    {
        auto observation = heard_call();
        observation.sequence += i;
        journal.append(observation);
    }
    CHECK(journal.snapshot().dropped == 1U);
    close(journal);
    CHECK(journal.snapshot().written == 32U);
    CHECK(journal.snapshot().dropped == 1U);
    const auto previous = journal.snapshot().path;
    const auto original = read(previous);
    REQUIRE_FALSE(original.empty());

    REQUIRE(journal.start(registry, TERMINAL_LOGGING_TEST_LIBRARY, scratch.path()) == ModuleStatus::ok);
    REQUIRE(journal.snapshot().path != previous);
    // Opening accepts records into the same bounded provider queue too.
    journal.append(heard_call());
    close(journal);
    CHECK(journal.snapshot().written == 1U);
    CHECK(journal.snapshot().error.empty());
    CHECK(read(previous) == original);
    CHECK_FALSE(read(journal.snapshot().path).empty());
}

TEST_CASE("Reception journal setup failure stays visible without accepting saved claims", "[standalone-terminal][standalone-st04][reception-journal]")
{
    const modem_system_test::ScratchDirectory scratch{"reception journal failure"};
    ModuleRegistry registry;
    ReceptionJournal journal;
    REQUIRE(journal.start(registry, {}, {}) == ModuleStatus::ok);
    journal.append(heard_call());
    CHECK(journal.snapshot().path.empty());
    CHECK(journal.snapshot().dropped == 0U);
    CHECK_FALSE(journal.snapshot().active);

    const auto blocked = scratch.path() / "Logs";
    { std::ofstream file{blocked}; file << "keep this existing file"; }
    REQUIRE(journal.start(registry, TERMINAL_LOGGING_TEST_LIBRARY, blocked) == ModuleStatus::failed);
    journal.append(heard_call());
    journal.poll();
    CHECK_FALSE(journal.snapshot().active);
    CHECK_FALSE(journal.snapshot().error.empty());
    CHECK(journal.snapshot().written == 0U);
    CHECK(journal.snapshot().dropped == 1U);
    CHECK(journal.stop() == ModuleStatus::ok);
    CHECK_FALSE(journal.snapshot().error.empty());
    CHECK(read(blocked) == "keep this existing file");
}

} // namespace
} // namespace modem_app::terminal
