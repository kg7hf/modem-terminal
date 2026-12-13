/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The ALE1 v1.0 wire codec: frames, the bounded stream parser, and the payloads
// the PC side of a remote station sends and reads.
//
// 50K view: this file turns the station's portable values (shared/station/
// ale_contract.hpp) into bytes for the ordered serial stream to the embedded
// modem and back. It has no COM port, clock, thread or Qt in it, so
// the same source can sit on either end of the wire.
//
// Detailed view: the layout is the one in docs/AI/design/modem.terminal.
// remote-ale-wire.md, sections 2 and 4 to 9. A decoder rejects what the
// reference calls structurally invalid: an unknown enum value, a boolean that
// is not 0 or 1, text that is not UTF-8 or holds NUL, a count over its bound,
// a length that runs past the payload and any byte left over. Nothing is
// clamped or repaired. Encoders write into a caller's buffer and report failure
// instead of truncating. No call allocates.
//
// 5th-grade view: this is the translator. Letters in, letters out; if a word
// does not make sense it says so, it never guesses.

#include "shared/station/ale_contract.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace modem_app::remote
{

namespace st = ::modem_app::station;

inline constexpr std::size_t header_bytes = 40U;
inline constexpr std::size_t max_payload_bytes = 16'384U;
inline constexpr std::size_t max_frame_bytes = header_bytes + max_payload_bytes;
inline constexpr std::size_t max_event_record_bytes = 4'096U;

enum class FrameKind : std::uint8_t
{
    request = 1,
    result = 2,
    event = 3,
    transport_ready = 4
};

// The fixed 40-byte header. For a request or result `code` is the operation ID,
// for an event the event kind, for transport_ready zero.
struct FrameHeader
{
    FrameKind kind{FrameKind::request};
    std::uint16_t code{};
    std::uint32_t payload_bytes{};
    std::uint64_t session{};
    std::uint64_t request{}; // Request ID, or the event sequence.
    std::uint64_t boot{};
};

// --- Byte writer and reader -------------------------------------------------

// Appends little-endian fields to a caller's buffer. The first field that does
// not fit marks the writer failed and later writes are ignored, so a caller
// checks ok() once at the end.
class Writer
{
public:
    explicit Writer(std::span<std::byte> out) noexcept : mOut{out} {}

    void u8(std::uint8_t value) noexcept;
    void u16(std::uint16_t value) noexcept;
    void u32(std::uint32_t value) noexcept;
    void u64(std::uint64_t value) noexcept;
    void i64(std::int64_t value) noexcept;
    void f64(double value) noexcept; // Non-finite fails the writer.
    void boolean(bool value) noexcept { u8(value ? 1U : 0U); }
    // T(N) and B(N): u16 length, then the bytes. The caller has checked N.
    void text(std::string_view value) noexcept;
    void bytes(std::span<const std::byte> value) noexcept;
    void raw(std::span<const std::byte> value) noexcept;

    [[nodiscard]] bool ok() const noexcept { return mOk; }
    [[nodiscard]] std::size_t size() const noexcept { return mUsed; }
    [[nodiscard]] std::span<const std::byte> written() const noexcept { return {mOut.data(), mUsed}; }

private:
    void put(const void* data, std::size_t count) noexcept;
    std::span<std::byte> mOut;
    std::size_t mUsed{};
    bool mOk{true};
};

// Reads little-endian fields from a payload. The first field that does not fit
// or is not canonical marks the reader failed; values read after that are zero.
class Reader
{
public:
    explicit Reader(std::span<const std::byte> in) noexcept : mIn{in} {}

    [[nodiscard]] std::uint8_t u8() noexcept;
    [[nodiscard]] std::uint16_t u16() noexcept;
    [[nodiscard]] std::uint32_t u32() noexcept;
    [[nodiscard]] std::uint64_t u64() noexcept;
    [[nodiscard]] std::int64_t i64() noexcept;
    [[nodiscard]] double f64() noexcept;   // Non-finite fails the reader.
    [[nodiscard]] bool boolean() noexcept; // Only 0 and 1 are valid.
    // A u16-prefixed run, at most `limit` bytes. The text form also needs
    // well-formed UTF-8 with no NUL.
    [[nodiscard]] std::string_view text(std::size_t limit) noexcept;
    [[nodiscard]] std::span<const std::byte> bytes(std::size_t limit) noexcept;
    // The O(X) presence flag.
    [[nodiscard]] bool present() noexcept { return boolean(); }
    void fail() noexcept { mOk = false; }

    [[nodiscard]] bool ok() const noexcept { return mOk; }
    [[nodiscard]] bool done() const noexcept { return mOk && mPos == mIn.size(); }
    [[nodiscard]] std::size_t remaining() const noexcept { return mIn.size() - mPos; }
    // What has not been read yet.
    [[nodiscard]] std::span<const std::byte> rest() const noexcept { return mIn.subspan(mPos); }

private:
    [[nodiscard]] bool take(void* out, std::size_t count) noexcept;
    std::span<const std::byte> mIn;
    std::size_t mPos{};
    bool mOk{true};
};

[[nodiscard]] bool valid_utf8(std::string_view text) noexcept;

// --- Frames -------------------------------------------------------------------

// Writes the header and payload into `out`. Empty when the payload is over the
// bound or `out` is too small.
[[nodiscard]] std::optional<std::size_t> encode_frame(const FrameHeader& header, std::span<const std::byte> payload, std::span<std::byte> out) noexcept;

enum class ParseStatus : std::uint8_t
{
    need_more, // Everything so far is consistent; more bytes are needed.
    frame,     // One complete, validated frame is ready.
    error      // Structurally invalid: the session ends, nothing is resynchronised.
};

enum class ParseError : std::uint8_t
{
    none,
    bad_magic,
    bad_version,
    bad_flags_or_reserved,
    bad_kind,
    oversized
};

// One complete frame. `payload` points into the parser and holds until the next
// call to feed() or reset().
struct Frame
{
    FrameHeader header{};
    std::span<const std::byte> payload{};
};

// Accumulates one bounded frame. Bytes may arrive split at any point and
// several frames may arrive together; the caller feeds the same span again
// until it is empty. A bad header fails before any payload byte is taken.
class FrameParser
{
public:
    // Consumes bytes from the front of `input` until a frame is complete, an
    // error is found or `input` is empty. `input` advances past what was taken.
    [[nodiscard]] ParseStatus feed(std::span<const std::byte>& input, Frame& frame) noexcept;
    // Discards a partial frame and any error; the next byte starts a header.
    void reset() noexcept;
    // True while some, but not all, of a frame has been taken.
    [[nodiscard]] bool partial() const noexcept { return !mFailed && mHave != 0U && !mFrameReady; }
    [[nodiscard]] ParseError error() const noexcept { return mError; }

private:
    [[nodiscard]] bool check_header() noexcept;
    std::array<std::byte, max_frame_bytes> mBuffer{};
    std::size_t mHave{};
    std::size_t mNeed{header_bytes};
    bool mFrameReady{};
    bool mFailed{};
    ParseError mError{ParseError::none};
    FrameHeader mHeader{};
};

// --- Request payloads -----------------------------------------------------------

struct HelloRequest
{
    std::uint64_t transport_epoch{};
    std::uint8_t min_major{1};
    std::uint8_t min_minor{0};
    std::uint8_t max_major{1};
    std::uint8_t max_minor{0};
    std::span<const std::byte> client_id{}; // 1..32 bytes.
    std::string_view client_name{};         // 0..63 bytes of UTF-8.
};

struct SetUtcRequest
{
    std::uint64_t expected_utc_revision{};
    std::uint64_t reference_time_request{};
    std::int64_t anchor_unix_ms{};
    std::optional<std::uint32_t> uncertainty_ms{};
    std::uint32_t valid_for_ms{};
};

// Each returns the payload length written into `out`, or empty when it does not fit
// or a field is out of its bound.
[[nodiscard]] std::optional<std::size_t> encode_hello(const HelloRequest& request, std::span<std::byte> out) noexcept;
[[nodiscard]] std::optional<std::size_t> encode_get_snapshot(std::uint64_t after_revision, std::span<std::byte> out) noexcept;
[[nodiscard]] std::optional<std::size_t> encode_get_request_result(std::uint64_t boot, std::uint64_t session, std::uint64_t request, std::span<std::byte> out) noexcept;
[[nodiscard]] std::optional<std::size_t> encode_set_utc(const SetUtcRequest& request, std::span<std::byte> out) noexcept;
[[nodiscard]] std::optional<std::size_t> encode_read_events(std::uint64_t boot, std::uint64_t next_sequence, std::uint8_t max_count, std::span<std::byte> out) noexcept;
// A station command (settings and station operations 0010..0029, and the radio
// operations 0040 and 0041 of ALE1 1.1). The scope is reduced to the fields that
// operation uses; the others are written as zero. ReadSettings and ReadRadio are
// session reads and carry no scope; ReadRadio has no payload at all.
[[nodiscard]] std::optional<std::size_t> encode_station_request(const st::StationRequest& request, std::span<std::byte> out) noexcept;

void encode_settings(Writer& writer, const st::Settings& settings) noexcept;
// RadioSetup, 11 bytes, or 12 with a CI-V address.
void encode_radio_setup(Writer& writer, const st::RadioSetup& setup) noexcept;
void encode_scope(Writer& writer, const st::Scope& scope) noexcept;

// The scope fields operation `operation` reads (section 6, "Preconditions").
[[nodiscard]] st::Scope scope_for(st::Operation operation, bool enabled, const st::Scope& scope) noexcept;

// --- Result and event payloads ----------------------------------------------------

struct HelloInfo
{
    std::uint8_t major{};
    std::uint8_t minor{};
    std::uint64_t transport_epoch{};
    st::DeviceId device_id{};
    st::BoundedText<st::max_firmware_bytes> firmware{};
    st::BoundedText<st::max_revision_text_bytes> core_revision{};
    st::BoundedText<st::max_revision_text_bytes> station_revision{};
    st::FieldLimit limits{};
    st::BoundedList<st::Capability, st::max_capabilities> capabilities{};
    std::uint16_t station_features{};
    std::uint16_t event_kinds{};
    std::uint32_t heartbeat_ms{};
    std::uint32_t loss_ms{};
    std::uint32_t payload_max{};
    std::uint16_t event_record_max{};
    std::uint8_t event_batch_max{};
    std::uint16_t mutation_cache_count{};
    std::uint32_t mutation_cache_ms{};
    std::uint16_t event_ring_count{};
};

struct TimeSample
{
    std::uint64_t sample_monotonic_us{};
    st::ClockStatus clock{};
};

// What a ReadEvents result says before its records; the records are returned as
// views into the payload, valid while the payload is.
struct EventBatchView
{
    std::uint64_t first_retained{};
    std::uint64_t next_cursor{};
    std::uint64_t lost_before{};
    bool has_more{};
    std::size_t count{};
    std::array<std::span<const std::byte>, st::max_events_per_read> records{};
};

// The completed Snapshot result body: absent when the station says unchanged.
// The wire revision is the board's own; the provider keeps it to itself.
struct WireSnapshot
{
    std::uint64_t revision{};
    st::Snapshot snapshot{}; // revision and binding stay zero: they are the provider's.
};

// Each reads the whole of `in` and succeeds only when it is exactly one value.
[[nodiscard]] bool decode_outcome(Reader& reader, st::Outcome& outcome) noexcept;
[[nodiscard]] bool decode_transport_ready(std::span<const std::byte> payload, std::uint64_t& epoch) noexcept;
[[nodiscard]] bool decode_hello_info(Reader& reader, HelloInfo& info) noexcept;
[[nodiscard]] bool decode_clock_status(Reader& reader, st::ClockStatus& clock) noexcept;
[[nodiscard]] bool decode_time_sample(Reader& reader, TimeSample& sample) noexcept;
[[nodiscard]] bool decode_settings(Reader& reader, st::Settings& settings) noexcept;
[[nodiscard]] bool decode_settings_record(Reader& reader, st::SettingsRecord& record) noexcept;
// The radio records of ALE1 1.1. A catalog's model numbers, protocol numbers and
// the bits of its stop-bit, PTT and audio-path sets are the modem's own and are
// carried as they are, so a radio this version has no name for is still read. A
// count over its bound, a catalog entry numbered zero or numbered twice, a CI-V
// address written as present and zero, a saved record with revision zero, a
// binding state, radio state or inhibit that is not defined, and an availability
// that contradicts its inhibit are structurally invalid.
[[nodiscard]] bool decode_radio_setup(Reader& reader, st::RadioSetup& setup) noexcept;
[[nodiscard]] bool decode_radio_info(Reader& reader, st::RadioInfo& info) noexcept;
// O(Snapshot): `present` false when the station reports no change.
[[nodiscard]] bool decode_snapshot_body(Reader& reader, bool& present, WireSnapshot& snapshot) noexcept;
[[nodiscard]] bool decode_event_batch(Reader& reader, EventBatchView& batch) noexcept;
// One EventRecord blob; `delivery` is left as the default (recovered): it is the
// provider's own record of how the event arrived.
[[nodiscard]] bool decode_event_record(std::span<const std::byte> blob, st::StationEvent& event) noexcept;

// A complete result payload: the Outcome and, when it is completed, the rest of
// the payload as the operation body.
struct ResultPayload
{
    st::Outcome outcome{};
    std::span<const std::byte> body{};
};
[[nodiscard]] bool split_result(std::span<const std::byte> payload, ResultPayload& result) noexcept;

} // namespace modem_app::remote
