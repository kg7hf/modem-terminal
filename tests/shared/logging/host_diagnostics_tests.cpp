/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Behavior of the extracted shared logging backend: the collector that the
// legacy host links and the ST09 logging provider will reuse. Covers the
// service binding, filtering, copied records and ordering, drop counters,
// snapshot state, and the JSON file output path. The 64 MiB rotation
// threshold is a fixed constant and is not exercised here (documented gap).

#include "shared/logging/diagnostic_file_writer.hpp"
#include "shared/logging/host_diagnostics.hpp"

#include "modem/common/diagnostics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>

namespace
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticDelivery;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticQueue;
using ::modem::common::DiagnosticRecord;
using ::modem::common::StatusCode;
using ::modem_app::DiagnosticFileWriter;
using ::modem_app::HostDiagnostics;

[[nodiscard]] DiagnosticRecord make_record(const char* message, DiagnosticLevel level = DiagnosticLevel::info,
                                           DiagnosticCategory category = DiagnosticCategory::host)
{
    DiagnosticRecord record{};
    record.level = level;
    record.category = category;
    std::snprintf(record.message.data(), record.message.size(), "%s", message);
    return record;
}

[[nodiscard]] std::string read_whole_file(const char* path)
{
    std::string content;
    std::FILE* file = std::fopen(path, "rb");

    if (file == nullptr)
    {
        return content;
    }

    std::array<char, 4096U> chunk{};
    std::size_t got = 0U;

    while ((got = std::fread(chunk.data(), 1U, chunk.size(), file)) > 0U)
    {
        content.append(chunk.data(), got);
    }

    (void)std::fclose(file);
    return content;
}

// ctest runs each suite in the build directory; a relative name keeps the
// file inside the build tree without reaching for a throwing path API.
struct TemporaryLogFile
{
    const char* path;
    explicit TemporaryLogFile(const char* name) noexcept : path{name} { (void)std::remove(path); }
    ~TemporaryLogFile()
    {
        (void)std::remove(path);
        std::array<char, 272U> backup{};
        std::snprintf(backup.data(), backup.size(), "%s.1", path);
        (void)std::remove(backup.data());
    }
};

TEST_CASE("Logging backend: a resumed bounded journal preserves the previous launch", "[standalone-terminal][standalone-st09b]")
{
    const TemporaryLogFile log{"fw00_append.log"};
    {
        DiagnosticFileWriter first{200U};
        REQUIRE(first.open_append(log.path).is_ok());
        REQUIRE(first.write(make_record("first launch")).is_ok());
        REQUIRE(first.close().is_ok());
    }

    DiagnosticFileWriter resumed{200U};
    REQUIRE(resumed.open_append(log.path).is_ok());
    REQUIRE(resumed.write(make_record("second launch")).is_ok());
    REQUIRE(resumed.close().is_ok());
    CHECK(read_whole_file("fw00_append.log.1").find("first launch") != std::string::npos);
    CHECK(read_whole_file(log.path).find("second launch") != std::string::npos);
}

} // namespace

TEST_CASE("Logging backend: service binding filters and copies records", "[standalone-terminal][standalone-st09a]")
{
    HostDiagnostics diagnostics;
    const auto service = diagnostics.service_interface();
    REQUIRE(service.target != nullptr);
    CHECK_FALSE(service.real_time_safe);

    // Default filter: info threshold, all categories.
    CHECK(service.accepts(DiagnosticLevel::info, DiagnosticCategory::host));
    CHECK(service.accepts(DiagnosticLevel::error, DiagnosticCategory::dsp));
    CHECK_FALSE(service.accepts(DiagnosticLevel::debug, DiagnosticCategory::host));

    CHECK(service.emit(make_record("kept")) == DiagnosticDelivery::accepted);
    CHECK(service.emit(make_record("too detailed", DiagnosticLevel::trace)) == DiagnosticDelivery::disabled);

    // Narrow to errors in the audio category only.
    REQUIRE(diagnostics.set_filter(DiagnosticLevel::error, DiagnosticCategory::audio).is_ok());
    CHECK_FALSE(service.accepts(DiagnosticLevel::error, DiagnosticCategory::host));
    CHECK(service.emit(make_record("audio fault", DiagnosticLevel::error, DiagnosticCategory::audio)) == DiagnosticDelivery::accepted);
    CHECK(service.emit(make_record("host info")) == DiagnosticDelivery::disabled);

    // Off drops everything before a record is built.
    REQUIRE(diagnostics.set_filter(DiagnosticLevel::off, DiagnosticCategory::all).is_ok());
    CHECK_FALSE(service.accepts(DiagnosticLevel::error, DiagnosticCategory::audio));

    // Invalid filter values are rejected.
    CHECK(diagnostics.set_filter(static_cast<DiagnosticLevel>(250U), DiagnosticCategory::all).code == StatusCode::invalid_argument);
    CHECK(diagnostics.set_filter(DiagnosticLevel::info, static_cast<DiagnosticCategory>(250U)).code == StatusCode::invalid_argument);
}

