/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ST09B: the logging provider's admission, display, file and lifecycle, driven
// directly over a gated sink so a stalled or failing disk is deterministic.
#include "logging_module.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{

using modem_app::terminal::LogCategory;
using modem_app::terminal::LogLevel;
using modem_app::terminal::LogRecord;
using ::modem::common::Status;
using ::modem::common::StatusCode;
using modem_app::terminal::LoggingFileState;
using modem_app::terminal::ModuleStatus;
using modem_modules::LogFileSink;
using modem_modules::LoggingModule;

constexpr auto settle_limit = std::chrono::seconds{5};

#if defined(_WIN32)
constexpr const char* log_path = "C:\\logs\\station.log";
#else
constexpr const char* log_path = "/var/log/station.log";
#endif

// A file that can hold every write until released, or fail any step once.
class GatedSink final : public LogFileSink
{
public:
    [[nodiscard]] Status open_new(const char* path) noexcept override
    {
        const std::lock_guard lock{mutex};
        opened.emplace_back(path);
        if (fail_open)
        {
            fail_open = false;
            return {StatusCode::unavailable, "test: file already exists"};
        }
        open = true;
        return Status::success();
    }

    [[nodiscard]] Status write(const ::modem::common::DiagnosticRecord& record) noexcept override
    {
        std::unique_lock lock{mutex};
        ++writes_started;
        changed.notify_all();
        changed.wait(lock, [this] { return !hold; });
        if (fail_write)
        {
            fail_write = false;
            return {StatusCode::io_error, "test: disk full"};
        }
        written.push_back(record);
        return Status::success();
    }

    [[nodiscard]] Status close() noexcept override
    {
        const std::lock_guard lock{mutex};
        ++closes;
        open = false;
        if (fail_close)
        {
            fail_close = false;
            return {StatusCode::io_error, "test: close failed"};
        }
        return Status::success();
    }

    void stall()
    {
        const std::lock_guard lock{mutex};
        hold = true;
    }

    void release()
    {
        {
            const std::lock_guard lock{mutex};
            hold = false;
        }
        changed.notify_all();
    }

    [[nodiscard]] bool wait_for_write_start(std::size_t count)
    {
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, settle_limit, [&] { return writes_started >= count; });
    }

    [[nodiscard]] std::vector<::modem::common::DiagnosticRecord> records()
    {
        const std::lock_guard lock{mutex};
        return written;
    }

    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> opened;
    std::vector<::modem::common::DiagnosticRecord> written;
    std::size_t writes_started{};
    std::size_t closes{};
    bool hold{};
    bool open{};
    bool fail_open{};
    bool fail_write{};
    bool fail_close{};
};

[[nodiscard]] bool eventually(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + settle_limit;
    while (!condition())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

[[nodiscard]] LogRecord record(const char* text, LogCategory category = LogCategory::host, LogLevel level = LogLevel::info,
                                      std::uint64_t session = 7U)
{
    LogRecord out{};
    out.level = level;
    out.category = category;
    out.session = session;
    std::snprintf(out.message.data(), out.message.size(), "%s", text);
    return out;
}

// The ALE event as the host copies it: a session record carrying the call.
[[nodiscard]] LogRecord ale_call()
{
    auto out = record("ALE call KG7HF->ABC on 7102000 Hz", LogCategory::session);
    out.message_id = 0x0A1EU;
    out.sample_position = 899712U;
    out.sample_position_valid = true;
    return out;
}

// submit() never waits: when the worker holds the admission lock for the
// instant it takes a record, submit answers busy, keeps nothing and counts it.
// Re-submitting then cannot duplicate anything, so the tests admit each record
// this way and check the count matches.
std::uint64_t contention_seen = 0U;

[[nodiscard]] ModuleStatus admit(LoggingModule& module, const LogRecord& entry)
{
    for (int attempt = 0; attempt < 1000; ++attempt)
    {
        const auto status = module.submit(entry);
        if (status != ModuleStatus::busy)
        {
            return status;
        }
        ++contention_seen;
    }
    return ModuleStatus::busy;
}

void retire(LoggingModule& module)
{
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.drain() != ModuleStatus::busy; }));
    REQUIRE(module.drain() == ModuleStatus::ok);
}

