/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ale1_wire.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace modem_app::remote
{

namespace
{

constexpr std::array<std::byte, 4> magic{std::byte{0x41}, std::byte{0x4C}, std::byte{0x45}, std::byte{0x31}}; // "ALE1"

// Little-endian store and load, independent of the host byte order.
template <typename Unsigned> void store_le(std::byte* out, Unsigned value) noexcept
{
    for (std::size_t index = 0U; index < sizeof(Unsigned); ++index)
    {
        out[index] = static_cast<std::byte>((value >> (8U * index)) & 0xFFU);
    }
}

template <typename Unsigned> Unsigned load_le(const std::byte* in) noexcept
{
    Unsigned value{};
    for (std::size_t index = 0U; index < sizeof(Unsigned); ++index)
    {
        value = static_cast<Unsigned>(value | (static_cast<Unsigned>(std::to_integer<std::uint8_t>(in[index])) << (8U * index)));
    }
    return value;
}

} // namespace

// --- Writer ---------------------------------------------------------------------

void Writer::put(const void* data, std::size_t count) noexcept
{
    if (!mOk || count > mOut.size() - mUsed)
    {
        mOk = false;
        return;
    }
    if (count != 0U)
    {
        std::memcpy(mOut.data() + mUsed, data, count);
    }
    mUsed += count;
}

void Writer::u8(std::uint8_t value) noexcept
{
    put(&value, 1U);
}

void Writer::u16(std::uint16_t value) noexcept
{
    std::array<std::byte, 2> bytes{};
    store_le(bytes.data(), value);
    put(bytes.data(), bytes.size());
}

void Writer::u32(std::uint32_t value) noexcept
{
    std::array<std::byte, 4> bytes{};
    store_le(bytes.data(), value);
    put(bytes.data(), bytes.size());
}

void Writer::u64(std::uint64_t value) noexcept
{
    std::array<std::byte, 8> bytes{};
    store_le(bytes.data(), value);
    put(bytes.data(), bytes.size());
}

void Writer::i64(std::int64_t value) noexcept
{
    u64(static_cast<std::uint64_t>(value));
}

void Writer::f64(double value) noexcept
{
    if (!std::isfinite(value))
    {
        mOk = false;
        return;
    }
    u64(std::bit_cast<std::uint64_t>(value));
}

void Writer::text(std::string_view value) noexcept
{
    if (value.size() > 0xFFFFU)
    {
        mOk = false;
        return;
    }
    u16(static_cast<std::uint16_t>(value.size()));
    put(value.data(), value.size());
}

void Writer::bytes(std::span<const std::byte> value) noexcept
{
    if (value.size() > 0xFFFFU)
    {
        mOk = false;
        return;
    }
    u16(static_cast<std::uint16_t>(value.size()));
    put(value.data(), value.size());
}

void Writer::raw(std::span<const std::byte> value) noexcept
{
    put(value.data(), value.size());
}

// --- Reader -----------------------------------------------------------------------

bool Reader::take(void* out, std::size_t count) noexcept
{
    if (!mOk || count > mIn.size() - mPos)
    {
        mOk = false;
        return false;
    }
    if (count != 0U)
    {
        std::memcpy(out, mIn.data() + mPos, count);
    }
    mPos += count;
    return true;
}

std::uint8_t Reader::u8() noexcept
{
    std::uint8_t value{};
    static_cast<void>(take(&value, 1U));
    return value;
}

std::uint16_t Reader::u16() noexcept
{
    std::array<std::byte, 2> bytes{};
    return take(bytes.data(), bytes.size()) ? load_le<std::uint16_t>(bytes.data()) : std::uint16_t{};
}

std::uint32_t Reader::u32() noexcept
{
    std::array<std::byte, 4> bytes{};
    return take(bytes.data(), bytes.size()) ? load_le<std::uint32_t>(bytes.data()) : std::uint32_t{};
}

std::uint64_t Reader::u64() noexcept
{
    std::array<std::byte, 8> bytes{};
    return take(bytes.data(), bytes.size()) ? load_le<std::uint64_t>(bytes.data()) : std::uint64_t{};
}

std::int64_t Reader::i64() noexcept
{
    return static_cast<std::int64_t>(u64());
}

double Reader::f64() noexcept
{
    const auto value = std::bit_cast<double>(u64());
    if (!std::isfinite(value))
    {
        mOk = false;
        return 0.0;
    }
    return value;
}

bool Reader::boolean() noexcept
{
    const auto value = u8();
    if (value > 1U)
    {
        mOk = false;
    }
    return value == 1U;
}

std::span<const std::byte> Reader::bytes(std::size_t limit) noexcept
{
    const std::size_t count = u16();
    if (!mOk || count > limit || count > mIn.size() - mPos)
    {
        mOk = false;
        return {};
    }
    const auto view = mIn.subspan(mPos, count);
    mPos += count;
    return view;
}

std::string_view Reader::text(std::size_t limit) noexcept
{
    const auto view = bytes(limit);
    const std::string_view result{reinterpret_cast<const char*>(view.data()), view.size()};
    if (mOk && !valid_utf8(result))
    {
        mOk = false;
        return {};
    }
    return result;
}

bool valid_utf8(std::string_view text) noexcept
{
    std::size_t index = 0U;
    const auto byte_at = [&text](std::size_t position) { return static_cast<std::uint8_t>(text[position]); };
    while (index < text.size())
    {
        const auto lead = byte_at(index);
        if (lead == 0U)
        {
            return false;
        }
        std::size_t length = 1U;
        std::uint32_t code = lead;
        if (lead >= 0x80U)
        {
            std::uint32_t minimum{};
            if (lead >= 0xC2U && lead <= 0xDFU)
            {
                length = 2U;
                code = lead & 0x1FU;
                minimum = 0x80U;
            }
            else if (lead >= 0xE0U && lead <= 0xEFU)
            {
                length = 3U;
                code = lead & 0x0FU;
                minimum = 0x800U;
            }
            else if (lead >= 0xF0U && lead <= 0xF4U)
            {
                length = 4U;
                code = lead & 0x07U;
                minimum = 0x10000U;
            }
            else
            {
                return false;
            }
            if (text.size() - index < length)
            {
                return false;
            }
            for (std::size_t follow = 1U; follow < length; ++follow)
            {
                const auto next = byte_at(index + follow);
                if ((next & 0xC0U) != 0x80U)
                {
                    return false;
                }
                code = (code << 6U) | (next & 0x3FU);
            }
            if (code < minimum || code > 0x10FFFFU || (code >= 0xD800U && code <= 0xDFFFU))
            {
                return false;
            }
        }
        index += length;
    }
    return true;
}

// --- Frames --------------------------------------------------------------------------

std::optional<std::size_t> encode_frame(const FrameHeader& header, std::span<const std::byte> payload, std::span<std::byte> out) noexcept
{
    if (payload.size() > max_payload_bytes || out.size() < header_bytes + payload.size())
    {
        return std::nullopt;
    }
    std::ranges::copy(magic, out.begin());
    out[4] = std::byte{1};
    out[5] = std::byte{0};
    out[6] = static_cast<std::byte>(header.kind);
    out[7] = std::byte{0};
    store_le(out.data() + 8, header.code);
    out[10] = std::byte{0};
    out[11] = std::byte{0};
    store_le(out.data() + 12, static_cast<std::uint32_t>(payload.size()));
    store_le(out.data() + 16, header.session);
    store_le(out.data() + 24, header.request);
    store_le(out.data() + 32, header.boot);
    if (!payload.empty())
    {
        std::memcpy(out.data() + header_bytes, payload.data(), payload.size());
    }
    return header_bytes + payload.size();
}

bool FrameParser::check_header() noexcept
{
    const auto* head = mBuffer.data();
    if (!std::equal(magic.begin(), magic.end(), head))
    {
        mError = ParseError::bad_magic;
        return false;
    }
    if (std::to_integer<std::uint8_t>(head[4]) != 1U || std::to_integer<std::uint8_t>(head[5]) != 0U)
    {
        mError = ParseError::bad_version;
        return false;
    }
    const auto kind = std::to_integer<std::uint8_t>(head[6]);
    if (kind < 1U || kind > 4U)
    {
        mError = ParseError::bad_kind;
        return false;
    }
    if (std::to_integer<std::uint8_t>(head[7]) != 0U || load_le<std::uint16_t>(head + 10) != 0U)
    {
        mError = ParseError::bad_flags_or_reserved;
        return false;
    }
    const auto length = load_le<std::uint32_t>(head + 12);
    if (length > max_payload_bytes)
    {
        mError = ParseError::oversized;
        return false;
    }
    mHeader.kind = static_cast<FrameKind>(kind);
    mHeader.code = load_le<std::uint16_t>(head + 8);
    mHeader.payload_bytes = length;
    mHeader.session = load_le<std::uint64_t>(head + 16);
    mHeader.request = load_le<std::uint64_t>(head + 24);
    mHeader.boot = load_le<std::uint64_t>(head + 32);
    mNeed = header_bytes + length;
    return true;
}

ParseStatus FrameParser::feed(std::span<const std::byte>& input, Frame& frame) noexcept
{
    if (mFailed)
    {
        return ParseStatus::error;
    }
    if (mFrameReady)
    {
        // The previous frame has been handed on: the next byte starts a new header.
        mFrameReady = false;
        mHave = 0U;
        mNeed = header_bytes;
    }
    while (!input.empty())
    {
        const std::size_t room = mNeed - mHave;
        const std::size_t take = std::min(room, input.size());
        std::memcpy(mBuffer.data() + mHave, input.data(), take);
        mHave += take;
        input = input.subspan(take);
        if (mHave == header_bytes && mNeed == header_bytes)
        {
            // The header is complete: check it before any payload byte is taken.
            if (!check_header())
            {
                mFailed = true;
                return ParseStatus::error;
            }
        }
        if (mHave == mNeed && mNeed >= header_bytes && mHave >= header_bytes)
        {
            frame.header = mHeader;
            frame.payload = std::span<const std::byte>{mBuffer.data() + header_bytes, mHeader.payload_bytes};
            mFrameReady = true;
            return ParseStatus::frame;
        }
    }
    return ParseStatus::need_more;
}

void FrameParser::reset() noexcept
{
    mHave = 0U;
    mNeed = header_bytes;
    mFrameReady = false;
    mFailed = false;
    mError = ParseError::none;
}

// --- Request payloads ---------------------------------------------------------------------

std::optional<std::size_t> encode_hello(const HelloRequest& request, std::span<std::byte> out) noexcept
{
    if (request.client_id.empty() || request.client_id.size() > st::max_device_id_bytes || request.client_name.size() > st::max_id_bytes)
    {
        return std::nullopt;
    }
    Writer writer{out};
    writer.u64(request.transport_epoch);
    writer.u8(request.min_major);
    writer.u8(request.min_minor);
    writer.u8(request.max_major);
    writer.u8(request.max_minor);
    writer.bytes(request.client_id);
    writer.text(request.client_name);
    return writer.ok() ? std::optional<std::size_t>{writer.size()} : std::nullopt;
}

std::optional<std::size_t> encode_get_snapshot(std::uint64_t after_revision, std::span<std::byte> out) noexcept
{
    Writer writer{out};
    writer.u64(after_revision);
    return writer.ok() ? std::optional<std::size_t>{writer.size()} : std::nullopt;
}

std::optional<std::size_t> encode_get_request_result(std::uint64_t boot, std::uint64_t session, std::uint64_t request, std::span<std::byte> out) noexcept
{
    Writer writer{out};
    writer.u64(boot);
    writer.u64(session);
    writer.u64(request);
    return writer.ok() ? std::optional<std::size_t>{writer.size()} : std::nullopt;
}

std::optional<std::size_t> encode_set_utc(const SetUtcRequest& request, std::span<std::byte> out) noexcept
{
    Writer writer{out};
    writer.u64(request.expected_utc_revision);
    writer.u64(request.reference_time_request);
    writer.i64(request.anchor_unix_ms);
    writer.boolean(request.uncertainty_ms.has_value());
    if (request.uncertainty_ms)
    {
        writer.u32(*request.uncertainty_ms);
    }
    writer.u32(request.valid_for_ms);
    return writer.ok() ? std::optional<std::size_t>{writer.size()} : std::nullopt;
}

std::optional<std::size_t> encode_read_events(std::uint64_t boot, std::uint64_t next_sequence, std::uint8_t max_count, std::span<std::byte> out) noexcept
{
    if (max_count == 0U || max_count > st::max_events_per_read)
    {
        return std::nullopt;
    }
    Writer writer{out};
    writer.u64(boot);
    writer.u64(next_sequence);
    writer.u8(max_count);
    return writer.ok() ? std::optional<std::size_t>{writer.size()} : std::nullopt;
}

void encode_scope(Writer& writer, const st::Scope& scope) noexcept
{
    writer.u64(scope.station_epoch);
    writer.u64(scope.command_scope);
    writer.u64(scope.config_revision);
    writer.u64(scope.channel_generation);
    writer.u64(scope.link_epoch);
}

st::Scope scope_for(st::Operation operation, bool enabled, const st::Scope& scope) noexcept
{
    st::Scope used{};
    switch (operation)
    {
    case st::Operation::validate_settings:
    case st::Operation::apply_settings:
    case st::Operation::save_settings:
    case st::Operation::resume_after_controller_loss:
        used.station_epoch = scope.station_epoch;
        used.config_revision = scope.config_revision;
        break;
    case st::Operation::set_receive_enabled:
        used.station_epoch = scope.station_epoch;
        used.command_scope = enabled ? scope.command_scope : 0U;
        break;
    case st::Operation::scan:
        used.station_epoch = scope.station_epoch;
        used.command_scope = scope.command_scope;
        break;
    case st::Operation::set_transmit_enabled:
        if (enabled)
        {
            used.station_epoch = scope.station_epoch;
            used.config_revision = scope.config_revision;
        }
        break;
    case st::Operation::sound:
    case st::Operation::call:
    case st::Operation::call_with_message:
        used.station_epoch = scope.station_epoch;
        used.command_scope = scope.command_scope;
        used.channel_generation = scope.channel_generation;
        break;
    case st::Operation::send_linked_message:
    case st::Operation::unlink:
        used.station_epoch = scope.station_epoch;
        used.command_scope = scope.command_scope;
        used.link_epoch = scope.link_epoch;
        break;
    case st::Operation::apply_radio:
        used.station_epoch = scope.station_epoch;
        break;
    default: // StopAle and the session operations carry an all-zero scope.
        break;
    }
    return used;
}

void encode_settings(Writer& writer, const st::Settings& settings) noexcept
{
    writer.u16(settings.schema);
    writer.text(settings.profile_id.view());
    writer.text(settings.profile_name.view());
    writer.text(settings.own.view());
    writer.u8(static_cast<std::uint8_t>(settings.channels.size()));
    for (const auto& channel : settings.channels.values())
    {
        writer.text(channel.id.view());
        writer.text(channel.name.view());
        writer.u64(channel.frequency_hz);
        writer.boolean(channel.tx_allowed);
    }
    writer.u8(static_cast<std::uint8_t>(settings.groups.size()));
    for (const auto& group : settings.groups.values())
    {
        writer.text(group.id.view());
        writer.text(group.name.view());
        writer.u8(static_cast<std::uint8_t>(group.channel_indices.size()));
        for (const auto index : group.channel_indices.values())
        {
            writer.u8(index);
        }
        writer.u32(group.dwell_ms);
        writer.boolean(group.tx_allowed);
        writer.boolean(group.sounding_allowed);
    }
    writer.boolean(settings.selected_group.has_value());
    if (settings.selected_group)
    {
        writer.u8(*settings.selected_group);
    }
    writer.boolean(settings.parked_tx_hz.has_value());
    if (settings.parked_tx_hz)
    {
        writer.u64(*settings.parked_tx_hz);
    }
    writer.u32(settings.sounding_seconds);
    writer.u32(settings.call_scan_seconds);
    writer.boolean(settings.tx_preference);
    writer.boolean(settings.auto_answer);
    writer.u8(static_cast<std::uint8_t>(settings.loss_policy));
    // Schema 2 appends the link inactivity timeout. A schema 1 record ends
    // here, which is the whole record a 1.0 or 1.1 station reads.
    if (settings.schema >= st::settings_schema)
    {
        writer.u32(settings.link_timeout_seconds);
    }
}

void encode_radio_setup(Writer& writer, const st::RadioSetup& setup) noexcept
{
    writer.u16(setup.model);
    writer.u32(setup.baud);
    writer.u8(setup.stop_bits);
    writer.u8(setup.ptt);
    writer.boolean(setup.civ_address.has_value());
    if (setup.civ_address)
    {
        writer.u8(*setup.civ_address);
    }
    writer.boolean(setup.use_tuner);
    writer.u8(setup.audio_path);
}

std::optional<std::size_t> encode_station_request(const st::StationRequest& request, std::span<std::byte> out) noexcept
{
    Writer writer{out};
    encode_scope(writer, scope_for(request.operation, request.enabled, request.scope));
    switch (request.operation)
    {
    case st::Operation::validate_settings:
        if (!request.candidate)
        {
            return std::nullopt;
        }
        encode_settings(writer, *request.candidate);
        break;
    case st::Operation::apply_settings:
        if (!request.candidate)
        {
            return std::nullopt;
        }
        writer.u8(static_cast<std::uint8_t>(request.apply_mode));
        encode_settings(writer, *request.candidate);
        break;
    case st::Operation::set_receive_enabled:
    case st::Operation::set_transmit_enabled:
        writer.boolean(request.enabled);
        break;
    case st::Operation::scan:
        writer.u8(static_cast<std::uint8_t>(request.scan_action));
        break;
    case st::Operation::sound:
        writer.u8(static_cast<std::uint8_t>(request.sound_kind));
        break;
    case st::Operation::call:
        writer.text(request.peer.view());
        writer.boolean(request.directed_lqa);
        break;
    case st::Operation::call_with_message:
    case st::Operation::send_linked_message:
        writer.text(request.peer.view());
        writer.text(request.text.view());
        break;
    case st::Operation::save_settings:
    case st::Operation::unlink:
    case st::Operation::stop_ale:
    case st::Operation::resume_after_controller_loss:
        break;
    case st::Operation::read_settings:
    {
        // ReadSettings has no scope: it is a session read.
        Writer plain{out};
        plain.u8(static_cast<std::uint8_t>(request.settings_selector));
        return plain.ok() ? std::optional<std::size_t>{plain.size()} : std::nullopt;
    }
    case st::Operation::read_radio:
        // ReadRadio has no scope and no payload: it is a session read.
        return std::optional<std::size_t>{0U};
    case st::Operation::apply_radio:
        if (!request.radio)
        {
            return std::nullopt;
        }
        encode_radio_setup(writer, *request.radio);
        break;
    default:
        return std::nullopt;
    }
    return writer.ok() ? std::optional<std::size_t>{writer.size()} : std::nullopt;
}

// --- Decoders ----------------------------------------------------------------------------------

namespace
{

template <typename Enum> bool read_enum(Reader& reader, Enum& value, std::uint32_t last) noexcept
{
    const std::uint32_t raw = sizeof(std::underlying_type_t<Enum>) == 1U ? reader.u8() : reader.u16();
    if (raw > last)
    {
        reader.fail();
        return false;
    }
    value = static_cast<Enum>(raw);
    return true;
}

template <std::size_t Capacity> bool read_text(Reader& reader, st::BoundedText<Capacity>& target) noexcept
{
    const auto view = reader.text(Capacity);
    if (!reader.ok() || !target.assign(view))
    {
        reader.fail();
        return false;
    }
    return true;
}

bool read_scope(Reader& reader, st::Scope& scope) noexcept
{
    scope.station_epoch = reader.u64();
    scope.command_scope = reader.u64();
    scope.config_revision = reader.u64();
    scope.channel_generation = reader.u64();
    scope.link_epoch = reader.u64();
    return reader.ok();
}

bool read_peer_lqa(Reader& reader, st::PeerLqa& lqa) noexcept
{
    lqa.report_requested = reader.boolean();
    const auto optional_value = [&reader](std::optional<std::uint8_t>& value, std::uint8_t last)
    {
        if (reader.present())
        {
            const auto raw = reader.u8();
            // 31 (and 7 for multipath) is the unmeasured marker: the metric is absent.
            if (raw <= last)
            {
                value = raw;
            }
        }
    };
    optional_value(lqa.ber_code, 30U);
    optional_value(lqa.sinad_db, 30U);
    optional_value(lqa.multipath_ms, 6U);
    return reader.ok();
}

bool read_clock(Reader& reader, st::ClockStatus& clock) noexcept
{
    clock.utc_revision = reader.u64();
    if (reader.present())
    {
        st::UtcMapping mapping{};
        mapping.revision = reader.u64();
        mapping.anchor_monotonic_us = reader.u64();
        mapping.anchor_unix_ms = reader.i64();
        if (reader.present())
        {
            mapping.uncertainty_ms = reader.u32();
        }
        if (reader.present())
        {
            mapping.rate_uncertainty_ppm = reader.u32();
        }
        mapping.valid_until_monotonic_us = reader.u64();
        static_cast<void>(read_enum(reader, mapping.source, 3U));
        clock.mapping = mapping;
    }
    return reader.ok();
}

bool read_sample(Reader& reader, std::optional<st::SamplePosition>& sample) noexcept
{
    if (reader.present())
    {
        st::SamplePosition position{};
        position.segment = reader.u64();
        position.sample_index = reader.u64();
        sample = position;
    }
    return reader.ok();
}

bool read_local_quality(Reader& reader, st::LocalQuality& quality) noexcept
{
    quality.mean_vote_disagreements = reader.u8();
    quality.accepted_words = reader.u32();
    if (quality.mean_vote_disagreements > 48U || quality.accepted_words == 0U)
    {
        reader.fail();
    }
    return reader.ok();
}

bool read_snr(Reader& reader, st::EstimatedSnr& snr) noexcept
{
    snr.db = reader.f64();
    snr.signal_symbols = reader.u32();
    snr.baseline_symbols = reader.u32();
    if (snr.signal_symbols == 0U || snr.baseline_symbols == 0U)
    {
        reader.fail();
    }
    return reader.ok();
}

bool read_reception(Reader& reader, st::Reception& reception) noexcept
{
    static_cast<void>(read_enum(reader, reception.observation_kind, 3U));
    static_cast<void>(read_text(reader, reception.own));
    static_cast<void>(read_text(reader, reception.origin));
    static_cast<void>(read_text(reader, reception.destination));
    static_cast<void>(read_text(reader, reception.channel_id));
    if (reader.present())
    {
        reception.declared_hz = reader.u64();
    }
    if (reader.present())
    {
        reception.confirmed_hz = reader.u64();
    }
    static_cast<void>(read_enum(reader, reception.conclusion, 3U));
    reception.flags = reader.u16();
    if ((reception.flags & ~std::uint16_t{0x7FU}) != 0U)
    {
        reader.fail();
    }
    static_cast<void>(read_sample(reader, reception.first_sample));
    const std::size_t words = reader.u8();
    if (words > st::max_raw_words)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < words && reader.ok(); ++index)
    {
        const auto word = reader.u32();
        static_cast<void>(reception.raw_words.push_back(word));
    }
    reception.raw_words_omitted = reader.u32();
    const std::size_t commands = reader.u8();
    if (commands > st::max_received_commands)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < commands && reader.ok(); ++index)
    {
        st::ReceivedCommand command{};
        static_cast<void>(read_enum(reader, command.kind, 2U));
        command.raw_word = reader.u32();
        if ((command.raw_word & 0xFF000000U) != 0U)
        {
            reader.fail();
        }
        command.valid = reader.boolean();
        static_cast<void>(read_text(reader, command.text));
        if (reader.present())
        {
            st::PeerLqa lqa{};
            static_cast<void>(read_peer_lqa(reader, lqa));
            command.peer_lqa = lqa;
        }
        static_cast<void>(reception.commands.push_back(command));
    }
    if (reader.present())
    {
        st::LocalQuality quality{};
        static_cast<void>(read_local_quality(reader, quality));
        reception.local_quality = quality;
    }
    if (reader.present())
    {
        st::EstimatedSnr snr{};
        static_cast<void>(read_snr(reader, snr));
        reception.estimated_snr = snr;
    }
    return reader.ok();
}