TEST_CASE("Logging backend: drain preserves order and assigns sequence numbers", "[standalone-terminal][standalone-st09a]")
{
    HostDiagnostics diagnostics;
    const auto service = diagnostics.service_interface();

    CHECK(service.emit(make_record("first")) == DiagnosticDelivery::accepted);
    CHECK(service.emit(make_record("second")) == DiagnosticDelivery::accepted);
    CHECK(service.emit(make_record("third")) == DiagnosticDelivery::accepted);

    // Records surface on the display queue only after the control task services the file path.
    std::array<DiagnosticRecord, 8U> out{};
    CHECK(diagnostics.drain(std::span{out}) == 0U);
    REQUIRE(diagnostics.service_file().is_ok());

    const auto drained = diagnostics.drain(std::span{out});
    REQUIRE(drained == 3U);
    CHECK(std::strcmp(out[0].message.data(), "first") == 0);
    CHECK(std::strcmp(out[1].message.data(), "second") == 0);
    CHECK(std::strcmp(out[2].message.data(), "third") == 0);
    CHECK(out[0].sequence == 1U);
    CHECK(out[1].sequence == 2U);
    CHECK(out[2].sequence == 3U);
    CHECK(diagnostics.drain(std::span{out}) == 0U);
}

TEST_CASE("Logging backend: bounded queue overflow is counted, not blocking", "[standalone-terminal][standalone-st09a]")
{
    HostDiagnostics diagnostics;
    const auto service = diagnostics.service_interface();

    for (std::size_t i = 0U; i < DiagnosticQueue::capacity; ++i)
    {
        CHECK(service.emit(make_record("fill")) == DiagnosticDelivery::accepted);
    }

    CHECK(service.emit(make_record("over")) == DiagnosticDelivery::dropped);
    CHECK(service.emit(make_record("over again")) == DiagnosticDelivery::dropped);

    const auto snapshot = diagnostics.snapshot();
    CHECK(snapshot.dropped == 2U);
    CHECK(snapshot.display_dropped == 0U);
    CHECK_FALSE(snapshot.file_enabled);
    CHECK(snapshot.written == 0U);
}

TEST_CASE("Logging backend: file output writes escaped JSON lines and counts them", "[standalone-terminal][standalone-st09a]")
{
    const TemporaryLogFile log{"st09a_backend_test.log"};
    HostDiagnostics diagnostics;
    const auto service = diagnostics.service_interface();

    REQUIRE(diagnostics.open_file(log.path).is_ok());
    CHECK(diagnostics.snapshot().file_enabled);

    auto tagged = make_record("quote \" and back \\ slash");
    tagged.session = 7U;
    tagged.request = 9U;
    tagged.message_id = 42U;
    CHECK(service.emit(tagged) == DiagnosticDelivery::accepted);
    CHECK(service.emit(make_record("plain line", DiagnosticLevel::warning)) == DiagnosticDelivery::accepted);
    REQUIRE(diagnostics.service_file().is_ok());
    REQUIRE(diagnostics.close_file().is_ok());

    const auto content = read_whole_file(log.path);
    CHECK(content.find("\"seq\":1") != std::string::npos);
    CHECK(content.find("\"session\":7") != std::string::npos);
    CHECK(content.find("\"request\":9") != std::string::npos);
    CHECK(content.find("\"id\":42") != std::string::npos);
    CHECK(content.find("quote \\\" and back \\\\ slash") != std::string::npos);
    CHECK(content.find("plain line") != std::string::npos);
    // Two lines, each a terminated object.
    std::size_t lines = 0U;
    for (const char value : content)
    {
        lines += value == '\n' ? 1U : 0U;
    }
    CHECK(lines == 2U);

    const auto snapshot = diagnostics.snapshot();
    CHECK(snapshot.written == 2U);
    CHECK_FALSE(snapshot.file_enabled);
    CHECK(snapshot.file_error == StatusCode::ok);
}

TEST_CASE("Logging backend: file open guards", "[standalone-terminal][standalone-st09a]")
{
    const TemporaryLogFile log{"st09a_backend_guard.log"};
    HostDiagnostics diagnostics;

    // An absent path is a no-op success: logging stays optional.
    REQUIRE(diagnostics.open_file(nullptr).is_ok());
    REQUIRE(diagnostics.open_file("").is_ok());
    CHECK_FALSE(diagnostics.snapshot().file_enabled);

    REQUIRE(diagnostics.open_file(log.path).is_ok());
    // A repeated open is rejected and recorded on the snapshot.
    CHECK(diagnostics.open_file(log.path).code == StatusCode::invalid_argument);
    CHECK(diagnostics.snapshot().file_error == StatusCode::invalid_argument);
    REQUIRE(diagnostics.close_file().is_ok());

    // An over-long path is rejected before any filesystem touch.
    std::array<char, 300U> huge{};
    huge.fill('a');
    huge.back() = '\0';
    CHECK(diagnostics.open_file(huge.data()).code == StatusCode::invalid_argument);
}