TEST_CASE("Logging keeps ALE and generic records in order with their session", "[standalone-terminal][standalone-st09b]")
{
    GatedSink sink;
    LoggingModule module{sink};
    CHECK(module.submit(record("early")) == ModuleStatus::unavailable);
    REQUIRE(module.start() == ModuleStatus::ok);
    CHECK(module.snapshot().admitting);
    CHECK(module.snapshot().file == LoggingFileState::disabled);

    REQUIRE(admit(module, ale_call()) == ModuleStatus::ok);
    REQUIRE(admit(module, record("audio started", LogCategory::audio, LogLevel::info, 8U)) == ModuleStatus::ok);
    std::array<LogRecord, 8U> out{};
    REQUIRE(module.drain_display(out) == 2U);
    CHECK(out[0].sequence == 1U);
    CHECK(out[0].category == LogCategory::session);
    CHECK(out[0].message_id == 0x0A1EU);
    CHECK(out[0].sample_position == 899712U);
    CHECK(std::strcmp(out[0].message.data(), "ALE call KG7HF->ABC on 7102000 Hz") == 0);
    CHECK(out[1].sequence == 2U);
    CHECK(out[1].session == 8U);
    CHECK(module.drain_display(out) == 0U);
    CHECK(sink.opened.empty()); // no file unless the operator asks

    // The filter keeps what it admits and drops nothing it excludes.
    REQUIRE(module.set_filter(LogLevel::warning, LogCategory::all) == ModuleStatus::ok);
    CHECK(admit(module, record("chatter", LogCategory::host, LogLevel::debug)) == ModuleStatus::ok);
    CHECK(admit(module, record("problem", LogCategory::host, LogLevel::warning)) == ModuleStatus::ok);
    REQUIRE(module.set_filter(LogLevel::trace, LogCategory::audio) == ModuleStatus::ok);
    CHECK(admit(module, record("host only")) == ModuleStatus::ok);
    CHECK(admit(module, record("audio only", LogCategory::audio)) == ModuleStatus::ok);
    REQUIRE(module.drain_display(out) == 2U);
    CHECK(std::strcmp(out[0].message.data(), "problem") == 0);
    CHECK(std::strcmp(out[1].message.data(), "audio only") == 0);
    CHECK(out[1].sequence == 4U);
    CHECK(module.snapshot().accepted == 4U);

    CHECK(module.set_filter(static_cast<LogLevel>(9U), LogCategory::all) == ModuleStatus::invalid);
    CHECK(module.snapshot().level == LogLevel::trace);
    CHECK(module.submit(record("bad", static_cast<LogCategory>(42U))) == ModuleStatus::invalid);
    CHECK(module.submit(record("bad", LogCategory::all)) == ModuleStatus::invalid);

    retire(module);
    CHECK(module.submit(record("late")) == ModuleStatus::unavailable);
    CHECK_FALSE(module.snapshot().admitting);
}

TEST_CASE("Logging counts display overflow and still writes the file", "[standalone-terminal][standalone-st09b]")
{
    const auto contention_before = contention_seen;
    GatedSink sink;
    LoggingModule module{sink};
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(module.set_file(log_path) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::writing; }));
    CHECK(sink.opened == std::vector<std::string>{log_path});

    // Nobody drains the display: 130 records, 128 shown, all written. The
    // file queue holds 128 too, so the writer catches up between batches.
    for (int i = 0; i < 130; ++i)
    {
        REQUIRE(admit(module, record("tick")) == ModuleStatus::ok);
        if (i == 99)
        {
            REQUIRE(eventually([&] { return module.snapshot().written == 100U; }));
        }
    }
    REQUIRE(eventually([&] { return module.snapshot().written == 130U; }));
    const auto counted = module.snapshot();
    CHECK(counted.accepted == 130U);
    CHECK(counted.display_dropped == 2U);
    CHECK(counted.file_dropped == 0U);
    CHECK(counted.contention_dropped == contention_seen - contention_before);
    const auto lines = sink.records();
    CHECK(lines.front().sequence == 1U);
    CHECK(lines.back().sequence == 130U);

    // Disabling writes what is queued, then closes.
    REQUIRE(module.set_file({}) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::disabled; }));
    CHECK_FALSE(sink.open);
    REQUIRE(admit(module, record("after disable")) == ModuleStatus::ok);
    CHECK(module.snapshot().file_dropped == 0U); // no file requested, no loss
    retire(module);
}