bool read_event_meta(Reader& reader, st::EventMeta& meta) noexcept
{
    const auto kind = reader.u16();
    if (kind < 1U || kind > 8U)
    {
        reader.fail();
    }
    meta.kind = static_cast<st::EventKind>(kind);
    meta.boot = reader.u64();
    meta.sequence = reader.u64();
    meta.station_epoch = reader.u64();
    meta.input_epoch = reader.u64();
    meta.channel_generation = reader.u64();
    static_cast<void>(read_sample(reader, meta.sample));
    meta.monotonic_us = reader.u64();
    static_cast<void>(read_enum(reader, meta.time_basis, 2U));
    if (reader.present())
    {
        meta.time_uncertainty_us = reader.u32();
    }
    if (reader.present())
    {
        st::UtcTime utc{};
        utc.unix_milliseconds = reader.i64();
        static_cast<void>(read_enum(reader, utc.source, 3U));
        utc.mapping_revision = reader.u64();
        if (reader.present())
        {
            utc.uncertainty_ms = reader.u32();
        }
        // A present UTC names a real source and a nonzero mapping revision.
        if (utc.source == st::UtcSource::unset || utc.mapping_revision == 0U)
        {
            reader.fail();
        }
        meta.utc = utc;
    }
    static_cast<void>(read_enum(reader, meta.source, 2U));
    return reader.ok();
}

} // namespace