TEST_CASE("Logging backend: a new diagnostic file writes the legacy bytes and never replaces a file", "[standalone-terminal][standalone-st09b]")
{
    const TemporaryLogFile legacy{"st09b_writer_legacy.log"};
    const TemporaryLogFile fresh{"st09b_writer_new.log"};
    auto record = make_record("same \" bytes \\ here", DiagnosticLevel::warning);
    record.sequence = 5U;
    record.session = 3U;
    {
        DiagnosticFileWriter replaced;
        DiagnosticFileWriter created;
        REQUIRE(replaced.open_replace(legacy.path).is_ok());
        REQUIRE(created.open_new(fresh.path).is_ok());
        REQUIRE(replaced.write(record).is_ok());
        REQUIRE(created.write(record).is_ok());
        REQUIRE(replaced.close().is_ok());
        REQUIRE(created.close().is_ok());
        CHECK_FALSE(created.is_open());
    }
    const auto line = read_whole_file(fresh.path);
    CHECK(line == read_whole_file(legacy.path));
    CHECK(line.find("\"seq\":5") != std::string::npos);

    // The same path again: refused, and the file is untouched.
    DiagnosticFileWriter again;
    CHECK(again.open_new(fresh.path).code == StatusCode::unavailable);
    CHECK_FALSE(again.is_open());
    CHECK(read_whole_file(fresh.path) == line);

    // A backup rotation would replace also refuses the open.
    const TemporaryLogFile guarded{"st09b_writer_guarded.log"};
    std::FILE* backup = std::fopen("st09b_writer_guarded.log.1", "wb");
    REQUIRE(backup != nullptr);
    REQUIRE(std::fputs("operator data", backup) >= 0);
    REQUIRE(std::fclose(backup) == 0);
    DiagnosticFileWriter blocked;
    CHECK(blocked.open_new(guarded.path).code == StatusCode::unavailable);
    CHECK(read_whole_file("st09b_writer_guarded.log.1") == "operator data");
    CHECK(read_whole_file(guarded.path).empty());
    CHECK(blocked.open_new(nullptr).code == StatusCode::invalid_argument);
    CHECK(blocked.open_new("").code == StatusCode::invalid_argument);

    // A non-ASCII UTF-8 name opens; on Windows invalid UTF-8 is refused.
    // The narrow remove() cannot name it on Windows, so clean up by UTF-8 path.
    constexpr const char* named = "st09b-se\xC3\xB1" "al.log";
    const auto remove_named = [&]
    {
        std::u8string text;
        for (const char* at = named; *at != '\0'; ++at)
        {
            text.push_back(static_cast<char8_t>(*at));
        }
        std::error_code ignored;
        std::filesystem::remove(std::filesystem::path{text}, ignored);
    };
    remove_named();
    DiagnosticFileWriter utf8;
    REQUIRE(utf8.open_new(named).is_ok());
    REQUIRE(utf8.write(record).is_ok());
    REQUIRE(utf8.close().is_ok());
#if defined(_WIN32)
    DiagnosticFileWriter invalid;
    CHECK(invalid.open_new("st09b-bad-\xFF" ".log").code == StatusCode::invalid_argument);
#else
    CHECK(read_whole_file(named) == line);
#endif
    remove_named();
}

TEST_CASE("Logging backend: a new file's rotation replaces only the backup it made", "[standalone-terminal][standalone-st09b]")
{
    const TemporaryLogFile log{"st09b_rotation.log"};
    const auto record = make_record("rotate me");
    // About 128 bytes a line against a 200-byte limit: every second write rotates.
    DiagnosticFileWriter writer{200U};
    REQUIRE(writer.open_new(log.path).is_ok());
    REQUIRE(writer.write(record).is_ok());
    REQUIRE(writer.write(record).is_ok()); // first rotation: creates the backup
    CHECK(read_whole_file("st09b_rotation.log.1").find("rotate me") != std::string::npos);
    REQUIRE(writer.write(record).is_ok()); // its own backup may be replaced
    REQUIRE(writer.close().is_ok());

    // A backup another program made after the open is never overwritten.
    const TemporaryLogFile late{"st09b_rotation_late.log"};
    DiagnosticFileWriter guarded{200U};
    REQUIRE(guarded.open_new(late.path).is_ok());
    REQUIRE(guarded.write(record).is_ok());
    std::FILE* backup = std::fopen("st09b_rotation_late.log.1", "wb");
    REQUIRE(backup != nullptr);
    REQUIRE(std::fputs("operator data", backup) >= 0);
    REQUIRE(std::fclose(backup) == 0);
    CHECK(guarded.write(record).code == StatusCode::io_error);
    CHECK_FALSE(guarded.is_open());
    CHECK(read_whole_file("st09b_rotation_late.log.1") == "operator data");
    CHECK(read_whole_file(late.path).find("rotate me") != std::string::npos);
}
