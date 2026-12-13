/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// A stand-in for the embedded ALE modem, for the PC provider's tests. It is the
// serial transport the client sees: it answers the reset handshake with
// TransportReady, Hello, heartbeats, snapshots, settings reads, events and the
// station commands the tests exercise, using the ALE1 codec on its own side.
// The radio operations of ALE1 1.1 are answered as the firmware answers them
// (modem-firmware-full services/ale_station/endpoint_radio.cpp at 7b8cd9f).
// It is a test object only: no firmware, no radio, and no claim about the real
// modem beyond the wire reference.

#include "modules/station/ale_remote/remote_client.hpp"
#include "shared/remote_modem/ale1_wire.hpp"
#include "tests/shared/remote_modem/radio_wire_fixture.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace modem_test
{

namespace remote = modem_app::remote;
namespace st = modem_app::station;

class ManualClock final : public remote::ClientClock
{
public:
    [[nodiscard]] std::uint64_t monotonic_us() const noexcept override { return mMonotonic; }
    [[nodiscard]] std::int64_t utc_unix_ms() const noexcept override { return mUtc + mUtcStep; }
    void advance_ms(std::uint64_t milliseconds) noexcept
    {
        mMonotonic += milliseconds * 1000U;
        mUtc += static_cast<std::int64_t>(milliseconds);
    }
    void step_utc(std::int64_t milliseconds) noexcept { mUtcStep += milliseconds; }

private:
    std::uint64_t mMonotonic{1'000'000U};
    std::int64_t mUtc{1'800'000'000'000};
    std::int64_t mUtcStep{};
};

// The modem's state, which the tests read and change.
struct ModemState
{
    std::uint64_t boot{0x1234'5678'9ABC'DEF0U};
    std::array<std::byte, 4> device{std::byte{0xDE}, std::byte{0xAD}, std::byte{0xBE}, std::byte{0xEF}};
    std::uint64_t epoch{7U};
    std::uint64_t session{4U};
    std::uint64_t wire_revision{20U};
    st::Scope scope{1U, 1U, 2U, 0U, 0U};
    std::uint64_t saved_revision{2U};
    st::ReceivePhase receive{st::ReceivePhase::stopped};
    st::ScanPhase scan{st::ScanPhase::stopped};
    st::LossPolicy policy{st::LossPolicy::stop_ale};
    std::uint64_t utc_revision{};
    std::uint64_t event_next{1U};
    std::uint64_t event_first{1U};
    std::vector<std::vector<std::byte>> event_records{}; // Retained records, by sequence from event_first.
    std::vector<st::Capability> capabilities{{st::Operation::hello, 1U},
                                             {st::Operation::heartbeat, 1U},
                                             {st::Operation::get_snapshot, 1U},
                                             {st::Operation::get_request_result, 1U},
                                             {st::Operation::detach, 1U},
                                             {st::Operation::get_time, 1U},
                                             {st::Operation::set_utc, 1U},
                                             {st::Operation::read_settings, 3U},
                                             {st::Operation::validate_settings, 1U},
                                             {st::Operation::apply_settings, 3U},
                                             {st::Operation::save_settings, 1U},
                                             {st::Operation::set_receive_enabled, 3U},
                                             {st::Operation::scan, 15U},
                                             {st::Operation::set_transmit_enabled, 3U},
                                             {st::Operation::stop_ale, 1U},
                                             {st::Operation::resume_after_controller_loss, 1U},
                                             {st::Operation::read_events, 1U}};
    std::uint16_t event_kinds{0xE1U};
    // The highest ALE1 minor version this modem speaks. 0 and 1 are firmware from
    // before the link timeout (1 adds the radio operations); 2 has the setting.
    std::uint8_t highest_minor{0U};
    // What the last Hello asked for and what the session got.
    std::uint8_t asked_min_minor{};
    std::uint8_t asked_max_minor{};
    std::uint8_t session_minor{};
    // A Hello answer that contradicts itself, for the client's check of it.
    std::optional<std::uint8_t> answer_minor{};
    std::optional<std::uint16_t> answer_features{};
    // A ReadSettings answer in a schema the session does not carry, for the
    // client's check of it. The firmware never sends one.
    std::optional<std::uint16_t> read_schema{};
    // The settings record the modem holds, if any, and how it answers an ApplySettings.
    std::optional<st::SettingsRecord> settings{};
    st::Status apply_status{st::Status::ok};
    std::vector<st::FieldError> apply_errors{};
    std::string apply_diagnostic{};
    // What the PC sent: the last candidate and its mode, and how many Applies arrived.
    std::optional<st::Settings> last_applied{};
    std::uint8_t last_apply_mode{255U};
    unsigned apply_count{};
    // Whether the snapshot offers Call, as a modem with a confirmed, TX-permitted channel does.
    bool offer_call{};
    // What the PC asked to call, and how many Calls arrived.
    std::string last_call_peer{};
    unsigned call_count{};
    // The radio this modem drives. A modem with no radio service to choose for
    // lists neither radio operation, whatever its version.
    bool offer_radio{true};
    st::RadioInfo radio{board_radio_info()};
    // A ReadRadio body that is not a RadioInfo, for the client's check of it.
    std::optional<std::vector<std::byte>> radio_read_body{};
    bool radio_save_fails{};
    // Whether an ApplyRadio that completes is followed by a config_change event,
    // as the firmware publishes one.
    bool radio_publish_change{true};
    // As the firmware does it: the save leaves the binding from before in place, and the radio
    // service changes it later with nothing published. The test then sets the later binding.
    bool radio_keeps_binding_on_save{};
    // What the PC sent: the last setup and its station epoch, and how many arrived.
    std::optional<st::RadioSetup> last_radio_setup{};
    std::uint64_t last_radio_epoch{};
    unsigned radio_apply_count{};
    unsigned radio_read_count{};
};

class FakeModem final : public remote::SerialTransport
{
public:
    ModemState state{};
    // Behaviour switches.
    bool answer_ready{true};
    bool answer_heartbeats{true};
    bool answer_commands{true};
    std::optional<st::Operation> withhold_response{};
    bool accept_withheld_command{};
    bool echo_wrong_epoch{false};
    bool fail_reads{false};
    std::vector<st::StationEvent> events_after_hello{}; // Retained right after the next Hello is answered.
    std::size_t read_chunk{4096U};
    std::size_t write_chunk{remote::max_frame_bytes};
    std::size_t write_calls{};
    // What the client did.
    unsigned resets{};
    unsigned opens{};
    bool closed{};
    std::vector<std::uint16_t> request_ops{}; // Every request operation, in order.
    std::vector<remote::FrameHeader> request_headers{};
    std::vector<std::vector<std::byte>> request_payloads{};
    std::uint64_t last_set_utc_anchor_ms{};
    std::uint64_t last_set_utc_expected_revision{};
    std::uint64_t last_set_utc_reference{};
    std::uint64_t last_get_time_request{};

    [[nodiscard]] bool open(std::string_view) noexcept override
    {
        ++opens;
        closed = false;
        return true;
    }

    [[nodiscard]] bool reset() noexcept override
    {
        ++resets;
        mRx.clear();
        mParser.reset();
        mSessionOpen = false;
        if (answer_ready)
        {
            queue_ready();
        }
        return true;
    }

    [[nodiscard]] Transfer read(std::span<std::byte> out) noexcept override
    {
        if (fail_reads)
        {
            return {0U, false};
        }
        const std::size_t count = std::min({out.size(), mRx.size(), read_chunk});
        std::copy_n(mRx.begin(), count, out.begin());
        mRx.erase(mRx.begin(), mRx.begin() + static_cast<std::ptrdiff_t>(count));
        return {count, true};
    }

    [[nodiscard]] Transfer write(std::span<const std::byte> data) noexcept override
    {
        ++write_calls;
        const auto count = std::min(data.size(), write_chunk);
        std::span<const std::byte> input = data.first(count);
        while (!input.empty())
        {
            remote::Frame frame;
            const auto status = mParser.feed(input, frame);
            if (status == remote::ParseStatus::frame)
            {
                on_request(frame);
            }
            else if (status == remote::ParseStatus::error)
            {
                return {0U, false};
            }
        }
        return {count, true};
    }

    void close() noexcept override { closed = true; }
    [[nodiscard]] std::string_view error() const noexcept override { return "stand-in modem"; }

    // --- Test controls ---------------------------------------------------------------

    void push_event(const st::StationEvent& event, bool also_retain, bool push_now)
    {
        std::array<std::byte, remote::max_event_record_bytes> buffer{};
        remote::Writer writer{buffer};
        encode_event(writer, event);
        const std::vector<std::byte> record{writer.written().begin(), writer.written().end()};
        if (also_retain)
        {
            state.event_records.push_back(record);
            state.event_next = event.meta.sequence + 1U;
        }
        if (push_now)
        {
            send_frame({remote::FrameKind::event, static_cast<std::uint16_t>(event.meta.kind), 0U, state.session, event.meta.sequence, state.boot}, record);
        }
    }

    // An event as the firmware publishes it: kept in the ring and never pushed.
    // The Snapshot changes with it (its event_next), so the next GetSnapshot
    // brings a full copy and the client learns there is something to read.
    void retain_event(const st::StationEvent& event)
    {
        push_event(event, true, false);
        ++state.wire_revision;
    }

    // A reception as a board publishes it: KG7HF heard calling N0CALL on a channel, with its
    // quality and SNR.
    [[nodiscard]] static st::StationEvent reception_event(std::uint64_t boot, std::uint64_t sequence)
    {
        st::StationEvent event{};
        event.meta.kind = st::EventKind::reception;
        event.meta.boot = boot;
        event.meta.sequence = sequence;
        event.meta.station_epoch = 1U;
        event.meta.monotonic_us = 7000U * sequence;
        st::Reception reception{};
        reception.observation_kind = st::ObservationKind::sounding;
        static_cast<void>(reception.own.assign("N0CALL"));
        static_cast<void>(reception.origin.assign("KG7HF"));
        static_cast<void>(reception.destination.assign("N0CALL"));
        static_cast<void>(reception.channel_id.assign("C0"));
        reception.declared_hz = 14'109'000U;
        reception.confirmed_hz = 14'109'000U;
        reception.flags = 0x03U; // Origin and destination complete.
        static_cast<void>(reception.raw_words.push_back(0x00ABCDEFU));
        reception.local_quality = st::LocalQuality{3U, 12U};
        reception.estimated_snr = st::EstimatedSnr{9.5, 480U, 480U};
        event.body = reception;
        return event;
    }

    [[nodiscard]] static st::StationEvent health_event(std::uint64_t boot, std::uint64_t sequence, std::string_view text)
    {
        st::StationEvent event{};
        event.meta.kind = st::EventKind::health;
        event.meta.boot = boot;
        event.meta.sequence = sequence;
        event.meta.station_epoch = 1U;
        event.meta.monotonic_us = 5000U * sequence;
        st::Health health{};
        health.severity = st::HealthSeverity::info;
        static_cast<void>(health.diagnostic.assign(text));
        event.body = health;
        return event;
    }

    // The event the firmware publishes after a settings or radio write.
    [[nodiscard]] static st::StationEvent config_change_event(std::uint64_t boot, std::uint64_t sequence, std::uint64_t saved_revision)
    {
        st::StationEvent event{};
        event.meta.kind = st::EventKind::config_change;
        event.meta.boot = boot;
        event.meta.sequence = sequence;
        event.meta.station_epoch = 1U;
        event.meta.monotonic_us = 5000U * sequence;
        st::ConfigChange change{};
        change.active_revision = saved_revision;
        change.saved_revision = saved_revision;
        event.body = change;
        return event;
    }

    [[nodiscard]] bool session_open() const noexcept { return mSessionOpen; }

    // Inject a delayed or repeated result for a request already received by this modem.
    [[nodiscard]] bool reply_to_last(st::Operation operation, st::Phase phase)
    {
        const auto request = std::find_if(request_headers.rbegin(), request_headers.rend(), [operation](const remote::FrameHeader& header)
        {
            return header.code == std::to_underlying(operation);
        });
        if (request == request_headers.rend())
        {
            return false;
        }
        reply(*request, phase, st::Status::ok);
        return true;
    }

private:
    void queue_ready()
    {
        std::array<std::byte, 8> body{};
        remote::Writer writer{body};
        writer.u64(state.epoch);
        send_frame({remote::FrameKind::transport_ready, 0U, 0U, 0U, 0U, state.boot}, writer.written());
    }

    void send_frame(const remote::FrameHeader& header, std::span<const std::byte> payload)
    {
        std::array<std::byte, remote::max_frame_bytes> buffer{};
        const auto size = remote::encode_frame(header, payload, buffer);
        mRx.insert(mRx.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(*size));
    }

    static void encode_outcome(remote::Writer& writer, st::Phase phase, st::Status status, const st::Scope& scope, std::uint64_t saved, std::string_view diagnostic = {},
                               std::span<const st::FieldError> errors = {})
    {
        writer.u8(static_cast<std::uint8_t>(phase));
        writer.u16(static_cast<std::uint16_t>(status));
        remote::encode_scope(writer, scope);
        writer.u64(saved);
        writer.text(diagnostic);
        writer.u8(static_cast<std::uint8_t>(errors.size()));
        for (const auto& error : errors)
        {
            writer.u16(error.field);
            writer.boolean(error.element.has_value());
            if (error.element)
            {
                writer.text(error.element->view());
            }
            writer.boolean(error.member.has_value());
            if (error.member)
            {
                writer.u8(*error.member);
            }
            writer.u16(static_cast<std::uint16_t>(error.status));
        }
    }

    void reply(const remote::FrameHeader& request, st::Phase phase, st::Status status, std::span<const std::byte> body = {}, std::string_view diagnostic = {},
               std::span<const st::FieldError> errors = {})
    {
        std::array<std::byte, remote::max_payload_bytes> buffer{};
        remote::Writer writer{buffer};
        encode_outcome(writer, phase, status, state.scope, state.saved_revision, diagnostic, errors);
        writer.raw(body);
        const bool before_session = request.code == 1U;
        send_frame({remote::FrameKind::result, request.code, 0U, before_session && status != st::Status::ok ? 0U : state.session, request.request, state.boot}, writer.written());
    }

    void encode_hello_body(remote::Writer& writer, std::uint64_t epoch)
    {
        writer.u8(1U);
        writer.u8(state.answer_minor.value_or(state.session_minor));
        writer.u64(epoch);
        writer.bytes(state.device);
        writer.text("fake-firmware 1");
        writer.text("");
        writer.text("fake-station");
        writer.u8(32U);
        writer.u8(16U);
        writer.u8(32U);
        writer.u8(15U);
        writer.u8(90U);
        // A 1.1 or 1.2 session lists the two radio operations after ReadEvents.
        const bool radio = state.session_minor >= 1U && state.offer_radio;
        writer.u8(static_cast<std::uint8_t>(state.capabilities.size() + (radio ? 2U : 0U)));
        for (const auto& capability : state.capabilities)
        {
            writer.u16(static_cast<std::uint16_t>(capability.operation));
            writer.u16(capability.variants);
        }
        if (radio)
        {
            writer.u16(0x0040U);
            writer.u16(1U);
            writer.u16(0x0041U);
            writer.u16(1U);
        }
        // Station features: bit 4, the link timeout, in a 1.2 session only.
        const std::uint16_t features = state.session_minor >= 2U ? st::feature_link_timeout : std::uint16_t{0U};
        writer.u16(state.answer_features.value_or(features));
        writer.u16(state.event_kinds);
        writer.u32(1000U);
        writer.u32(3000U);
        writer.u32(16384U);
        writer.u16(4096U);
        writer.u8(3U);
        writer.u16(0U);
        writer.u32(0U);
        writer.u16(32U);
    }

    void encode_snapshot_body(remote::Writer& writer) const
    {
        writer.boolean(true);
        writer.u64(state.wire_revision);
        remote::encode_scope(writer, state.scope);
        writer.u64(state.saved_revision);
        writer.u8(static_cast<std::uint8_t>(state.receive));
        writer.u8(static_cast<std::uint8_t>(state.scan));
        writer.u8(0U); // link idle
        writer.u8(0U); // message idle
        writer.boolean(false);
        writer.boolean(false);
        writer.text("");
        writer.boolean(false);
        writer.boolean(false);
        writer.boolean(false);
        writer.boolean(false); // tx preference
        writer.boolean(false); // tx effective
        writer.u16(0U);        // inhibit
        writer.u8(state.receive == st::ReceivePhase::receiving ? 2U : 1U);
        writer.u8(0U);
        writer.u8(0U);
        writer.u8(0U);
        writer.u8(0U);
        writer.u8(static_cast<std::uint8_t>(state.policy));
        writer.u8(static_cast<std::uint8_t>(state.policy));
        writer.boolean(false); // peer lqa
        writer.u8(0U);         // pending
        writer.u64(state.event_next);
        writer.u64(state.event_first);
        writer.u64(0U);
        writer.u64(0U);
        writer.u64(0U);
        writer.u64(0U);
        writer.u8(state.offer_call ? 2U : 1U); // the actions
        writer.u16(static_cast<std::uint16_t>(st::Operation::set_receive_enabled));
        writer.u8(1U);
        writer.boolean(true);
        writer.u16(0U);
        if (state.offer_call)
        {
            writer.u16(static_cast<std::uint16_t>(st::Operation::call));
            writer.u8(0U);
            writer.boolean(true);
            writer.u16(0U);
        }
        writer.text(""); // diagnostic
        writer.u64(state.utc_revision);
        writer.boolean(false);
    }

    // The wire reference's Reception, field for field (section 5), so a test can push what a
    // board would.
    static void encode_reception(remote::Writer& writer, const st::Reception& reception)
    {
        writer.u8(static_cast<std::uint8_t>(reception.observation_kind));
        writer.text(reception.own.view());
        writer.text(reception.origin.view());
        writer.text(reception.destination.view());
        writer.text(reception.channel_id.view());
        writer.boolean(reception.declared_hz.has_value());
        if (reception.declared_hz)
        {
            writer.u64(*reception.declared_hz);
        }
        writer.boolean(reception.confirmed_hz.has_value());
        if (reception.confirmed_hz)
        {
            writer.u64(*reception.confirmed_hz);
        }
        writer.u8(static_cast<std::uint8_t>(reception.conclusion));
        writer.u16(reception.flags);
        writer.boolean(reception.first_sample.has_value());
        if (reception.first_sample)
        {
            writer.u64(reception.first_sample->segment);
            writer.u64(reception.first_sample->sample_index);
        }
        writer.u8(static_cast<std::uint8_t>(reception.raw_words.size()));
        for (const auto word : reception.raw_words.values())
        {
            writer.u32(word);
        }
        writer.u32(reception.raw_words_omitted);
        writer.u8(static_cast<std::uint8_t>(reception.commands.size()));
        for (const auto& command : reception.commands.values())
        {
            writer.u8(static_cast<std::uint8_t>(command.kind));
            writer.u32(command.raw_word);
            writer.boolean(command.valid);
            writer.text(command.text.view());
            writer.boolean(false); // No peer LQA.
        }
        writer.boolean(reception.local_quality.has_value());
        if (reception.local_quality)
        {
            writer.u8(reception.local_quality->mean_vote_disagreements);
            writer.u32(reception.local_quality->accepted_words);
        }
        writer.boolean(reception.estimated_snr.has_value());
        if (reception.estimated_snr)
        {
            writer.f64(reception.estimated_snr->db);
            writer.u32(reception.estimated_snr->signal_symbols);
            writer.u32(reception.estimated_snr->baseline_symbols);
        }
    }

    static void encode_event(remote::Writer& writer, const st::StationEvent& event)
    {
        const auto& meta = event.meta;
        writer.u16(static_cast<std::uint16_t>(meta.kind));
        writer.u64(meta.boot);
        writer.u64(meta.sequence);
        writer.u64(meta.station_epoch);
        writer.u64(meta.input_epoch);
        writer.u64(meta.channel_generation);
        writer.boolean(false);
        writer.u64(meta.monotonic_us);
        writer.u8(static_cast<std::uint8_t>(meta.time_basis));
        writer.boolean(false);
        writer.boolean(false);
        writer.u8(static_cast<std::uint8_t>(meta.source));
        if (const auto* reception = std::get_if<st::Reception>(&event.body))
        {
            encode_reception(writer, *reception);
        }
        else if (const auto* health = std::get_if<st::Health>(&event.body))
        {
            writer.u8(static_cast<std::uint8_t>(health->severity));
            writer.u16(static_cast<std::uint16_t>(health->status));
            writer.u16(static_cast<std::uint16_t>(health->inhibit));
            writer.text(health->diagnostic.view());
        }
        else if (const auto* change = std::get_if<st::ConfigChange>(&event.body))
        {
            writer.u64(change->active_revision);
            writer.u64(change->saved_revision);
            writer.u8(static_cast<std::uint8_t>(change->active_policy));
            writer.u8(static_cast<std::uint8_t>(change->saved_policy));
            writer.u8(static_cast<std::uint8_t>(change->persistence));
        }
    }

    void on_request(const remote::Frame& frame)
    {
        const auto& header = frame.header;
        request_ops.push_back(header.code);
        request_headers.push_back(header);
        request_payloads.emplace_back(frame.payload.begin(), frame.payload.end());
        if (header.kind != remote::FrameKind::request)
        {
            return;
        }
        if (withhold_response && header.code == static_cast<std::uint16_t>(*withhold_response))
        {
            if (accept_withheld_command)
            {
                reply(header, st::Phase::accepted, st::Status::ok);
            }
            return;
        }
        std::array<std::byte, remote::max_payload_bytes> buffer{};
        remote::Writer body{buffer};
        switch (static_cast<st::Operation>(header.code))
        {
        case st::Operation::hello:
        {
            remote::Reader reader{frame.payload};
            const auto epoch = reader.u64();
            static_cast<void>(reader.u8()); // min_major
            state.asked_min_minor = reader.u8();
            static_cast<void>(reader.u8()); // max_major
            state.asked_max_minor = reader.u8();
            // The highest version both sides speak, as the firmware grants it.
            state.session_minor = std::min(state.highest_minor, state.asked_max_minor);
            if (epoch != state.epoch || echo_wrong_epoch)
            {
                if (echo_wrong_epoch)
                {
                    encode_hello_body(body, epoch + 1U);
                    mSessionOpen = true;
                    reply(header, st::Phase::completed, st::Status::ok, body.written());
                }
                else
                {
                    reply(header, st::Phase::rejected, st::Status::stale);
                }
                return;
            }
            encode_hello_body(body, epoch);
            mSessionOpen = true;
            reply(header, st::Phase::completed, st::Status::ok, body.written());
            // What the station produced between this Hello and the session's first
            // Snapshot: already counted in that Snapshot's event_next.
            for (const auto& event : events_after_hello)
            {
                retain_event(event);
            }
            events_after_hello.clear();
            return;
        }
        case st::Operation::heartbeat:
            if (answer_heartbeats)
            {
                reply(header, st::Phase::completed, st::Status::ok);
            }
            return;
        case st::Operation::get_snapshot:
        {
            remote::Reader reader{frame.payload};
            const auto after = reader.u64();
            if (after == state.wire_revision)
            {
                body.boolean(false);
            }
            else
            {
                encode_snapshot_body(body);
            }
            reply(header, st::Phase::completed, st::Status::ok, body.written());
            return;
        }
        case st::Operation::get_time:
            last_get_time_request = header.request;
            body.u64(header.request * 100U); // sample monotonic
            body.u64(state.utc_revision);
            body.boolean(false);
            reply(header, st::Phase::completed, st::Status::ok, body.written());
            return;
        case st::Operation::set_utc:
        {
            remote::Reader reader{frame.payload};
            last_set_utc_expected_revision = reader.u64();
            last_set_utc_reference = reader.u64();
            last_set_utc_anchor_ms = static_cast<std::uint64_t>(reader.i64());
            ++state.utc_revision;
            body.u64(state.utc_revision);
            body.boolean(false);
            reply(header, st::Phase::completed, st::Status::ok, body.written());
            return;
        }
        case st::Operation::detach:
            reply(header, st::Phase::completed, st::Status::ok);
            return;
        case st::Operation::read_events:
        {
            remote::Reader reader{frame.payload};
            static_cast<void>(reader.u64());
            auto next = reader.u64();
            const auto max_count = reader.u8();
            if (next < state.event_first)
            {
                next = state.event_first;
            }
            std::vector<std::vector<std::byte>> taken;
            while (taken.size() < max_count && next < state.event_next && next - state.event_first < state.event_records.size())
            {
                taken.push_back(state.event_records[static_cast<std::size_t>(next - state.event_first)]);
                ++next;
            }
            body.u64(state.event_first);
            body.u64(next);
            body.u64(0U);
            body.boolean(next < state.event_next);
            body.u8(static_cast<std::uint8_t>(taken.size()));
            for (const auto& record : taken)
            {
                body.bytes(record);
            }
            reply(header, st::Phase::completed, st::Status::ok, body.written());
            return;
        }
        case st::Operation::read_settings:
        {
            if (!state.settings)
            {
                reply(header, st::Phase::rejected, st::Status::unavailable, {}, "no settings record");
                return;
            }
            body.u64(state.settings->revision);
            // The record in the schema of the session: before 1.2 it is schema 1,
            // which has no link timeout.
            auto held = state.settings->settings;
            held.schema = state.session_minor >= 2U ? st::settings_schema : st::settings_schema_without_link_timeout;
            if (state.session_minor < 2U)
            {
                held.link_timeout_seconds = st::default_link_timeout_seconds;
            }
            held.schema = state.read_schema.value_or(held.schema);
            remote::encode_settings(body, held);
            reply(header, st::Phase::completed, st::Status::ok, body.written());
            return;
        }
        case st::Operation::apply_settings:
        {
            if (!answer_commands)
            {
                return;
            }
            remote::Reader reader{frame.payload};
            for (int field = 0; field < 5; ++field)
            {
                static_cast<void>(reader.u64()); // The scope.
            }
            state.last_apply_mode = reader.u8();
            st::Settings candidate{};
            const bool whole = remote::decode_settings(reader, candidate) && reader.done();
            ++state.apply_count;
            state.last_applied = candidate;
            // The firmware's parser is strict: the record must be whole, and in the
            // schema of the session. Firmware from before 1.2 reads schema 1 only.
            const auto session_schema = state.session_minor >= 2U ? st::settings_schema : st::settings_schema_without_link_timeout;
            if (!whole || candidate.schema != session_schema)
            {
                const std::array schema_error{st::FieldError{1U, std::nullopt, std::nullopt, st::Status::invalid}};
                reply(header, st::Phase::rejected, st::Status::invalid, {}, "settings schema", schema_error);
                return;
            }
            if (state.apply_status != st::Status::ok)
            {
                reply(header, st::Phase::rejected, state.apply_status, {}, state.apply_diagnostic, state.apply_errors);
                return;
            }
            reply(header, st::Phase::accepted, st::Status::ok);
            const auto revision = state.settings ? state.settings->revision + 1U : 1U;
            state.settings = st::SettingsRecord{revision, candidate};
            state.saved_revision = revision;
            ++state.scope.config_revision;
            ++state.wire_revision;
            reply(header, st::Phase::completed, st::Status::ok);
            return;
        }
        case st::Operation::set_receive_enabled:
        {
            if (!answer_commands)
            {
                return;
            }
            remote::Reader reader{frame.payload};
            for (int field = 0; field < 5; ++field)
            {
                static_cast<void>(reader.u64()); // The scope, which this stand-in does not check.
            }
            const auto enabled = reader.boolean();
            reply(header, st::Phase::accepted, st::Status::ok);
            state.receive = enabled ? st::ReceivePhase::receiving : st::ReceivePhase::stopped;
            ++state.wire_revision;
            reply(header, st::Phase::completed, st::Status::ok);
            return;
        }
        case st::Operation::set_transmit_enabled:
            if (answer_commands)
            {
                reply(header, st::Phase::accepted, st::Status::ok);
                reply(header, st::Phase::completed, st::Status::ok);
            }
            return;
        case st::Operation::call:
        {
            if (!answer_commands)
            {
                return;
            }
            remote::Reader reader{frame.payload};
            for (int field = 0; field < 5; ++field)
            {
                static_cast<void>(reader.u64()); // The scope, which this stand-in does not check.
            }
            state.last_call_peer = std::string{reader.text(st::max_address_bytes)};
            ++state.call_count;
            reply(header, st::Phase::accepted, st::Status::ok);
            reply(header, st::Phase::completed, st::Status::ok);
            return;
        }
        case st::Operation::stop_ale:
            if (answer_commands)
            {
                reply(header, st::Phase::accepted, st::Status::ok);
                state.receive = st::ReceivePhase::stopped;
                state.scan = st::ScanPhase::stopped;
                ++state.wire_revision;
                reply(header, st::Phase::completed, st::Status::ok);
            }
            return;
        case st::Operation::read_radio:
        {
            if (!answer_commands)
            {
                return;
            }
            if (!radio_offered())
            {
                reply(header, st::Phase::rejected, st::Status::unsupported);
                return;
            }
            ++state.radio_read_count;
            if (!frame.payload.empty())
            {
                reply(header, st::Phase::rejected, st::Status::invalid, {}, "ReadRadio takes no payload");
                return;
            }
            if (state.radio_read_body)
            {
                body.raw(*state.radio_read_body);
            }
            else
            {
                write_radio_info_bytes(body, state.radio);
            }
            reply(header, st::Phase::completed, st::Status::ok, body.written());
            return;
        }
        case st::Operation::apply_radio:
        {
            if (!answer_commands)
            {
                return;
            }
            if (!radio_offered())
            {
                reply(header, st::Phase::rejected, st::Status::unsupported);
                return;
            }
            // The firmware's order: the shape, the scope, the catalog, then
            // whether the station can take a radio change now.
            remote::Reader reader{frame.payload};
            const auto epoch = reader.u64();
            bool unused_zero = true;
            for (int field = 0; field < 4; ++field)
            {
                unused_zero = reader.u64() == 0U && unused_zero;
            }
            st::RadioSetup setup{};
            const bool whole = remote::decode_radio_setup(reader, setup) && reader.done();
            ++state.radio_apply_count;
            state.last_radio_epoch = epoch;
            if (!whole)
            {
                reply(header, st::Phase::rejected, st::Status::invalid, {}, "ApplyRadio takes a Scope and a RadioSetup");
                return;
            }
            state.last_radio_setup = setup;
            if (!unused_zero)
            {
                reply(header, st::Phase::rejected, st::Status::invalid, {}, "unused Scope fields must be zero");
                return;
            }
            if (epoch != state.scope.station_epoch)
            {
                reply(header, st::Phase::rejected, st::Status::stale, {}, "the station's scope has changed: read the Snapshot");
                return;
            }
            const auto errors = st::check_radio_setup(setup, state.radio.catalog.values());
            if (!errors.empty())
            {
                reply(header, st::Phase::rejected, st::Status::invalid, {}, "the radio setup is not valid for this firmware's catalog", errors.values());
                return;
            }
            if (!state.radio.apply_available)
            {
                const bool busy = state.radio.apply_inhibit == st::Inhibit::busy;
                reply(header, st::Phase::rejected, busy ? st::Status::busy : st::Status::unavailable, {},
                      busy ? "stop receive, the scan and any transmission before changing the radio" : "no storage for the radio setup on this board");
                return;
            }
            reply(header, st::Phase::accepted, st::Status::ok);
            if (state.radio_save_fails)
            {
                reply(header, st::Phase::failed, st::Status::persistence_failure, {}, "the card write failed; the saved radio setup is unchanged");
                return;
            }
            // Saved and handed to the radio service. The radio is not bound by
            // this: the service goes to look for it.
            const auto revision = state.radio.saved ? state.radio.saved->revision + 1U : 1U;
            state.radio.saved = st::RadioRecord{revision, setup};
            if (!state.radio_keeps_binding_on_save)
            {
                state.radio.binding = {};
                state.radio.binding.state = st::RadioBindingState::waiting;
                state.radio.binding.model = setup.model;
                state.radio.binding.radio_state = st::RadioControlState::disconnected;
            }
            if (state.radio_publish_change)
            {
                retain_event(config_change_event(state.boot, state.event_next, revision));
            }
            reply(header, st::Phase::completed, st::Status::ok);
            return;
        }
        default:
            if (answer_commands)
            {
                reply(header, st::Phase::rejected, st::Status::unsupported);
            }
            return;
        }
    }

    [[nodiscard]] bool radio_offered() const noexcept { return state.session_minor >= 1U && state.offer_radio; }

    remote::FrameParser mParser{};
    std::deque<std::byte> mRx{};
    bool mSessionOpen{};
};

} // namespace modem_test