bool decode_outcome(Reader& reader, st::Outcome& outcome) noexcept
{
    static_cast<void>(read_enum(reader, outcome.phase, 6U));
    if (static_cast<std::uint8_t>(outcome.phase) == 0U)
    {
        reader.fail();
    }
    static_cast<void>(read_enum(reader, outcome.status, 15U));
    static_cast<void>(read_scope(reader, outcome.scope));
    outcome.saved_revision = reader.u64();
    static_cast<void>(read_text(reader, outcome.diagnostic));
    const std::size_t errors = reader.u8();
    if (errors > st::max_field_errors)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < errors && reader.ok(); ++index)
    {
        st::FieldError error{};
        error.field = reader.u16();
        if (reader.present())
        {
            st::Id element{};
            static_cast<void>(read_text(reader, element));
            error.element = element;
        }
        if (reader.present())
        {
            error.member = reader.u8();
        }
        static_cast<void>(read_enum(reader, error.status, 15U));
        static_cast<void>(outcome.errors.push_back(error));
    }
    return reader.ok();
}

bool decode_transport_ready(std::span<const std::byte> payload, std::uint64_t& epoch) noexcept
{
    Reader reader{payload};
    const auto value = reader.u64();
    if (!reader.done() || value == 0U)
    {
        return false;
    }
    epoch = value;
    return true;
}

