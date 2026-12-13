/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/remote_modem/ale1_wire.hpp"

#include "radio_wire_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace modem_test
{
namespace
{

namespace remote = modem_app::remote;
namespace st = modem_app::station;

std::vector<std::byte> bytes_of(std::string_view hex)
{
    std::vector<std::byte> out;
    int high = -1;
    for (const char c : hex)
    {
        int value = -1;
        if (c >= '0' && c <= '9')
        {
            value = c - '0';
        }
        else if (c >= 'a' && c <= 'f')
        {
            value = 10 + c - 'a';
        }
        else if (c >= 'A' && c <= 'F')
        {
            value = 10 + c - 'A';
        }
        if (value < 0)
        {
            continue;
        }
        if (high < 0)
        {
            high = value;
        }
        else
        {
            out.push_back(static_cast<std::byte>((high << 4) | value));
            high = -1;
        }
    }
    return out;
}

std::vector<std::byte> frame_bytes(const remote::FrameHeader& header, std::span<const std::byte> payload)
{
    std::array<std::byte, remote::max_frame_bytes> buffer{};
    const auto size = remote::encode_frame(header, payload, buffer);
    REQUIRE(size.has_value());
    return {buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(*size)};
}

// The worked vectors of the wire reference, section 11.
constexpr std::string_view ready_vector = "41 4C 45 31 01 00 04 00 00 00 00 00 08 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00 07 00 00 00 00 00 00 00";
constexpr std::string_view hello_vector = "41 4C 45 31 01 00 01 00 01 00 00 00 13 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00"
                                          "07 00 00 00 00 00 00 00 01 00 01 00 01 00 01 02 00 50 43";
constexpr std::string_view heartbeat_vector = "41 4C 45 31 01 00 01 00 02 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00";
constexpr std::string_view scan_hold_vector = "41 4C 45 31 01 00 01 00 21 00 00 00 29 00 00 00 01 00 00 00 00 00 00 00 03 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00"
                                              "03 00 00 00 00 00 00 00 04 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01";
constexpr std::string_view set_utc_vector = "41 4C 45 31 01 00 01 00 07 00 00 00 21 00 00 00 01 00 00 00 00 00 00 00 05 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00"
                                            "00 00 00 00 00 00 00 00 04 00 00 00 00 00 00 00 E8 03 00 00 00 00 00 00 01 0A 00 00 00 A0 BB 0D 00";
constexpr std::string_view heartbeat_result_vector = "41 4C 45 31 01 00 02 00 02 00 00 00 36 00 00 00 01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00"
                                                     "03 00 00 03 00 00 00 00 00 00 00 04 00 00 00 00 00 00 00 05 00 00 00 00 00 00 00 06 00 00 00 00 00 00 00 00 00 00 00 00"
                                                     "00 00 00 05 00 00 00 00 00 00 00 00 00 00 00 00";

// What the embedded modem on COM9 answered to Hello and GetSnapshot (completed result
// payloads, the 40-byte headers removed), captured read-only on 2026-11-28.
constexpr std::string_view board_hello_payload = "030000010000000000000001000000000000000200000000000000000000000000000000000000000000000200000000000000000000010007000000000000000c00"
                                                 "49003600155138343832383628006d6f64656d2d6669726d776172652d66756c6c204e6f7620323820323032362030373a35323a343400000c00726563656976652d"
                                                 "7363616e2010200f5a1101000100020001000300010004000100050001000600010007000100100003001100010012000300130001002000030021000f0022000300"
                                                 "2800010029000100300001000000e100e8030000b80b0000004000000010030000000000002000";
constexpr std::string_view board_snapshot_payload = "030000010000000000000001000000000000000200000000000000000000000000000000000000000000000200000000000000000000011400000000000000010000"
                                                    "000000000001000000000000000200000000000000000000000000000000000000000000000200000000000000000000000001000000000000000001000201000300"
                                                    "030300000600000000000000010000000000000000000000000000000000000000000000000000000000000000000000000000000d12000001000012000101000013"
                                                    "0000010000200000010000200001000700210000000700210001000c00210002000c002100030100002200000001002200010001002800000100002900000100003"
                                                    "900636f6e74726f6c6c6572206c6f73743b207265636569766520616e64207363616e2073746f7070656420286c6f737320706f6c696379203329020000000000000000";

} // namespace

TEST_CASE("The worked request vectors are what the encoder writes", "[remote-serial][wire]")
{
    std::array<std::byte, remote::max_payload_bytes> payload{};
    constexpr std::array<std::byte, 1> client{std::byte{1}};

    auto size = remote::encode_hello({.transport_epoch = 7U, .client_id = client, .client_name = "PC"}, payload);
    REQUIRE(size.has_value());
    CHECK(frame_bytes({remote::FrameKind::request, 1U, 0U, 0U, 1U, 0U}, std::span{payload}.first(*size)) == bytes_of(hello_vector));

    CHECK(frame_bytes({remote::FrameKind::request, 2U, 0U, 1U, 2U, 2U}, {}) == bytes_of(heartbeat_vector));

    st::StationRequest hold{};
    hold.operation = st::Operation::scan;
    hold.scan_action = st::ScanAction::hold;
    hold.scope = {3U, 4U, 99U, 98U, 97U}; // Only the fields Scan uses reach the wire.
    size = remote::encode_station_request(hold, payload);
    REQUIRE(size.has_value());
    CHECK(frame_bytes({remote::FrameKind::request, 0x21U, 0U, 1U, 3U, 2U}, std::span{payload}.first(*size)) == bytes_of(scan_hold_vector));

    size = remote::encode_set_utc({.expected_utc_revision = 0U, .reference_time_request = 4U, .anchor_unix_ms = 1000, .uncertainty_ms = 10U, .valid_for_ms = 900'000U}, payload);
    REQUIRE(size.has_value());
    CHECK(frame_bytes({remote::FrameKind::request, 7U, 0U, 1U, 5U, 2U}, std::span{payload}.first(*size)) == bytes_of(set_utc_vector));
}

TEST_CASE("A frame split at any byte is one message, and two frames together are two", "[remote-serial][wire]")
{
    const auto ready = bytes_of(ready_vector);
    for (std::size_t split = 1U; split < ready.size(); ++split)
    {
        remote::FrameParser parser;
        remote::Frame frame;
        std::span<const std::byte> first{ready.data(), split};
        CHECK(parser.feed(first, frame) == remote::ParseStatus::need_more);
        CHECK(first.empty());
        std::span<const std::byte> second{ready.data() + split, ready.size() - split};
        REQUIRE(parser.feed(second, frame) == remote::ParseStatus::frame);
        CHECK(frame.header.kind == remote::FrameKind::transport_ready);
        CHECK(frame.header.boot == 2U);
        std::uint64_t epoch{};
        CHECK(remote::decode_transport_ready(frame.payload, epoch));
        CHECK(epoch == 7U);
    }
    auto both = bytes_of(heartbeat_vector);
    const auto scan = bytes_of(scan_hold_vector);
    both.insert(both.end(), scan.begin(), scan.end());
    remote::FrameParser parser;
    remote::Frame frame;
    std::span<const std::byte> input{both};
    REQUIRE(parser.feed(input, frame) == remote::ParseStatus::frame);
    CHECK(frame.header.code == 2U);
    CHECK(frame.payload.empty());
    REQUIRE(parser.feed(input, frame) == remote::ParseStatus::frame);
    CHECK(frame.header.code == 0x21U);
    CHECK(frame.payload.size() == 41U);
    CHECK(input.empty());
}

TEST_CASE("A bad header ends the stream before any payload is taken", "[remote-serial][wire]")
{
    auto oversized = bytes_of(heartbeat_vector);
    oversized[12] = std::byte{0x01};
    oversized[13] = std::byte{0x40}; // 16,385 bytes
    remote::FrameParser parser;
    remote::Frame frame;
    std::span<const std::byte> input{oversized};
    CHECK(parser.feed(input, frame) == remote::ParseStatus::error);
    CHECK(parser.error() == remote::ParseError::oversized);
    // It stays failed: nothing is searched for another magic.
    auto good = bytes_of(heartbeat_vector);
    std::span<const std::byte> again{good};
    CHECK(parser.feed(again, frame) == remote::ParseStatus::error);
    parser.reset();
    again = good;
    CHECK(parser.feed(again, frame) == remote::ParseStatus::frame);

    const auto fails = [](std::size_t index, std::byte value, remote::ParseError expected)
    {
        auto bad = bytes_of(heartbeat_vector);
        bad[index] = value;
        remote::FrameParser local;
        remote::Frame ignored;
        std::span<const std::byte> view{bad};
        CHECK(local.feed(view, ignored) == remote::ParseStatus::error);
        CHECK(local.error() == expected);
    };
    fails(0U, std::byte{0x42}, remote::ParseError::bad_magic);
    fails(4U, std::byte{2}, remote::ParseError::bad_version);
    fails(5U, std::byte{1}, remote::ParseError::bad_version);
    fails(6U, std::byte{9}, remote::ParseError::bad_kind);
    fails(7U, std::byte{1}, remote::ParseError::bad_flags_or_reserved);
    fails(10U, std::byte{1}, remote::ParseError::bad_flags_or_reserved);
}

TEST_CASE("The worked Heartbeat result decodes to its outcome", "[remote-serial][wire]")
{
    const auto bytes = bytes_of(heartbeat_result_vector);
    remote::FrameParser parser;
    remote::Frame frame;
    std::span<const std::byte> input{bytes};
    REQUIRE(parser.feed(input, frame) == remote::ParseStatus::frame);
    remote::ResultPayload result;
    REQUIRE(remote::split_result(frame.payload, result));
    CHECK(result.outcome.phase == st::Phase::completed);
    CHECK(result.outcome.status == st::Status::ok);
    CHECK(result.outcome.scope == st::Scope{3U, 4U, 5U, 6U, 0U});
    CHECK(result.outcome.saved_revision == 5U);
    CHECK(result.body.empty());
}

TEST_CASE("The embedded modem's own Hello answer decodes, and says what it implements", "[remote-serial][wire][board]")
{
    const auto payload = bytes_of(board_hello_payload);
    remote::ResultPayload result;
    REQUIRE(remote::split_result(payload, result));
    CHECK(result.outcome.phase == st::Phase::completed);
    CHECK(result.outcome.scope.station_epoch == 1U);
    CHECK(result.outcome.saved_revision == 2U);
    remote::Reader reader{result.body};
    remote::HelloInfo info;
    REQUIRE(remote::decode_hello_info(reader, info));
    CHECK(reader.done());
    CHECK(info.major == 1U);
    CHECK(info.minor == 0U);
    CHECK(info.transport_epoch == 7U);
    CHECK(info.device_id.size() == 12U);
    CHECK(info.firmware.view() == "modem-firmware-full Nov 28 2026 07:52:44");
    CHECK(info.core_revision.empty());
    CHECK(info.station_revision.view() == "receive-scan");
    CHECK(info.limits == st::FieldLimit{32U, 16U, 32U, 15U, 90U});
    CHECK(info.heartbeat_ms == 1000U);
    CHECK(info.loss_ms == 3000U);
    CHECK(info.payload_max == 16'384U);
    CHECK(info.event_ring_count == 32U);
    // It lists the mandatory operations and no transmit operation.
    const auto has = [&info](st::Operation operation)
    { return std::ranges::any_of(info.capabilities.values(), [operation](const st::Capability& capability) { return capability.operation == operation; }); };
    CHECK(info.capabilities.size() == 17U);
    CHECK(has(st::Operation::set_receive_enabled));
    CHECK(has(st::Operation::scan));
    CHECK_FALSE(has(st::Operation::call));
    CHECK_FALSE(has(st::Operation::sound));
}

TEST_CASE("The embedded modem's own Snapshot decodes completely", "[remote-serial][wire][board]")
{
    const auto payload = bytes_of(board_snapshot_payload);
    remote::ResultPayload result;
    REQUIRE(remote::split_result(payload, result));
    remote::Reader reader{result.body};
    bool present{};
    remote::WireSnapshot wire;
    REQUIRE(remote::decode_snapshot_body(reader, present, wire));
    CHECK(present);
    CHECK(reader.done());
    CHECK(wire.revision == 20U);
    CHECK(wire.snapshot.scope == st::Scope{1U, 1U, 2U, 0U, 0U});
    CHECK(wire.snapshot.saved_revision == 2U);
    CHECK(wire.snapshot.receive == st::ReceivePhase::stopped);
    CHECK(wire.snapshot.diagnostic.view() == "controller lost; receive and scan stopped (loss policy 3)");
    CHECK(wire.snapshot.clock.utc_revision == 2U);
    CHECK_FALSE(wire.snapshot.clock.mapping.has_value());
}

TEST_CASE("Settings round trip, and a short or long value is refused rather than repaired", "[remote-serial][wire]")
{
    st::Settings settings;
    REQUIRE(settings.profile_id.assign("field-1"));
    REQUIRE(settings.profile_name.assign("Field 1"));
    REQUIRE(settings.own.assign("KG7HF"));
    st::Channel channel;
    REQUIRE(channel.id.assign("c1"));
    REQUIRE(channel.name.assign("40m ALE"));
    channel.frequency_hz = 7'102'000U;
    channel.tx_allowed = true;
    REQUIRE(settings.channels.push_back(channel));
    st::Group group;
    REQUIRE(group.id.assign("g1"));
    REQUIRE(group.name.assign("Night"));
    REQUIRE(group.channel_indices.push_back(0U));
    group.dwell_ms = 250U;
    group.tx_allowed = true;
    REQUIRE(settings.groups.push_back(group));
    settings.selected_group = 0U;
    settings.parked_tx_hz = 7'102'000U;
    settings.sounding_seconds = 10U;
    settings.call_scan_seconds = 20U;
    settings.tx_preference = true;
    settings.loss_policy = st::LossPolicy::receive_scan_only;
    settings.link_timeout_seconds = 600U;

    std::array<std::byte, remote::max_payload_bytes> buffer{};
    remote::Writer writer{buffer};
    remote::encode_settings(writer, settings);
    REQUIRE(writer.ok());
    remote::Reader reader{writer.written()};
    st::Settings decoded;
    REQUIRE(remote::decode_settings(reader, decoded));
    CHECK(reader.done());
    CHECK(decoded == settings);
    CHECK(decoded.schema == 2U);
    CHECK(decoded.link_timeout_seconds == 600U);

    // A schema 1 record is the same bytes without the last four: it carries no
    // timeout, and reading it leaves the default.
    auto earlier = settings;
    earlier.schema = 1U;
    earlier.link_timeout_seconds = st::default_link_timeout_seconds;
    std::array<std::byte, remote::max_payload_bytes> earlier_buffer{};
    remote::Writer earlier_writer{earlier_buffer};
    remote::encode_settings(earlier_writer, earlier);
    REQUIRE(earlier_writer.ok());
    CHECK(earlier_writer.size() + 4U == writer.size());
    remote::Reader earlier_reader{earlier_writer.written()};
    st::Settings earlier_decoded;
    REQUIRE(remote::decode_settings(earlier_reader, earlier_decoded));
    CHECK(earlier_reader.done());
    CHECK(earlier_decoded == earlier);
    CHECK(earlier_decoded.link_timeout_seconds == 30U);
    // A record that says schema 2 and stops where schema 1 does is short, not schema 1.
    auto claimed = std::vector<std::byte>{earlier_writer.written().begin(), earlier_writer.written().end()};
    claimed[0] = std::byte{2};
    remote::Reader claimed_reader{claimed};
    st::Settings refused;
    CHECK_FALSE(remote::decode_settings(claimed_reader, refused));

    // One byte missing, and one byte too many, are both invalid.
    remote::Reader shorter{writer.written().first(writer.size() - 1U)};
    st::Settings ignored;
    CHECK_FALSE(remote::decode_settings(shorter, ignored));
    auto longer = std::vector<std::byte>{writer.written().begin(), writer.written().end()};
    longer.push_back(std::byte{0});
    remote::Reader extra{longer};
    CHECK(remote::decode_settings(extra, ignored));
    CHECK_FALSE(extra.done());
}

TEST_CASE("A field that is not canonical is invalid, not guessed", "[remote-serial][wire]")
{
    const std::array<std::byte, 1> two{std::byte{2}};
    remote::Reader not_bool{two};
    CHECK_FALSE(not_bool.boolean());
    CHECK_FALSE(not_bool.ok());

    // Text with a NUL, and text that is not UTF-8.
    const std::array<std::byte, 4> nul{std::byte{2}, std::byte{0}, std::byte{'A'}, std::byte{0}};
    remote::Reader with_nul{nul};
    static_cast<void>(with_nul.text(8U));
    CHECK_FALSE(with_nul.ok());
    const std::array<std::byte, 4> bad{std::byte{2}, std::byte{0}, std::byte{0xC3}, std::byte{0x28}};
    remote::Reader not_utf8{bad};
    static_cast<void>(not_utf8.text(8U));
    CHECK_FALSE(not_utf8.ok());
    // A length over the field's bound.
    const std::array<std::byte, 5> over{std::byte{3}, std::byte{0}, std::byte{'A'}, std::byte{'B'}, std::byte{'C'}};
    remote::Reader too_long{over};
    static_cast<void>(too_long.text(2U));
    CHECK_FALSE(too_long.ok());

    CHECK(remote::valid_utf8("plain"));
    CHECK(remote::valid_utf8("caf\xC3\xA9"));
    CHECK_FALSE(remote::valid_utf8("\xED\xA0\x80")); // a surrogate
    CHECK_FALSE(remote::valid_utf8("\xC0\x80"));     // overlong
}

TEST_CASE("Station requests carry only the scope their operation uses", "[remote-serial][wire]")
{
    const st::Scope full{1U, 2U, 3U, 4U, 5U};
    CHECK(remote::scope_for(st::Operation::stop_ale, false, full) == st::Scope{});
    CHECK(remote::scope_for(st::Operation::set_transmit_enabled, false, full) == st::Scope{});
    CHECK(remote::scope_for(st::Operation::set_transmit_enabled, true, full) == st::Scope{1U, 0U, 3U, 0U, 0U});
    CHECK(remote::scope_for(st::Operation::set_receive_enabled, false, full) == st::Scope{1U, 0U, 0U, 0U, 0U});
    CHECK(remote::scope_for(st::Operation::set_receive_enabled, true, full) == st::Scope{1U, 2U, 0U, 0U, 0U});
    CHECK(remote::scope_for(st::Operation::call, false, full) == st::Scope{1U, 2U, 0U, 4U, 0U});
    CHECK(remote::scope_for(st::Operation::unlink, false, full) == st::Scope{1U, 2U, 0U, 0U, 5U});
    CHECK(remote::scope_for(st::Operation::apply_settings, false, full) == st::Scope{1U, 0U, 3U, 0U, 0U});
}

TEST_CASE("Events decode from their records and an unknown kind is refused", "[remote-serial][wire]")
{
    std::array<std::byte, remote::max_event_record_bytes> buffer{};
    remote::Writer writer{buffer};
    // EventMeta for a link_transition: kind 3, boot 9, sequence 5.
    writer.u16(3U);
    writer.u64(9U);
    writer.u64(5U);
    writer.u64(1U); // station epoch
    writer.u64(0U); // input epoch
    writer.u64(0U); // channel generation
    writer.boolean(false);
    writer.u64(1'234'567U);
    writer.u8(0U); // occurrence
    writer.boolean(false);
    writer.boolean(false);
    writer.u8(0U); // live
    // Body: link_transition.
    writer.u64(77U);
    writer.u64(2U);
    writer.u8(0U);
    writer.u8(0U);
    writer.u8(1U);
    writer.text("W1AW");
    writer.text("KG7HF");
    writer.boolean(true);
    writer.u64(7'102'000U);
    writer.boolean(true);
    writer.boolean(true);
    writer.u8(9U);
    writer.u8(0U);
    writer.boolean(false);
    writer.u16(0U);
    writer.text("");
    REQUIRE(writer.ok());
    st::StationEvent event;
    REQUIRE(remote::decode_event_record(writer.written(), event));
    CHECK(event.meta.kind == st::EventKind::link_transition);
    CHECK(event.meta.boot == 9U);
    CHECK(event.meta.sequence == 5U);
    CHECK(event.delivery == st::EventDelivery::recovered);
    const auto& link = std::get<st::LinkTransition>(event.body);
    CHECK(link.exchange_id == 77U);
    CHECK(link.new_phase == st::LinkPhase::calling);
    CHECK(link.peer.view() == "W1AW");
    CHECK(link.own.view() == "KG7HF");
    CHECK(link.confirmed_hz == std::optional<std::uint64_t>{7'102'000U});
    CHECK(link.lqa_requested);
    CHECK(link.local_ber_code == std::optional<std::uint8_t>{9U});

    // An unknown event kind is refused.
    std::array<std::byte, remote::max_event_record_bytes> other{};
    std::ranges::copy(writer.written(), other.begin());
    other[0] = std::byte{99};
    st::StationEvent refused;
    CHECK_FALSE(remote::decode_event_record(std::span<const std::byte>{other}.first(writer.size()), refused));
}

// --- The radio records of ALE1 1.1 ------------------------------------------------

namespace
{

// A completed ReadRadio body as the firmware writes it, byte by byte: a catalog of
// one (the IC-9100), a saved record of revision 3 that names it, the radio bound on
// its CP2102 in receive, and Apply available.
constexpr std::string_view radio_info_vector = "01"                                        // catalog: one model
                                               "01 00"                                     // model 1
                                               "0C 00 49 63 6F 6D 20 49 43 2D 39 31 30 30" // "Icom IC-9100"
                                               "01"                                        // protocol: CI-V
                                               "03 C0 12 00 00 80 25 00 00 00 4B 00 00"    // 4800, 9600, 19200
                                               "00 4B 00 00"                               // default 19200
                                               "01 01 01"                                  // one stop bit, default 1, PTT by CAT
                                               "01 7C"                                     // default address 7Ch
                                               "01 01 01"                                  // tuner, own USB audio, recognised by USB
                                               "01 03 00 00 00 00 00 00 00"                // a saved record, revision 3
                                               "01 00 00 4B 00 00 01 00 01 7C 01 00"       // model 1, 19200, 1 stop bit, CAT, 7Ch, tuner, path 0
                                               "02 01 00 C4 10 60 EA 00 05 00 00"          // bound, model 1, 10C4:EA60, port 0, receive, no reason
                                               "01 00 00";                                 // Apply available, no inhibit

[[nodiscard]] std::vector<std::byte> radio_info_bytes(const st::RadioInfo& info)
{
    std::array<std::byte, 1024U> buffer{};
    remote::Writer writer{buffer};
    write_radio_info_bytes(writer, info);
    REQUIRE(writer.ok());
    return {writer.written().begin(), writer.written().end()};
}

[[nodiscard]] bool decodes(std::span<const std::byte> bytes)
{
    remote::Reader reader{bytes};
    st::RadioInfo info;
    return remote::decode_radio_info(reader, info) && reader.done();
}

} // namespace

TEST_CASE("The modem's radio information decodes from the bytes its firmware writes", "[remote-serial][wire][radio]")
{
    const auto bytes = bytes_of(radio_info_vector);
    remote::Reader reader{bytes};
    st::RadioInfo info;
    REQUIRE(remote::decode_radio_info(reader, info));
    REQUIRE(reader.done());
    REQUIRE(info.catalog.size() == 1U);
    const auto& model = info.catalog.values()[0];
    CHECK(model.model == 1U);
    CHECK(model.name.view() == "Icom IC-9100");
    CHECK(model.protocol == st::radio_protocol_icom_civ);
    REQUIRE(model.bauds.size() == 3U);
    CHECK(model.bauds.values()[0] == 4800U);
    CHECK(model.bauds.values()[1] == 9600U);
    CHECK(model.bauds.values()[2] == 19200U);
    CHECK(model.default_baud == 19200U);
    CHECK(model.stop_bits == st::radio_stop_bits_one);
    CHECK(model.default_stop_bits == 1U);
    CHECK(model.ptt_methods == 0x01U);
    CHECK(model.civ_address == std::optional<std::uint8_t>{0x7CU});
    CHECK(model.tuner);
    CHECK(model.audio_paths == 0x01U);
    CHECK(model.usb_auto);
    REQUIRE(info.saved.has_value());
    CHECK(info.saved->revision == 3U);
    CHECK(info.saved->setup == st::RadioSetup{1U, 19200U, 1U, 0U, std::uint8_t{0x7CU}, true, 0U});
    CHECK(info.binding.state == st::RadioBindingState::bound);
    CHECK(info.binding.model == 1U);
    CHECK(info.binding.usb_vid == 0x10C4U);
    CHECK(info.binding.usb_pid == 0xEA60U);
    CHECK(info.binding.port == 0U);
    CHECK(info.binding.radio_state == st::RadioControlState::receive);
    CHECK(info.binding.reason.empty());
    CHECK(info.apply_available);
    CHECK(info.apply_inhibit == st::Inhibit::none);
    // The largest RadioInfo the wire reference allows fits its stated bound.
    CHECK(bytes.size() <= 619U);
}

TEST_CASE("The firmware's whole catalog reads back, and a radio this version has no name for is kept as its numbers", "[remote-serial][wire][radio]")
{
    auto info = board_radio_info();
    // A later firmware's radio: a protocol, PTT methods, audio paths and a stop-bit
    // bit that this version has no name for. None of it is an error or is dropped.
    REQUIRE(info.catalog.push_back(radio_model(9U, "Later radio", 7U, {1200U, 115200U}, 115200U, 0x07U, 2U, 0x05U, std::nullopt, false, 0x88U, false)));
    info.saved = st::RadioRecord{4U, st::RadioSetup{9U, 115200U, 2U, 2U, std::nullopt, false, 7U}};
    info.binding = {};
    info.binding.state = st::RadioBindingState::waiting;
    info.binding.model = 9U;
    REQUIRE(info.binding.reason.assign("no device this setup accepts is attached"));
    info.apply_available = false;
    info.apply_inhibit = st::Inhibit::busy;
    const auto bytes = radio_info_bytes(info);
    remote::Reader reader{bytes};
    st::RadioInfo read;
    REQUIRE(remote::decode_radio_info(reader, read));
    REQUIRE(reader.done());
    CHECK(read == info);
    CHECK(bytes.size() <= 619U);

    // Nothing saved and no radio: the modem runs automatic.
    auto bare = board_radio_info();
    bare.binding = {};
    const auto bare_bytes = radio_info_bytes(bare);
    remote::Reader bare_reader{bare_bytes};
    REQUIRE(remote::decode_radio_info(bare_reader, read));
    REQUIRE(bare_reader.done());
    CHECK_FALSE(read.saved.has_value());
    CHECK(read.binding.state == st::RadioBindingState::none);
    CHECK(read.catalog.size() == 3U);

    // An empty catalog is a modem that drives no radio by name: still a valid answer.
    st::RadioInfo none{};
    none.apply_available = false;
    none.apply_inhibit = st::Inhibit::runtime_fault;
    CHECK(decodes(radio_info_bytes(none)));
}

TEST_CASE("Radio information that is not canonical is invalid, and is never repaired", "[remote-serial][wire][radio]")
{
    const auto good = bytes_of(radio_info_vector);
    REQUIRE(decodes(good));

    // Every shorter payload, and one byte more, is refused.
    for (std::size_t length = 0U; length < good.size(); ++length)
    {
        INFO("length " << length);
        CHECK_FALSE(decodes(std::span<const std::byte>{good}.first(length)));
    }
    auto longer = good;
    longer.push_back(std::byte{0});
    CHECK_FALSE(decodes(longer));

    // One byte of the worked vector changed at a time. The offsets are those of
    // radio_info_vector above.
    const auto changed = [&good](std::size_t offset, unsigned value)
    {
        auto bytes = good;
        REQUIRE(offset < bytes.size());
        bytes[offset] = static_cast<std::byte>(value);
        return bytes;
    };
    CHECK_FALSE(decodes(changed(0U, 9U)));    // Nine catalog entries: over the bound, and not there.
    CHECK_FALSE(decodes(changed(1U, 0U)));    // A catalog entry numbered zero (automatic).
    CHECK_FALSE(decodes(changed(3U, 32U)));   // A name longer than 31 bytes.
    CHECK_FALSE(decodes(changed(5U, 0xFFU))); // A name that is not UTF-8.
    CHECK_FALSE(decodes(changed(18U, 5U)));   // Five baud rates.
    CHECK_FALSE(decodes(changed(38U, 2U)));   // The address flag is neither 0 nor 1.
    CHECK_FALSE(decodes(changed(39U, 0U)));   // An address written as present and zero.
    CHECK_FALSE(decodes(changed(40U, 2U)));   // The tuner flag is neither 0 nor 1.
    CHECK_FALSE(decodes(changed(42U, 3U)));   // The USB flag is neither 0 nor 1.
    CHECK_FALSE(decodes(changed(43U, 2U)));   // The saved flag is neither 0 nor 1.
    CHECK_FALSE(decodes(changed(44U, 0U)));   // A saved record with revision zero.
    CHECK_FALSE(decodes(changed(61U, 0U)));   // The saved address written as present and zero.
    CHECK_FALSE(decodes(changed(64U, 4U)));   // A binding state that is not defined.
    CHECK_FALSE(decodes(changed(72U, 8U)));   // A radio state that is not defined.
    CHECK_FALSE(decodes(changed(73U, 64U)));  // A reason longer than 63 bytes.
    CHECK_FALSE(decodes(changed(75U, 2U)));   // The availability flag is neither 0 nor 1.
    CHECK_FALSE(decodes(changed(75U, 0U)));   // Not available, with no inhibit to say why.
    CHECK_FALSE(decodes(changed(76U, 12U)));  // Available, and inhibited as busy.
    CHECK_FALSE(decodes(changed(76U, 14U)));  // An inhibit that is not defined.

    // The same number for two catalog entries names no radio.
    auto twice = board_radio_info();
    twice.catalog.values()[1].model = 1U;
    CHECK_FALSE(decodes(radio_info_bytes(twice)));

    // A setup alone: whole, and nothing after it.
    std::array<std::byte, 32U> buffer{};
    remote::Writer writer{buffer};
    remote::encode_radio_setup(writer, st::RadioSetup{2U, 4800U, 2U, 0U, std::nullopt, false, 1U});
    REQUIRE(writer.ok());
    CHECK(writer.size() == 11U);
    remote::Reader reader{writer.written()};
    st::RadioSetup setup;
    REQUIRE(remote::decode_radio_setup(reader, setup));
    REQUIRE(reader.done());
    CHECK(setup == st::RadioSetup{2U, 4800U, 2U, 0U, std::nullopt, false, 1U});
}

TEST_CASE("ReadRadio is sent with no payload, and ApplyRadio with the station epoch and the setup alone", "[remote-serial][wire][radio]")
{
    std::array<std::byte, remote::max_payload_bytes> payload{};
    const st::Scope full{1U, 2U, 3U, 4U, 5U};
    CHECK(remote::scope_for(st::Operation::read_radio, false, full) == st::Scope{});
    CHECK(remote::scope_for(st::Operation::apply_radio, false, full) == st::Scope{1U, 0U, 0U, 0U, 0U});

    st::StationRequest read{};
    read.correlation = 1U;
    read.binding = 1U;
    read.operation = st::Operation::read_radio;
    read.scope = full; // A scope the caller filled in is not sent: ReadRadio has no payload.
    CHECK(remote::encode_station_request(read, payload) == std::optional<std::size_t>{0U});

    st::StationRequest apply{};
    apply.correlation = 2U;
    apply.binding = 1U;
    apply.operation = st::Operation::apply_radio;
    apply.scope = full;
    // Without a setup there is nothing to send.
    CHECK_FALSE(remote::encode_station_request(apply, payload).has_value());
    apply.radio = st::RadioSetup{1U, 19200U, 1U, 0U, std::uint8_t{0x7CU}, true, 0U};
    const auto size = remote::encode_station_request(apply, payload);
    REQUIRE(size.has_value());
    // The reference's bound: a Scope and a RadioSetup with a CI-V address, 52 bytes.
    CHECK(*size == 52U);
    const auto expected = bytes_of("01 00 00 00 00 00 00 00"                                                                         // station_epoch
                                   "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00" // the four fields ApplyRadio does not use
                                   "01 00 00 4B 00 00 01 00 01 7C 01 00");
    CHECK(std::ranges::equal(std::span<const std::byte>{payload}.first(*size), expected));

    // The FT-817 through its Digirig: no address, eleven bytes after the scope.
    apply.radio = st::RadioSetup{2U, 4800U, 2U, 0U, std::nullopt, false, 1U};
    const auto ft817 = remote::encode_station_request(apply, payload);
    REQUIRE(ft817.has_value());
    CHECK(*ft817 == 51U);
    CHECK(std::ranges::equal(std::span<const std::byte>{payload}.subspan(40U, 11U), bytes_of("02 00 C0 12 00 00 02 00 00 00 01")));

    // Automatic: model zero and every other field zero.
    apply.radio = st::RadioSetup{};
    const auto automatic = remote::encode_station_request(apply, payload);
    REQUIRE(automatic.has_value());
    CHECK(std::ranges::equal(std::span<const std::byte>{payload}.subspan(40U, 11U), bytes_of("00 00 00 00 00 00 00 00 00 00 00")));
}

} // namespace modem_test
