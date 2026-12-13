/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// V1-02: the durable directional exchange history, proven on the compact
// cases the contract review named - a report surviving context change and
// restart, identical values in a later exchange being two reports, response
// vs ACK timeout, persistence failure retaining attribution, and restored
// rows never passing through the live append path. Pure model + file codec:
// nothing here transmits, reports, or touches a device.
#include "ale_exchange_history.hpp"
#include "exchange_history_writer.hpp"

#include <chrono>
#include <thread>

#include "tests/support/scratch_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <iterator>
#include <string>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;

StationExchangeEvent event(std::uint64_t sequence, std::uint64_t exchange_id, StationExchangeOutcome outcome)
{
    StationExchangeEvent out;
    out.sequence = sequence;
    out.exchange_id = exchange_id;
    out.session = {7U, 2U};
    out.utc_ms = 1'795'541'000'000 + static_cast<std::int64_t>(sequence);
    out.own_address = "KG7HF";
    out.peer = "N5PWU";
    out.confirmed_frequency_hz = 21'096'000U;
    out.local_origin = true;
    out.outcome = outcome;
    return out;
}

std::string file_text(const std::filesystem::path& path)
{
    std::ifstream stored{path};
    return {std::istreambuf_iterator<char>{stored}, {}};
}

TEST_CASE("a directed report binds to its exchange and survives retune and restart", "[standalone-terminal][ale-v1-02]")
{
    const modem_system_test::ScratchDirectory directory{"exchange history"};
    const auto path = directory.path() / "exchange-history.conf";

    AleExchangeHistory history;
    // Call sent on 21.096 MHz; the peer's report arrives while linked.
    CHECK(history.admit(event(1U, 100U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    CHECK(history.admit(event(2U, 100U, StationExchangeOutcome::linked)) == ExchangeAdmission::recorded);
    auto report = event(3U, 100U, StationExchangeOutcome::peer_report_received);
    report.peer_lqa = StationPeerLqa{std::uint8_t{4U}, std::uint8_t{21U}, std::uint8_t{2U}};
    report.local_snr_db = -3.5;
    CHECK(history.admit(report) == ExchangeAdmission::recorded);
    auto unlink = event(4U, 100U, StationExchangeOutcome::unlinked);
    // A retune happened before unlink: the EVENT-TIME frequency of the
    // exchange stays 21.096; the unlink event itself carries none.
    unlink.confirmed_frequency_hz.reset();
    CHECK(history.admit(unlink) == ExchangeAdmission::recorded);

    auto snapshot = history.snapshot();
    REQUIRE(snapshot.exchanges.size() == 1U);
    const auto& exchange = snapshot.exchanges.front();
    CHECK(exchange.exchange_id == 100U);
    CHECK(exchange.peer == "N5PWU");
    CHECK(exchange.own_address == "KG7HF");
    CHECK(exchange.confirmed_frequency_hz == 21'096'000U);
    CHECK(exchange.outcome == StationExchangeOutcome::unlinked);
    REQUIRE(exchange.peer_report.has_value());
    CHECK(exchange.peer_report->ber_code == std::uint8_t{4U});
    CHECK(exchange.peer_report->sinad_db == std::uint8_t{21U});
    CHECK(exchange.local_snr_db == -3.5);
    CHECK(exchange.local_origin);
    CHECK_FALSE(exchange.evidence_incomplete);

    // Restart: save, load into a fresh model. The report is still there,
    // marked restored - display-only, never fresh reception.
    REQUIRE(history.save(path) == ModuleStatus::ok);
    AleExchangeHistory reborn;
    REQUIRE(reborn.load(path) == ModuleStatus::ok);
    auto after = reborn.snapshot();
    REQUIRE(after.exchanges.size() == 1U);
    CHECK(after.exchanges.front().restored);
    CHECK(after.exchanges.front().peer_report->sinad_db == std::uint8_t{21U});
    CHECK(after.exchanges.front().confirmed_frequency_hz == 21'096'000U);
    CHECK(after.exchanges.front().outcome == StationExchangeOutcome::unlinked);

    // A LIVE event reusing the same numeric id after restart never mutates
    // the restored row: it opens its own record (namespaced identities).
    CHECK(reborn.admit(event(1U, 100U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    after = reborn.snapshot();
    REQUIRE(after.exchanges.size() == 2U);
    CHECK_FALSE(after.exchanges.front().restored); // newest first = the live one
    CHECK(after.exchanges.front().outcome == StationExchangeOutcome::request_sent);
    CHECK(after.exchanges.back().restored);
    CHECK(after.exchanges.back().outcome == StationExchangeOutcome::unlinked);
}

TEST_CASE("identical report values in a later exchange are two reports", "[standalone-terminal][ale-v1-02]")
{
    AleExchangeHistory history;
    auto first = event(1U, 100U, StationExchangeOutcome::peer_report_received);
    first.peer_lqa = StationPeerLqa{std::uint8_t{4U}, std::uint8_t{21U}, std::uint8_t{2U}};
    CHECK(history.admit(first) == ExchangeAdmission::recorded);
    // A second call to the SAME peer later gets the IDENTICAL values: a new
    // exchange identity keeps them apart; nothing is merged or deduplicated
    // on value.
    auto second = event(5U, 101U, StationExchangeOutcome::peer_report_received);
    second.peer_lqa = first.peer_lqa;
    CHECK(history.admit(second) == ExchangeAdmission::recorded);
    const auto snapshot = history.snapshot();
    REQUIRE(snapshot.exchanges.size() == 2U);
    CHECK(snapshot.exchanges[0].exchange_id == 101U);
    CHECK(snapshot.exchanges[1].exchange_id == 100U);
    CHECK(snapshot.exchanges[0].peer_report->sinad_db == snapshot.exchanges[1].peer_report->sinad_db);
    // Both arrived without their opening request event (unsolicited tails):
    // visible incomplete evidence, not an invented beginning.
    CHECK(snapshot.exchanges[0].evidence_incomplete);
}

TEST_CASE("response timeout and ACK timeout stay distinguishable", "[standalone-terminal][ale-v1-02]")
{
    AleExchangeHistory history;
    CHECK(history.admit(event(1U, 100U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    auto timeout = event(2U, 100U, StationExchangeOutcome::no_response);
    timeout.detail = "response timeout";
    CHECK(history.admit(timeout) == ExchangeAdmission::recorded);

    CHECK(history.admit(event(3U, 101U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    CHECK(history.admit(event(4U, 101U, StationExchangeOutcome::linked)) == ExchangeAdmission::recorded);
    auto ack_lost = event(5U, 101U, StationExchangeOutcome::failed);
    ack_lost.detail = "acknowledgment timeout";
    CHECK(history.admit(ack_lost) == ExchangeAdmission::recorded);

    const auto snapshot = history.snapshot();
    REQUIRE(snapshot.exchanges.size() == 2U);
    CHECK(snapshot.exchanges[1].outcome == StationExchangeOutcome::no_response);
    CHECK(snapshot.exchanges[1].detail == "response timeout");
    CHECK(snapshot.exchanges[0].outcome == StationExchangeOutcome::failed);
    CHECK(snapshot.exchanges[0].detail == "acknowledgment timeout");

    // A cancelled call is its own bucket, never a timeout.
    CHECK(history.admit(event(6U, 102U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    CHECK(history.admit(event(7U, 102U, StationExchangeOutcome::cancelled)) == ExchangeAdmission::recorded);
    CHECK(history.snapshot().exchanges.front().outcome == StationExchangeOutcome::cancelled);
}

TEST_CASE("dedup, invalids, terminal immutability and bounded eviction", "[standalone-terminal][ale-v1-02]")
{
    AleExchangeHistory history;
    CHECK(history.admit(event(10U, 100U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    CHECK(history.admit(event(10U, 100U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::duplicate);
    CHECK(history.admit(event(9U, 100U, StationExchangeOutcome::linked)) == ExchangeAdmission::duplicate);
    auto nameless = event(11U, 100U, StationExchangeOutcome::linked);
    nameless.peer.clear();
    CHECK(history.admit(nameless) == ExchangeAdmission::invalid);
    auto zero_id = event(12U, 0U, StationExchangeOutcome::linked);
    CHECK(history.admit(zero_id) == ExchangeAdmission::invalid);

    // A terminal record never reopens; the late event is visible evidence.
    CHECK(history.admit(event(13U, 100U, StationExchangeOutcome::cancelled)) == ExchangeAdmission::recorded);
    CHECK(history.admit(event(14U, 100U, StationExchangeOutcome::linked)) == ExchangeAdmission::recorded);
    auto snapshot = history.snapshot();
    REQUIRE(snapshot.exchanges.size() == 1U);
    CHECK(snapshot.exchanges.front().outcome == StationExchangeOutcome::cancelled);
    CHECK(snapshot.exchanges.front().evidence_incomplete);
    CHECK(snapshot.rejected == 4U);

    // Capacity: the oldest exchange goes, audited.
    AleExchangeHistory full;
    for (std::uint64_t index = 1U; index <= exchange_history_capacity + 1U; ++index)
    {
        CHECK(full.admit(event(index, 1000U + index, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    }
    const auto bounded = full.snapshot();
    CHECK(bounded.exchanges.size() == exchange_history_capacity);
    CHECK(bounded.evictions == 1U);
    CHECK(bounded.exchanges.back().exchange_id == 1002U); // 1001 evicted
}

TEST_CASE("persistence failure retains attribution and malformed files are preserved", "[standalone-terminal][ale-v1-02]")
{
    const modem_system_test::ScratchDirectory directory{"exchange history faults"};
    const auto path = directory.path() / "exchange-history.conf";

    AleExchangeHistory history;
    auto report = event(1U, 100U, StationExchangeOutcome::peer_report_received);
    report.peer_lqa = StationPeerLqa{std::uint8_t{4U}, std::uint8_t{21U}, std::uint8_t{2U}};
    CHECK(history.admit(report) == ExchangeAdmission::recorded);

    // A failed save (unwritable destination) reports failed and loses
    // nothing in memory: the attribution stays with the exchange.
    const auto unwritable = directory.path() / "missing-dir-component" / "." / "";
    CHECK(history.save(unwritable) != ModuleStatus::ok);
    CHECK(history.snapshot().exchanges.front().peer_report->sinad_db == std::uint8_t{21U});

    // An empty path is the no-op save; a real one roundtrips.
    CHECK(history.save({}) == ModuleStatus::ok);
    REQUIRE(history.save(path) == ModuleStatus::ok);

    // A malformed file is invalid and preserved unchanged.
    const std::string malformed{"ale-exchange-history-9\n1\n"};
    {
        std::ofstream output{path};
        output << malformed;
    }
    AleExchangeHistory reject;
    CHECK(reject.load(path) == ModuleStatus::invalid);
    CHECK(file_text(path) == malformed);
    CHECK(reject.snapshot().exchanges.empty());

    // A missing file and an empty path load as empty, never an error.
    AleExchangeHistory fresh;
    CHECK(fresh.load(directory.path() / "nothing-here.conf") == ModuleStatus::ok);
    CHECK(fresh.load({}) == ModuleStatus::ok);
}

TEST_CASE("identities continue above restored ids across repeated restarts", "[standalone-terminal][ale-v1-02]")
{
    const modem_system_test::ScratchDirectory directory{"exchange restarts"};
    const auto path = directory.path() / "exchange-history.conf";

    // Run 1 records ids 1..3 and saves.
    AleExchangeHistory first_run;
    for (std::uint64_t id = 1U; id <= 3U; ++id)
    {
        CHECK(first_run.admit(event(id, id, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);
    }
    REQUIRE(first_run.save(path) == ModuleStatus::ok);

    // Run 2 loads, seeds ABOVE the highest saved id, records and saves again.
    AleExchangeHistory second_run;
    REQUIRE(second_run.load(path) == ModuleStatus::ok);
    CHECK(second_run.highest_exchange_id() == 3U);
    CHECK(second_run.admit(event(1U, second_run.highest_exchange_id() + 1U, StationExchangeOutcome::request_sent)) ==
          ExchangeAdmission::recorded);
    REQUIRE(second_run.save(path) == ModuleStatus::ok);

    // Run 3: after repeated restarts every {exchange_id, restored} display
    // key is still unique - restored ids never collide with each other or
    // with the next run's live ids.
    AleExchangeHistory third_run;
    REQUIRE(third_run.load(path) == ModuleStatus::ok);
    const auto snapshot = third_run.snapshot();
    REQUIRE(snapshot.exchanges.size() == 4U);
    for (std::size_t a = 0U; a < snapshot.exchanges.size(); ++a)
    {
        CHECK(snapshot.exchanges[a].restored);
        for (std::size_t b = a + 1U; b < snapshot.exchanges.size(); ++b)
        {
            CHECK(snapshot.exchanges[a].exchange_id != snapshot.exchanges[b].exchange_id);
        }
    }
    CHECK(third_run.highest_exchange_id() == 4U);
}

TEST_CASE("an immediately failed attempt is a visible exchange", "[standalone-terminal][ale-v1-02]")
{
    AleExchangeHistory history;
    // The runtime pre-allocates the attempt identity before output can
    // start; a refusal arrives as the first and only event.
    auto refused = event(1U, 500U, StationExchangeOutcome::failed);
    refused.detail = "transmit preparation failed";
    CHECK(history.admit(refused) == ExchangeAdmission::recorded);
    const auto snapshot = history.snapshot();
    REQUIRE(snapshot.exchanges.size() == 1U);
    CHECK(snapshot.exchanges.front().outcome == StationExchangeOutcome::failed);
    CHECK(snapshot.exchanges.front().detail == "transmit preparation failed");
    CHECK(snapshot.exchanges.front().evidence_incomplete); // no request_sent ever happened
}

TEST_CASE("the asynchronous writer reports queued, written and failed honestly", "[standalone-terminal][ale-v1-02]")
{
    const modem_system_test::ScratchDirectory directory{"exchange writer"};
    const auto path = directory.path() / "exchange-history.conf";

    AleExchangeHistory history;
    CHECK(history.admit(event(1U, 100U, StationExchangeOutcome::request_sent)) == ExchangeAdmission::recorded);

    const auto wait_for = [](ExchangeHistoryWriter& writer, ExchangePersistPhase phase)
    {
        for (int tick = 0; tick < 300; ++tick)
        {
            if (writer.persistence().phase == phase)
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
        return false;
    };

    {
        ExchangeHistoryWriter writer;
        writer.start(path, ModuleStatus::ok, {});
        CHECK(writer.persistence().phase == ExchangePersistPhase::loaded);
        writer.submit(history.records_oldest_first());
        REQUIRE(wait_for(writer, ExchangePersistPhase::written));
        CHECK(writer.persistence().written == 1U);
        writer.stop(); // checked close; the file is complete
    }
    AleExchangeHistory reread;
    REQUIRE(reread.load(path) == ModuleStatus::ok);
    CHECK(reread.snapshot().exchanges.size() == 1U);

    // An unwritable destination becomes a VISIBLE failure with attribution
    // retained in memory; retries stay bounded (no hot loop proof here, the
    // bounded budget is the writer's, asserted via the failed counter).
    {
        ExchangeHistoryWriter writer;
        writer.start(directory.path() / "missing" / ".", ModuleStatus::ok, {});
        writer.submit(history.records_oldest_first());
        REQUIRE(wait_for(writer, ExchangePersistPhase::write_failed));
        CHECK(writer.persistence().failed_writes >= 1U);
        writer.stop();
    }

    // A REJECTED load blocks every write for the run: the evidence file
    // stays byte-identical and the state says why.
    const std::string malformed{"ale-exchange-history-9\n0\n"};
    {
        std::ofstream output{path};
        output << malformed;
    }
    {
        ExchangeHistoryWriter writer;
        writer.start(path, ModuleStatus::invalid, "rejected");
        CHECK(writer.persistence().phase == ExchangePersistPhase::load_failed);
        writer.submit(history.records_oldest_first());
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        CHECK(writer.persistence().phase == ExchangePersistPhase::load_failed);
        writer.stop();
    }
    CHECK(file_text(path) == malformed);

    // An UNREADABLE existing file blocks writes just the same: history we
    // could not read is preserved, never overwritten.
    {
        ExchangeHistoryWriter writer;
        writer.start(path, ModuleStatus::failed, "unreadable");
        CHECK(writer.persistence().phase == ExchangePersistPhase::load_failed);
        writer.submit(history.records_oldest_first());
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        CHECK(writer.persistence().phase == ExchangePersistPhase::load_failed);
        writer.stop();
    }
    CHECK(file_text(path) == malformed);
}

} // namespace
} // namespace modem_test