bool decode_hello_info(Reader& reader, HelloInfo& info) noexcept
{
    info.major = reader.u8();
    info.minor = reader.u8();
    info.transport_epoch = reader.u64();
    const auto device = reader.bytes(st::max_device_id_bytes);
    if (reader.ok())
    {
        std::array<std::uint8_t, st::max_device_id_bytes> raw{};
        for (std::size_t index = 0U; index < device.size(); ++index)
        {
            raw[index] = std::to_integer<std::uint8_t>(device[index]);
        }
        if (device.empty() || !info.device_id.assign(std::span<const std::uint8_t>{raw.data(), device.size()}))
        {
            reader.fail();
        }
    }
    static_cast<void>(read_text(reader, info.firmware));
    static_cast<void>(read_text(reader, info.core_revision));
    static_cast<void>(read_text(reader, info.station_revision));
    info.limits.max_channels = reader.u8();
    info.limits.max_groups = reader.u8();
    info.limits.max_members = reader.u8();
    info.limits.max_address = reader.u8();
    info.limits.max_amd = reader.u8();
    const std::size_t capabilities = reader.u8();
    if (capabilities > st::max_capabilities)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < capabilities && reader.ok(); ++index)
    {
        st::Capability capability{};
        capability.operation = static_cast<st::Operation>(reader.u16());
        capability.variants = reader.u16();
        static_cast<void>(info.capabilities.push_back(capability));
    }
    info.station_features = reader.u16();
    info.event_kinds = reader.u16();
    info.heartbeat_ms = reader.u32();
    info.loss_ms = reader.u32();
    info.payload_max = reader.u32();
    info.event_record_max = reader.u16();
    info.event_batch_max = reader.u8();
    info.mutation_cache_count = reader.u16();
    info.mutation_cache_ms = reader.u32();
    info.event_ring_count = reader.u16();
    return reader.ok();
}