TEST_CASE("Records accepted while the first file opens are written to it", "[standalone-terminal][standalone-st09b]")
{
    GatedSink sink;
    LoggingModule module{sink};
    REQUIRE(module.start() == ModuleStatus::ok);
    {
        // Hold the worker out of the sink so the request stays pending.
        const std::lock_guard hold{sink.mutex};
        REQUIRE(module.set_file(log_path) == ModuleStatus::ok);
        CHECK(module.snapshot().file == LoggingFileState::opening);
        REQUIRE(admit(module, record("while opening")) == ModuleStatus::ok);
    }
    REQUIRE(eventually([&] { return module.snapshot().written == 1U; }));
    CHECK(module.snapshot().file_dropped == 0U);
    CHECK(std::strcmp(sink.records().front().message.data(), "while opening") == 0);
    retire(module);
}

TEST_CASE("A file that cannot be created leaves the display working and counts the loss", "[standalone-terminal][standalone-st09b]")
{
    GatedSink sink;
    sink.fail_open = true;
    LoggingModule module{sink};
    REQUIRE(module.start() == ModuleStatus::ok);
    CHECK(module.set_file("relative.log") == ModuleStatus::invalid);
    CHECK(module.set_file(std::string(300U, 'C')) == ModuleStatus::invalid);
    REQUIRE(module.set_file(log_path) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::failed; }));
    auto failed = module.snapshot();
    CHECK(failed.file_fault == ModuleStatus::unavailable);

    REQUIRE(admit(module, record("still shown")) == ModuleStatus::ok);
    std::array<LogRecord, 4U> out{};
    CHECK(module.drain_display(out) == 1U);
    CHECK(module.snapshot().file_dropped >= 1U); // requested but not writing

    // A later request opens a file; the fault clears only then.
    REQUIRE(module.set_file(log_path) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::writing; }));
    CHECK(module.snapshot().file_fault == ModuleStatus::ok);
    retire(module);
}

TEST_CASE("A write failure is latched, the rest is counted lost and Stop still completes", "[standalone-terminal][standalone-st09b]")
{
    GatedSink sink;
    LoggingModule module{sink};
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(module.set_file(log_path) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::writing; }));
    sink.fail_write = true;
    REQUIRE(admit(module, record("lost to disk")) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::failed; }));
    REQUIRE(admit(module, record("after failure")) == ModuleStatus::ok);

    retire(module);
    const auto final_state = module.snapshot();
    CHECK(final_state.file == LoggingFileState::failed);
    CHECK(final_state.file_fault == ModuleStatus::failed);
    CHECK(final_state.file_dropped == 2U);
    CHECK(final_state.written == 0U);
    CHECK(final_state.accepted == 2U);
}

