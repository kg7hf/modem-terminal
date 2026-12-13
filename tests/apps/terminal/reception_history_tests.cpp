/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reception_history.hpp"

#include "operator_log_records.hpp"
#include "reception_journal.hpp"
#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <string_view>
#include <thread>

namespace modem_app::terminal
{
namespace
{
using namespace std::chrono_literals;

void write(const std::filesystem::path& path, std::string_view contents)
{
    std::ofstream file{path, std::ios::binary};
    REQUIRE(file.is_open());
    file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    REQUIRE(file.good());
}

std::string row(std::uint64_t sequence, std::uint64_t sample,
                std::string_view message = "UTC=2024-01-02T03:04:05.123Z Hz=18106000 CALL KG7HF>W1AW")
{
    return "{\"seq\":" + std::to_string(sequence) + ",\"control_us\":0,\"session\":44,\"request\":" + std::to_string(sequence) +
        ",\"level\":2,\"category\":2,\"id\":" + std::to_string(ale_log_call_id) +
        ",\"sample_valid\":true,\"sample\":" + std::to_string(sample) + ",\"message\":\"" + std::string{message} + "\"}\n";
}

TEST_CASE("Reception history restores actual journal summaries without fabricating frames", "[standalone-terminal][standalone-st04][reception-history]")
{
    const modem_system_test::ScratchDirectory scratch{"reception history roundtrip"};
    ModuleRegistry registry;
    ReceptionJournal journal;
    REQUIRE(journal.start(registry, TERMINAL_LOGGING_TEST_LIBRARY, scratch.path()) == ModuleStatus::ok);
    AleRxObservation call{};
    call.session = {44U, 2U};
    call.sequence = 9U;
    call.kind = AleRxObservationKind::call;
    call.source_kind = AudioSourceKind::device;
    call.sample_index = 48000U;
    call.observed_utc_unix_milliseconds = 1704164645123LL;
    call.utc_basis = AleRxUtcBasis::pc_receipt;
    call.confirmed_frequency_hz = 18106000U;
    std::ranges::copy(std::string_view{"KG7HF"}, call.origin_address.begin());
    std::ranges::copy(std::string_view{"@?@"}, call.destination_address.begin());
    call.frame.emplace();
    call.frame->origin_complete = true;
    call.frame->destination_complete = true;
    call.frame->group_call = true;
    call.frame->conclusion = AleConclusion::tis;
    call.frame->local_quality = AleLocalQuality{4U, 3U};
    call.frame->command_count = 1U;
    call.frame->commands.front().kind = AleCommandKind::amd;
    std::ranges::copy(std::string_view{"PRIVATE AMD"}, call.frame->commands.front().text.begin());
    journal.append(call);
    auto sounding = call;
    sounding.kind = AleRxObservationKind::sounding;
    sounding.sequence = 10U;
    sounding.sample_index += 480U;
    sounding.destination_address = {};
    sounding.observed_utc_unix_milliseconds.reset();
    sounding.utc_basis = AleRxUtcBasis::unspecified;
    sounding.confirmed_frequency_hz.reset();
    sounding.declared_frequency_hz = 7102000U;
    sounding.frame->conclusion = AleConclusion::twas;
    journal.append(sounding);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    ModuleStatus stopped{ModuleStatus::busy};
    do
    {
        stopped = journal.stop();
        if (stopped != ModuleStatus::busy) { break; }
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    REQUIRE(stopped == ModuleStatus::ok);
    REQUIRE(journal.snapshot().written == 2U);

    const auto restored = load_reception_history(scratch.path());
    REQUIRE(restored.observations.size() == 2U);
    CHECK(restored.warning.empty());
    CHECK(restored.files_read == 1U);
    const auto& first = restored.observations.front();
    CHECK(first.kind == AleRxObservationKind::call);
    CHECK(first.observed_utc_unix_milliseconds == call.observed_utc_unix_milliseconds);
    CHECK(first.utc_basis == AleRxUtcBasis::pc_receipt); // the PC's receipt time stays labelled
    CHECK(first.confirmed_frequency_hz == call.confirmed_frequency_hz);
    CHECK(first.sample_index == call.sample_index);
    CHECK(first.session.session == call.session.session);
    CHECK(first.sequence == call.sequence);
    CHECK(std::string_view{first.origin_address.data()} == "KG7HF");
    CHECK(std::string_view{first.destination_address.data()} == "@?@");
    CHECK_FALSE(first.frame);
    CHECK(first.capture_tag == 0U);
    const auto& second = restored.observations.back();
    CHECK(second.kind == AleRxObservationKind::sounding);
    CHECK_FALSE(second.observed_utc_unix_milliseconds);
    CHECK(second.utc_basis == AleRxUtcBasis::unspecified);
    CHECK_FALSE(second.confirmed_frequency_hz);
    CHECK_FALSE(second.declared_frequency_hz);
    CHECK_FALSE(second.frame);
    CHECK(second.sample_index == sounding.sample_index);
}

TEST_CASE("Reception history orders rotations and launches while bypassing empty restarts", "[standalone-terminal][standalone-st04][reception-history]")
{
    const modem_system_test::ScratchDirectory scratch{"reception history ordering"};
    const auto launch = scratch.path() / "receptions-2024-01-02T03-04-05.123Z-1.jsonl";
    auto backup = launch;
    backup += ".1";
    write(backup, row(1U, 10U) + row(2U, 20U));
    write(launch, row(2U, 20U) + row(3U, 30U));
    // A new launch can legitimately reuse every numeric source/logger ID.
    const auto next = scratch.path() / "receptions-2024-01-03T03-04-05.123Z-1.jsonl";
    write(next, row(1U, 40U) + row(2U, 50U, "UTC=2024-02-30T03:04:05.123Z Hz=18106000 CALL KG7HF>W1AW") +
        row(3U, 60U, "UTC=unknown Hz=-1 CALL KG7HF>W1AW") + std::string(700U, 'x') + "\n{\"seq\":4");
    for (unsigned i = 1U; i <= 65U; ++i)
    {
        write(scratch.path() / ("receptions-2025-01-02T03-04-05.123Z-" + std::to_string(i) + ".jsonl"), {});
    }
    const auto restored = load_reception_history(scratch.path());
    REQUIRE(restored.observations.size() == 4U);
    CHECK(restored.files_read == 3U);
    CHECK(restored.duplicate_rows == 1U);
    CHECK(restored.invalid_rows == 3U);
    CHECK(restored.truncated_rows == 1U);
    CHECK_FALSE(restored.capped);
    CHECK_FALSE(restored.warning.empty());
    for (std::size_t i = 0U; i < restored.observations.size(); ++i)
    {
        CHECK(restored.observations[i].sample_index == (i + 1U) * 10U);
        CHECK_FALSE(restored.observations[i].frame);
    }
}

TEST_CASE("Reception history retains the newest bounded rows and reads large files from the tail", "[standalone-terminal][standalone-st04][reception-history]")
{
    const modem_system_test::ScratchDirectory scratch{"reception history bounds"};
    const auto path = scratch.path() / "receptions-2024-01-02T03-04-05.123Z-1.jsonl";
    SECTION("row capacity")
    {
        std::string content;
        for (std::uint64_t i = 1U; i <= reception_history_capacity + 2U; ++i) { content += row(i, i); }
        write(path, content);
        const auto restored = load_reception_history(scratch.path());
        REQUIRE(restored.observations.size() == reception_history_capacity);
        CHECK(restored.observations.front().sample_index == 3U);
        CHECK(restored.observations.back().sample_index == reception_history_capacity + 2U);
        CHECK(restored.capped);
        CHECK_FALSE(restored.warning.empty());
    }
    SECTION("large prefix and truncated newest row")
    {
        {
            std::ofstream file{path, std::ios::binary};
            REQUIRE(file.is_open());
            file.seekp(3 * 1024 * 1024);
            file << '\n' << row(1U, 10U) << row(2U, 20U) << "unfinished last row";
            REQUIRE(file.good());
        }
        const auto restored = load_reception_history(scratch.path());
        REQUIRE(restored.observations.size() == 2U);
        CHECK(restored.observations.front().sample_index == 10U);
        CHECK(restored.observations.back().sample_index == 20U);
        CHECK(restored.bytes_read <= 2U * 1024U * 1024U);
        CHECK(restored.truncated_rows == 2U);
        CHECK(restored.capped);
        CHECK_FALSE(restored.warning.empty());
    }
}

TEST_CASE("Reception history treats missing storage normally and reports unreadable directories", "[standalone-terminal][standalone-st04][reception-history]")
{
    const modem_system_test::ScratchDirectory scratch{"reception history missing"};
    const auto absent = scratch.path() / "missing";
    const auto empty = load_reception_history(absent);
    CHECK(empty.observations.empty());
    CHECK(empty.warning.empty());
    CHECK_FALSE(std::filesystem::exists(absent));
    const auto blocked = scratch.path() / "Logs";
    write(blocked, "keep existing contents");
    const auto failed = load_reception_history(blocked);
    CHECK(failed.observations.empty());
    CHECK_FALSE(failed.warning.empty());
    CHECK(failed.bytes_read == 0U);
    CHECK(std::filesystem::file_size(blocked) == std::string_view{"keep existing contents"}.size());
}

} // namespace
} // namespace modem_app::terminal