bool decode_clock_status(Reader& reader, st::ClockStatus& clock) noexcept
{
    return read_clock(reader, clock);
}

bool decode_time_sample(Reader& reader, TimeSample& sample) noexcept
{
    sample.sample_monotonic_us = reader.u64();
    return read_clock(reader, sample.clock);
}

bool decode_settings(Reader& reader, st::Settings& settings) noexcept
{
    settings.schema = reader.u16();
    static_cast<void>(read_text(reader, settings.profile_id));
    static_cast<void>(read_text(reader, settings.profile_name));
    static_cast<void>(read_text(reader, settings.own));
    const std::size_t channels = reader.u8();
    if (channels > st::max_channels)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < channels && reader.ok(); ++index)
    {
        st::Channel channel{};
        static_cast<void>(read_text(reader, channel.id));
        static_cast<void>(read_text(reader, channel.name));
        channel.frequency_hz = reader.u64();
        channel.tx_allowed = reader.boolean();
        static_cast<void>(settings.channels.push_back(channel));
    }
    const std::size_t groups = reader.u8();
    if (groups > st::max_groups)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < groups && reader.ok(); ++index)
    {
        st::Group group{};
        static_cast<void>(read_text(reader, group.id));
        static_cast<void>(read_text(reader, group.name));
        const std::size_t members = reader.u8();
        if (members > st::max_group_members)
        {
            reader.fail();
        }
        for (std::size_t member = 0U; member < members && reader.ok(); ++member)
        {
            static_cast<void>(group.channel_indices.push_back(reader.u8()));
        }
        group.dwell_ms = reader.u32();
        group.tx_allowed = reader.boolean();
        group.sounding_allowed = reader.boolean();
        static_cast<void>(settings.groups.push_back(group));
    }
    if (reader.present())
    {
        settings.selected_group = reader.u8();
    }
    if (reader.present())
    {
        settings.parked_tx_hz = reader.u64();
    }
    settings.sounding_seconds = reader.u32();
    settings.call_scan_seconds = reader.u32();
    settings.tx_preference = reader.boolean();
    settings.auto_answer = reader.boolean();
    static_cast<void>(read_enum(reader, settings.loss_policy, 3U));
    // A schema 1 record has no timeout field and keeps the default the
    // structure starts with.
    if (settings.schema >= st::settings_schema)
    {
        settings.link_timeout_seconds = reader.u32();
    }
    return reader.ok();
}