TEST_CASE("A stalled disk never blocks submit, and drain waits only while the writer is live", "[standalone-terminal][standalone-st09b]")
{
    GatedSink sink;
    sink.stall();
    LoggingModule module{sink};
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(module.set_file(log_path) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::writing; }));
    REQUIRE(admit(module, record("first")) == ModuleStatus::ok);
    REQUIRE(sink.wait_for_write_start(1U)); // the worker is now stuck in write

    // Every submit returns at once while the disk is stuck; the display keeps up.
    std::array<LogRecord, 256U> shown{};
    std::size_t displayed = module.drain_display(shown);
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 200; ++i)
    {
        REQUIRE(admit(module, record("queued")) == ModuleStatus::ok);
        if (i % 50 == 49)
        {
            displayed += module.drain_display(std::span{shown}.subspan(displayed));
        }
    }
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds{1});
    displayed += module.drain_display(std::span{shown}.subspan(displayed));
    CHECK(displayed == 201U);
    const auto stalled = module.snapshot();
    CHECK(stalled.display_dropped == 0U);
    CHECK(stalled.file_dropped == 200U - 128U); // the file queue holds 128
    CHECK(stalled.written == 0U);

    // One file request at a time: the worker is stuck, so the first waits.
    REQUIRE(module.set_file({}) == ModuleStatus::ok);
    CHECK(module.set_file(log_path) == ModuleStatus::busy);

    // Stop is accepted at once; drain stays busy while the writer is live.
    REQUIRE(module.request_stop() == ModuleStatus::ok);
    for (int i = 0; i < 5; ++i)
    {
        CHECK(module.drain() == ModuleStatus::busy);
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    CHECK(module.Release() == ModuleStatus::busy);

    sink.release();
    REQUIRE(eventually([&] { return module.drain() != ModuleStatus::busy; }));
    CHECK(module.drain() == ModuleStatus::ok);
    const auto done = module.snapshot();
    CHECK(done.written == 129U); // the stuck record plus the queued 128
    CHECK(done.written + done.file_dropped == done.accepted);
    CHECK(done.file == LoggingFileState::disabled);
    CHECK(sink.closes == 1U);
}

TEST_CASE("Switching files closes the first at once and counts what arrives meanwhile", "[standalone-terminal][standalone-st09b]")
{
#if defined(_WIN32)
    constexpr const char* next_path = "C:\\logs\\station-2.log";
#else
    constexpr const char* next_path = "/var/log/station-2.log";
#endif
    GatedSink sink;
    sink.stall();
    LoggingModule module{sink};
    REQUIRE(module.start() == ModuleStatus::ok);
    REQUIRE(module.set_file(log_path) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::writing; }));
    REQUIRE(admit(module, record("to the first file")) == ModuleStatus::ok);
    REQUIRE(sink.wait_for_write_start(1U));

    // The switch stops the first file taking records; it cannot be kept busy.
    REQUIRE(module.set_file(next_path) == ModuleStatus::ok);
    CHECK(module.snapshot().file == LoggingFileState::closing);
    for (int i = 0; i < 3; ++i)
    {
        REQUIRE(admit(module, record("during the switch")) == ModuleStatus::ok);
    }
    CHECK(module.snapshot().file_dropped == 3U);

    sink.release();
    REQUIRE(eventually([&] { return module.snapshot().file == LoggingFileState::writing; }));
    CHECK(sink.opened == std::vector<std::string>{log_path, next_path});
    REQUIRE(admit(module, record("to the second file")) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module.snapshot().written == 2U; }));
    const auto lines = sink.records();
    CHECK(std::strcmp(lines.back().message.data(), "to the second file") == 0);
    const auto counted = module.snapshot();
    CHECK(counted.written + counted.file_dropped == counted.accepted);
    retire(module);
}

TEST_CASE("A failed close is reported without holding the provider", "[standalone-terminal][standalone-st09b]")
{
    GatedSink sink;
    sink.fail_close = true;
    auto* module = new LoggingModule{sink};
    REQUIRE(module->start() == ModuleStatus::ok);
    REQUIRE(module->set_file(log_path) == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module->snapshot().file == LoggingFileState::writing; }));
    REQUIRE(admit(*module, record("last line")) == ModuleStatus::ok);
    REQUIRE(module->request_stop() == ModuleStatus::ok);
    REQUIRE(eventually([&] { return module->drain() != ModuleStatus::busy; }));
    CHECK(module->drain() == ModuleStatus::ok);
    const auto final_state = module->snapshot();
    CHECK(final_state.written == 1U);
    CHECK(final_state.file == LoggingFileState::failed);
    CHECK(final_state.file_fault == ModuleStatus::failed);
    CHECK(module->Release() == ModuleStatus::ok);
}

} // namespace
