/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/replay_report.hpp"
#include "platform/file_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace modem_test
{
using namespace ::modem_app;

static constexpr AleReceiveEpoch report_epoch{8U, 3U};
static constexpr AleReplaySnapshot complete_replay{AleReplayPhase::eof, 912'000U, 912'000U, 48'000U};

[[nodiscard]] static AleReceiveObservation decoded_call()
{
    AleReceiveObservation observation{};
    observation.epoch = report_epoch;
    observation.kind = AleObservationKind::call;
    observation.origin = AleObservationOrigin::decoded;
    observation.source = AleSourceKind::replay;
    std::ranges::copy(std::string_view{"KG7HF"}, observation.origin_address.begin());
    std::ranges::copy(std::string_view{"ABC"}, observation.destination_address.begin());
    return observation;
}

TEST_CASE("ALE replay report compares only complete zero-drop observations from its own epoch", "[ale-terminal][ale-p08]")
{
    AleReplayReport report;
    constexpr AleExpectedCall expected{"KG7HF", "ABC"};
    report.reset(report_epoch, 10U);
    CHECK(report.compare(expected).error().code == StatusCode::unavailable);

    auto unrelated = decoded_call();
    unrelated.epoch.session = 4U;
    report.observe(unrelated);
    unrelated = decoded_call();
    unrelated.source = AleSourceKind::live;
    report.observe(unrelated);
    unrelated = decoded_call();
    unrelated.origin = AleObservationOrigin::injected;
    report.observe(unrelated);
    CHECK(report.snapshot().observations == 0U);

    report.observe(decoded_call());
    report.update(complete_replay, 10U);
    const auto matching = report.compare(expected);
    REQUIRE(matching.has_value());
    CHECK(matching.value());
    auto previous = report.snapshot();
    CHECK(previous.comparison_match == true);
    const auto mismatch = report.compare({"OTHER", "ABC"});
    REQUIRE(mismatch.has_value());
    CHECK_FALSE(mismatch.value());
    CHECK(previous.comparison_match == true);
    CHECK(report.compare({"", "ABC"}).error().code == StatusCode::invalid_argument);

    report.update(complete_replay, 11U);
    CHECK(report.compare(expected).error().code == StatusCode::unavailable);
    CHECK(report.snapshot().dropped_observations == 1U);
    report.reset({9U, report_epoch.generation}, 11U);
    report.observe(decoded_call());
    CHECK(report.snapshot().observations == 0U);
    CHECK_FALSE(report.snapshot().comparison_match.has_value());
}

TEST_CASE("ALE replay report exports copied counts and status without payload or station identity", "[ale-terminal][ale-p08]")
{
    std::error_code error;
    const auto directory = std::filesystem::temp_directory_path(error);
    REQUIRE_FALSE(error);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = directory / ("ale-replay-report-" + std::to_string(stamp) + ".txt");

    AleReplayReport report;
    CHECK(write_ale_replay_report(path, report.snapshot()).code == StatusCode::unavailable);
    report.reset(report_epoch, 0U);
    report.observe(decoded_call());
    report.update(complete_replay, 0U);
    REQUIRE(report.compare({"KG7HF", "ABC"}).value());
    REQUIRE(write_ale_replay_report(path, report.snapshot()).is_ok());
    constexpr std::size_t report_capacity = 1024U;
    std::array<char, report_capacity> buffer{};
    const auto bytes = read_text_file(path, buffer);
    const bool removed = std::filesystem::remove(path, error);
    CHECK(removed);
    CHECK_FALSE(error);
    REQUIRE(bytes.has_value());
    const std::string_view contents{buffer.data(), bytes.value()};
    CHECK(contents.starts_with("modem-ale-replay-report=1\n"));
    CHECK(contents.contains("terminal_revision="));
    CHECK(contents.contains("core_revision="));
    CHECK(contents.contains("processed_samples=912000\n"));
    CHECK(contents.contains("phase=eof\n"));
    CHECK(contents.contains("comparison=match\n"));
    CHECK_FALSE(contents.contains("KG7HF"));
    CHECK_FALSE(contents.contains("ABC"));
}

} // namespace modem_test