bool decode_settings_record(Reader& reader, st::SettingsRecord& record) noexcept
{
    record.revision = reader.u64();
    return decode_settings(reader, record.settings);
}

bool decode_radio_setup(Reader& reader, st::RadioSetup& setup) noexcept
{
    setup = {};
    setup.model = reader.u16();
    setup.baud = reader.u32();
    setup.stop_bits = reader.u8();
    setup.ptt = reader.u8();
    if (reader.present())
    {
        const auto address = reader.u8();
        if (address == 0U)
        {
            reader.fail(); // "No address" is written as absent, never as a present zero.
        }
        setup.civ_address = address;
    }
    setup.use_tuner = reader.boolean();
    setup.audio_path = reader.u8();
    return reader.ok();
}

namespace
{

bool read_radio_model(Reader& reader, st::RadioModel& model) noexcept
{
    model.model = reader.u16();
    static_cast<void>(read_text(reader, model.name));
    model.protocol = reader.u8();
    const std::size_t bauds = reader.u8();
    if (bauds > st::max_radio_bauds)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < bauds && reader.ok(); ++index)
    {
        static_cast<void>(model.bauds.push_back(reader.u32()));
    }
    model.default_baud = reader.u32();
    model.stop_bits = reader.u8();
    model.default_stop_bits = reader.u8();
    model.ptt_methods = reader.u8();
    if (reader.present())
    {
        const auto address = reader.u8();
        if (address == 0U)
        {
            reader.fail();
        }
        model.civ_address = address;
    }
    model.tuner = reader.boolean();
    model.audio_paths = reader.u8();
    model.usb_auto = reader.boolean();
    return reader.ok();
}

} // namespace

bool decode_radio_info(Reader& reader, st::RadioInfo& info) noexcept
{
    info = {};
    const std::size_t models = reader.u8();
    if (models > st::max_radio_models)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < models && reader.ok(); ++index)
    {
        st::RadioModel model{};
        if (!read_radio_model(reader, model))
        {
            break;
        }
        // Zero means automatic and is never an entry, and a number names one radio.
        if (model.model == st::radio_model_automatic || st::find_radio_model(info.catalog.values(), model.model) != nullptr)
        {
            reader.fail();
            break;
        }
        static_cast<void>(info.catalog.push_back(model));
    }
    if (reader.present())
    {
        st::RadioRecord record{};
        record.revision = reader.u64();
        static_cast<void>(decode_radio_setup(reader, record.setup));
        if (record.revision == 0U)
        {
            reader.fail(); // A saved record's revision starts at 1.
        }
        info.saved = record;
    }
    static_cast<void>(read_enum(reader, info.binding.state, 3U));
    info.binding.model = reader.u16();
    info.binding.usb_vid = reader.u16();
    info.binding.usb_pid = reader.u16();
    info.binding.port = reader.u8();
    static_cast<void>(read_enum(reader, info.binding.radio_state, 7U));
    static_cast<void>(read_text(reader, info.binding.reason));
    info.apply_available = reader.boolean();
    static_cast<void>(read_enum(reader, info.apply_inhibit, 13U));
    if (reader.ok() && info.apply_available != (info.apply_inhibit == st::Inhibit::none))
    {
        reader.fail();
    }
    return reader.ok();
}

bool decode_snapshot_body(Reader& reader, bool& present, WireSnapshot& wire) noexcept
{
    present = reader.present();
    if (!present)
    {
        return reader.ok();
    }
    auto& snapshot = wire.snapshot;
    wire.revision = reader.u64();
    static_cast<void>(read_scope(reader, snapshot.scope));
    snapshot.saved_revision = reader.u64();
    static_cast<void>(read_enum(reader, snapshot.receive, 4U));
    static_cast<void>(read_enum(reader, snapshot.scan, 6U));
    static_cast<void>(read_enum(reader, snapshot.link, 7U));
    static_cast<void>(read_enum(reader, snapshot.message, 5U));
    if (reader.present())
    {
        snapshot.channel_index = reader.u8();
    }
    if (reader.present())
    {
        snapshot.group_index = reader.u8();
    }
    static_cast<void>(read_text(reader, snapshot.peer));
    if (reader.present())
    {
        snapshot.current_exchange = reader.u64();
    }
    if (reader.present())
    {
        snapshot.requested_hz = reader.u64();
    }
    if (reader.present())
    {
        snapshot.confirmed_hz = reader.u64();
    }
    snapshot.tx_preference = reader.boolean();
    snapshot.tx_effective = reader.boolean();
    static_cast<void>(read_enum(reader, snapshot.inhibit, 13U));
    static_cast<void>(read_enum(reader, snapshot.rx_readiness, 3U));
    static_cast<void>(read_enum(reader, snapshot.tx_readiness, 3U));
    static_cast<void>(read_enum(reader, snapshot.cleanup, 2U));
    static_cast<void>(read_enum(reader, snapshot.hold, 5U));
    static_cast<void>(read_enum(reader, snapshot.persistence, 3U));
    static_cast<void>(read_enum(reader, snapshot.active_loss_policy, 3U));
    static_cast<void>(read_enum(reader, snapshot.saved_loss_policy, 3U));
    if (reader.present())
    {
        st::PeerLqa lqa{};
        static_cast<void>(read_peer_lqa(reader, lqa));
        snapshot.peer_lqa = lqa;
    }
    const std::size_t pending = reader.u8();
    if (pending > st::max_pending)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < pending && reader.ok(); ++index)
    {
        st::Pending entry{};
        entry.session = reader.u64();
        entry.request = reader.u64();
        entry.operation = static_cast<st::Operation>(reader.u16());
        static_cast<void>(read_enum(reader, entry.phase, 6U));
        static_cast<void>(snapshot.pending.push_back(entry));
    }
    snapshot.event_next = reader.u64();
    snapshot.event_first_retained = reader.u64();
    snapshot.event_dropped = reader.u64();
    snapshot.source_frames = reader.u64();
    snapshot.source_gap_events = reader.u64();
    snapshot.observation_drops = reader.u64();
    const std::size_t actions = reader.u8();
    if (actions > st::max_actions)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < actions && reader.ok(); ++index)
    {
        st::ActionState action{};
        action.operation = static_cast<st::Operation>(reader.u16());
        action.variant = reader.u8();
        action.available = reader.boolean();
        static_cast<void>(read_enum(reader, action.reason, 13U));
        static_cast<void>(snapshot.actions.push_back(action));
    }
    static_cast<void>(read_text(reader, snapshot.diagnostic));
    static_cast<void>(read_clock(reader, snapshot.clock));
    return reader.ok();
}

bool decode_event_batch(Reader& reader, EventBatchView& batch) noexcept
{
    batch.first_retained = reader.u64();
    batch.next_cursor = reader.u64();
    batch.lost_before = reader.u64();
    batch.has_more = reader.boolean();
    const std::size_t count = reader.u8();
    if (count > st::max_events_per_read)
    {
        reader.fail();
    }
    for (std::size_t index = 0U; index < count && reader.ok(); ++index)
    {
        batch.records[index] = reader.bytes(max_event_record_bytes);
    }
    batch.count = reader.ok() ? count : 0U;
    return reader.ok();
}

bool decode_event_record(std::span<const std::byte> blob, st::StationEvent& event) noexcept
{
    Reader reader{blob};
    auto& meta = event.meta;
    if (!read_event_meta(reader, meta))
    {
        return false;
    }
    switch (meta.kind)
    {
    case st::EventKind::reception:
    {
        st::Reception reception{};
        static_cast<void>(read_reception(reader, reception));
        event.body = reception;
        break;
    }
    case st::EventKind::amd_received:
    {
        st::AmdReceived amd{};
        amd.reception_sequence = reader.u64();
        amd.command_index = reader.u8();
        static_cast<void>(read_text(reader, amd.origin));
        static_cast<void>(read_text(reader, amd.destination));
        static_cast<void>(read_text(reader, amd.text));
        amd.complete = reader.boolean();
        event.body = amd;
        break;
    }
    case st::EventKind::link_transition:
    {
        st::LinkTransition link{};
        link.exchange_id = reader.u64();
        link.link_epoch = reader.u64();
        static_cast<void>(read_enum(reader, link.origin, 1U));
        static_cast<void>(read_enum(reader, link.old_phase, 7U));
        static_cast<void>(read_enum(reader, link.new_phase, 7U));
        static_cast<void>(read_text(reader, link.peer));
        static_cast<void>(read_text(reader, link.own));
        if (reader.present())
        {
            link.confirmed_hz = reader.u64();
        }
        link.lqa_requested = reader.boolean();
        if (reader.present())
        {
            const auto code = reader.u8();
            if (code <= 30U)
            {
                link.local_ber_code = code; // 31 is "not measured": absent.
            }
        }
        static_cast<void>(read_enum(reader, link.cause, 8U));
        link.terminal = reader.boolean();
        static_cast<void>(read_enum(reader, link.status, 15U));
        static_cast<void>(read_text(reader, link.diagnostic));
        event.body = link;
        break;
    }
    case st::EventKind::local_quality:
    {
        st::LocalQualityEvent quality{};
        quality.reception_sequence = reader.u64();
        static_cast<void>(read_text(reader, quality.peer));
        quality.confirmed_hz = reader.u64();
        if (reader.present())
        {
            st::LocalQuality value{};
            static_cast<void>(read_local_quality(reader, value));
            quality.quality = value;
        }
        if (reader.present())
        {
            st::EstimatedSnr snr{};
            static_cast<void>(read_snr(reader, snr));
            quality.snr = snr;
        }
        event.body = quality;
        break;
    }
    case st::EventKind::peer_lqa:
    {
        st::PeerLqaEvent lqa{};
        lqa.reception_sequence = reader.u64();
        lqa.exchange_id = reader.u64();
        lqa.link_epoch = reader.u64();
        static_cast<void>(read_text(reader, lqa.peer));
        static_cast<void>(read_peer_lqa(reader, lqa.report));
        event.body = lqa;
        break;
    }
    case st::EventKind::config_change:
    {
        st::ConfigChange change{};
        change.active_revision = reader.u64();
        change.saved_revision = reader.u64();
        static_cast<void>(read_enum(reader, change.active_policy, 3U));
        static_cast<void>(read_enum(reader, change.saved_policy, 3U));
        static_cast<void>(read_enum(reader, change.persistence, 3U));
        event.body = change;
        break;
    }
    case st::EventKind::health:
    {
        st::Health health{};
        static_cast<void>(read_enum(reader, health.severity, 2U));
        static_cast<void>(read_enum(reader, health.status, 15U));
        static_cast<void>(read_enum(reader, health.inhibit, 13U));
        static_cast<void>(read_text(reader, health.diagnostic));
        event.body = health;
        break;
    }
    case st::EventKind::gap:
    {
        st::Gap gap{};
        gap.first_missing = reader.u64();
        gap.last_missing = reader.u64();
        static_cast<void>(read_enum(reader, gap.reason, 1U));
        event.body = gap;
        break;
    }
    }
    return reader.done();
}

bool split_result(std::span<const std::byte> payload, ResultPayload& result) noexcept
{
    Reader reader{payload};
    if (!decode_outcome(reader, result.outcome))
    {
        return false;
    }
    result.body = reader.rest();
    // Only a completed result carries a body, and a body-less outcome ends here.
    return result.outcome.phase == st::Phase::completed || result.body.empty();
}

} // namespace modem_app::remote
