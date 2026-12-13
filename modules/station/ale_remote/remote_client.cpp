/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "remote_client.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>

namespace modem_app::remote
{

namespace
{

constexpr std::uint64_t ms = 1'000U; // microseconds in a millisecond

constexpr std::uint64_t handshake_timeout_us = 3'000U * ms;
// Response latency and accepted operation completion are separate host budgets.
// Expiration never retransmits a command or revokes the controller session.
constexpr std::uint64_t response_timeout_us = 5'000U * ms;
constexpr std::uint64_t completion_timeout_us = 180'000U * ms;
constexpr std::uint64_t incomplete_frame_timeout_us = 5'000U * ms;
constexpr std::uint64_t heartbeat_period_us = 500U * ms;
constexpr std::uint64_t heartbeat_loss_us = 3'000U * ms;
constexpr std::uint64_t snapshot_period_us = 250U * ms;
constexpr std::uint64_t utc_period_us = 300'000U * ms;
constexpr std::uint64_t utc_retry_us = 30'000U * ms;
constexpr std::uint32_t utc_validity_ms = 900'000U;
constexpr std::uint64_t cleanup_before_detach_us = 1'000U * ms;
constexpr std::uint64_t read_backoff_us = 30'000U * ms;
constexpr std::uint64_t detach_flush_us = 250U * ms;
constexpr std::int64_t clock_step_tolerance_ms = 50;
constexpr std::int64_t clock_adjust_ms = 1'000;
constexpr unsigned handshake_attempts = 3U;
constexpr std::size_t max_results_held = 40U;
constexpr std::size_t event_store_capacity = 128U;
constexpr std::size_t max_tracked = 24U;
// The ALE1 minor versions this client speaks: 1.0 to 1.2. 1.1 adds the radio
// operations (ReadRadio and ApplyRadio); 1.2 is the settings record with the
// link inactivity timeout (settings schema 2).
constexpr std::uint8_t highest_minor = 2U;
constexpr std::uint8_t minor_radio = 1U;
constexpr std::uint8_t minor_link_timeout = 2U;
constexpr std::uint16_t field_link_timeout = 34U; // FieldError field ID of link_timeout_seconds; 27 to 33 are the modem's radio setup

st::Binding issue_binding() noexcept
{
    static std::atomic<std::uint64_t> last{0U};
    return last.fetch_add(1U, std::memory_order_relaxed) + 1U;
}

// What a tracked request is for.
enum class Purpose : std::uint8_t
{
    hello,
    heartbeat,
    snapshot,
    events,
    get_time,
    set_utc,
    detach,
    command
};

struct Tracked
{
    bool used{};
    Purpose purpose{Purpose::command};
    std::uint64_t request{};
    st::Operation operation{};
    std::uint64_t correlation{};
    st::Binding binding{};
    bool cleanup{};
    bool accepted_seen{};
    std::uint64_t deadline_us{};
};

struct QueuedCommand
{
    st::StationRequest request{};
    bool cleanup{};
};

} // namespace

struct RemoteClient::State
{
    State(SerialTransport& transport_in, ClientClock& clock_in, ClientIdentity identity_in) : transport{transport_in}, clock{clock_in}, identity{std::move(identity_in)} {}

    SerialTransport& transport;
    ClientClock& clock;
    ClientIdentity identity;

    // --- Connection -------------------------------------------------------------
    ConnectionPhase phase{ConnectionPhase::idle};
    std::string port{};
    std::string diagnostic{};
    unsigned attempts{};
    FrameParser parser{};
    std::uint64_t partial_since_us{};
    bool had_session{};

    // --- Handshake ----------------------------------------------------------------
    std::uint64_t handshake_deadline_us{};
    bool have_ready{};
    std::uint64_t ready_boot{};
    std::uint64_t ready_epoch{};
    bool hello_sent{};

    // --- Session ------------------------------------------------------------------
    std::uint64_t session{};
    std::uint64_t boot{};
    HelloInfo hello{};
    st::Binding binding{};
    std::uint64_t next_request{1U};

    // --- Outgoing -----------------------------------------------------------------
    std::array<std::byte, max_frame_bytes> tx{};
    std::size_t tx_length{};
    std::size_t tx_sent{};
    std::array<std::byte, max_payload_bytes> payload{};
    std::array<Tracked, max_tracked> tracked{};
    std::deque<QueuedCommand> cleanup_queue{};
    std::deque<QueuedCommand> ordinary_queue{};
    std::deque<st::StationCommandResult> results{};

    // --- Liveness -----------------------------------------------------------------
    std::uint64_t next_heartbeat_us{};
    std::uint64_t heartbeat_confirmed_us{};
    bool heartbeat_outstanding{};
    std::uint64_t snapshot_due_us{};
    bool detach_requested{};
    std::uint64_t detach_requested_us{};
    std::uint64_t detach_started_us{};

    // --- Station state ------------------------------------------------------------
    bool have_snapshot{};
    WireSnapshot wire{};
    st::Revision provider_revision{};
    std::uint64_t wire_revision{};
    bool snapshot_stale{};

    // --- Events -------------------------------------------------------------------
    std::vector<st::StationEvent> events{};
    st::DeviceId events_device{};
    st::Token events_boot{};
    std::uint64_t read_cursor{}; // The next sequence ReadEvents has not yet returned.
    bool history_read_started{};
    // Where this session's own events begin: the modem's event_next in the first
    // Snapshot read after this session's Hello. The modem numbers its events in
    // order within a boot and never reuses a number, so an event at or past this
    // one was produced after that Snapshot was taken, and so after the Hello. An
    // earlier one is the backlog of before the session, or of the short time
    // between the Hello and that Snapshot, and stays history. Unset until that
    // Snapshot has been read: until then nothing read back is called new.
    std::optional<std::uint64_t> session_floor{};
    std::uint64_t events_due_us{};

    // --- UTC synchronisation ------------------------------------------------------
    enum class UtcStep : std::uint8_t
    {
        idle,
        waiting_time,
        ready_to_set,
        waiting_set
    };
    SetUtcRequest set_pending{};
    UtcStep utc_step{UtcStep::idle};
    std::uint64_t utc_due_us{};
    bool utc_attempted{};
    std::int64_t utc_before_ms{};
    std::uint64_t mono_before_us{};
    std::uint64_t time_request{};
    TimeSample time_sample{};
    std::int64_t utc_offset_baseline_ms{};
    bool utc_ok{};

    // ----------------------------------------------------------------------------------

    [[nodiscard]] std::uint64_t now() const noexcept { return clock.monotonic_us(); }
    [[nodiscard]] bool live() const noexcept
    {
        return phase == ConnectionPhase::resetting || phase == ConnectionPhase::handshaking || phase == ConnectionPhase::reading || phase == ConnectionPhase::connected ||
               phase == ConnectionPhase::detaching;
    }
    [[nodiscard]] bool tx_free() const noexcept { return tx_length == tx_sent; }

    void bump() noexcept { ++provider_revision; }

    // A new connection starts from nothing of the last one except what the readers
    // hold: the revision keeps growing, so a snapshot read before is never "unchanged",
    // and same-boot events stay readable once Hello confirms their identity. The
    // old binding ends here, and a command built against it is stale.
    void begin_connection()
    {
        parser.reset();
        partial_since_us = 0U;
        had_session = false;
        have_ready = false;
        hello_sent = false;
        session = 0U;
        boot = 0U;
        hello = {};
        binding = 0U;
        next_request = 1U;
        tx_length = 0U;
        tx_sent = 0U;
        tracked = {};
        cleanup_queue.clear();
        ordinary_queue.clear();
        next_heartbeat_us = 0U;
        heartbeat_confirmed_us = 0U;
        heartbeat_outstanding = false;
        snapshot_due_us = 0U;
        detach_requested = false;
        detach_requested_us = 0U;
        detach_started_us = 0U;
        wire_revision = 0U;
        read_cursor = 0U;
        history_read_started = false;
        session_floor.reset();
        events_due_us = 0U;
        snapshot_stale = false;
        utc_step = UtcStep::idle;
        utc_due_us = 0U;
        utc_attempted = false;
        utc_ok = false;
        diagnostic.clear();
        attempts = 0U;
        bump();
    }

    Tracked* find_tracked(std::uint64_t request) noexcept
    {
        for (auto& slot : tracked)
        {
            if (slot.used && slot.request == request)
            {
                return &slot;
            }
        }
        return nullptr;
    }

    Tracked* free_slot() noexcept
    {
        for (auto& slot : tracked)
        {
            if (!slot.used)
            {
                return &slot;
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool purpose_outstanding(Purpose purpose) const noexcept
    {
        return std::ranges::any_of(tracked, [purpose](const Tracked& slot) { return slot.used && slot.purpose == purpose; });
    }

    [[nodiscard]] std::size_t commands_outstanding(bool cleanup) const noexcept
    {
        std::size_t count = 0U;
        for (const auto& slot : tracked)
        {
            if (slot.used && slot.purpose == Purpose::command)
            {
                count += slot.cleanup == cleanup ? 1U : 0U;
            }
        }
        return count;
    }

    // --- Failure and ending --------------------------------------------------------

    void push_result(st::StationCommandResult result)
    {
        if (results.size() >= max_results_held * 2U)
        {
            return; // The reader is not reading; held results are never overwritten.
        }
        results.push_back(std::move(result));
    }

    void provider_result(std::uint64_t correlation, st::Operation operation, st::Binding result_binding, st::Phase result_phase, st::Status status, std::string_view text)
    {
        st::StationCommandResult result{};
        result.correlation = correlation;
        result.operation = operation;
        result.binding = result_binding;
        result.origin = st::ResultOrigin::provider;
        result.outcome.phase = result_phase;
        result.outcome.status = status;
        static_cast<void>(result.outcome.diagnostic.assign(text));
        push_result(std::move(result));
    }

    [[nodiscard]] bool link_timeout_offered() const noexcept { return (hello.station_features & st::feature_link_timeout) != 0U; }

    // The settings schema of the session: on_hello() has checked that the
    // version granted and the link timeout feature agree.
    [[nodiscard]] std::uint16_t session_schema() const noexcept { return hello.minor >= minor_link_timeout ? st::settings_schema : st::settings_schema_without_link_timeout; }

    // The answer to a settings command whose link timeout this modem cannot hold.
    void refuse_link_timeout(const st::StationRequest& request)
    {
        st::StationCommandResult result{};
        result.correlation = request.correlation;
        result.operation = request.operation;
        result.binding = request.binding;
        result.origin = st::ResultOrigin::provider;
        result.outcome.phase = st::Phase::rejected;
        result.outcome.status = st::Status::unsupported;
        static_cast<void>(result.outcome.diagnostic.assign("This modem's firmware has no link timeout setting."));
        static_cast<void>(result.outcome.errors.push_back(st::FieldError{.field = field_link_timeout, .element = std::nullopt, .member = std::nullopt, .status = st::Status::unsupported}));
        push_result(std::move(result));
    }

    void reject_queue(std::deque<QueuedCommand>& queue, std::string_view reason)
    {
        for (auto& queued : queue)
        {
            provider_result(queued.request.correlation, queued.request.operation, queued.request.binding, st::Phase::rejected, st::Status::stale, reason);
        }
        queue.clear();
    }

    void reject_queued(std::string_view reason)
    {
        reject_queue(cleanup_queue, reason);
        reject_queue(ordinary_queue, reason);
    }

    // Retire only the expired request. Heartbeats still own session liveness.
    // Reads resume at a slow backoff; mutations are never automatically retried.
    void expire_requests(std::uint64_t at)
    {
        for (auto& slot : tracked)
        {
            if (!slot.used || slot.purpose == Purpose::hello || slot.purpose == Purpose::heartbeat ||
                slot.purpose == Purpose::detach || at < slot.deadline_us)
            {
                continue;
            }
            diagnostic = slot.accepted_seen ? "The modem did not complete an accepted command in time; its outcome is unknown."
                                           : "Timed out sending a request or waiting for its response; the session remains connected.";
            switch (slot.purpose)
            {
            case Purpose::command:
                provider_result(slot.correlation, slot.operation, slot.binding, st::Phase::unknown, st::Status::unknown_outcome, diagnostic);
                break;
            case Purpose::snapshot:
                snapshot_stale = true;
                wire_revision = 0U;
                snapshot_due_us = at + read_backoff_us;
                break;
            case Purpose::events:
                events_due_us = at + read_backoff_us;
                break;
            case Purpose::get_time:
            case Purpose::set_utc:
                utc_ok = false;
                utc_step = UtcStep::idle;
                utc_due_us = at + utc_retry_us;
                break;
            default:
                break;
            }
            slot = {}; // A late result for this request is ignored.
            bump();
        }
    }

    // The connection has ended and no more answers will come. A command that was
    // sent has an unknown outcome; one that was not sent never reached the modem.
    void settle_commands(std::string_view reason)
    {
        for (auto& slot : tracked)
        {
            if (slot.used && slot.purpose == Purpose::command)
            {
                provider_result(slot.correlation, slot.operation, slot.binding, st::Phase::unknown, st::Status::unknown_outcome, reason);
            }
            slot = {};
        }
        reject_queued(reason);
        tx_length = 0U;
        tx_sent = 0U;
    }

    void fail(std::string_view reason)
    {
        if (!live())
        {
            return;
        }
        diagnostic = std::string{reason};
        settle_commands(reason);
        transport.close();
        phase = ConnectionPhase::failed;
        bump();
    }

    void finish_detach()
    {
        settle_commands("The connection was closed.");
        transport.close();
        phase = ConnectionPhase::detached;
        bump();
    }

    // --- Frames out -----------------------------------------------------------------

    // Encodes one request frame into the transmit buffer. False when it cannot be
    // staged now (the buffer is busy or the table is full): nothing was consumed.
    bool stage(Purpose purpose, st::Operation operation, std::span<const std::byte> body, std::uint64_t correlation, st::Binding command_binding, bool hello_frame = false,
               bool cleanup_command = false)
    {
        auto* slot = tx_free() ? free_slot() : nullptr;
        if (slot == nullptr)
        {
            return false;
        }
        const auto request = next_request;
        FrameHeader header{FrameKind::request, static_cast<std::uint16_t>(operation), 0U, hello_frame ? 0U : session, request, hello_frame ? 0U : boot};
        const auto size = encode_frame(header, body, tx);
        if (!size)
        {
            return false;
        }
        ++next_request;
        tx_length = *size;
        tx_sent = 0U;
        *slot = {true, purpose, request, operation, correlation, command_binding, cleanup_command, false, now() + response_timeout_us};
        return true;
    }

    void pump_write()
    {
        // One transport call per owner turn: a slow positive partial write must
        // yield to receive processing, deadlines and the rest of the PC worker.
        // Keep the exact suffix for the next turn; never start another frame here.
        if (tx_sent < tx_length)
        {
            const auto written = transport.write(std::span<const std::byte>{tx.data() + tx_sent, tx_length - tx_sent});
            if (!written.ok)
            {
                fail(transport.error().empty() ? "The serial port failed." : transport.error());
                return;
            }
            if (written.count == 0U)
            {
                return;
            }
            tx_sent += written.count;
        }
    }

    // --- Frames in ------------------------------------------------------------------

    void on_ready(const Frame& frame)
    {
        std::uint64_t epoch{};
        if (frame.header.session != 0U || frame.header.request != 0U || frame.header.code != 0U || !decode_transport_ready(frame.payload, epoch))
        {
            fail("The modem sent an invalid TransportReady.");
            return;
        }
        if (phase == ConnectionPhase::handshaking && !have_ready)
        {
            have_ready = true;
            ready_boot = frame.header.boot;
            ready_epoch = epoch;
            return;
        }
        // A repeat of the same Ready is ignored, including after Hello; a changed one
        // means the stream was reset while connected.
        if (have_ready && frame.header.boot == ready_boot && epoch == ready_epoch)
        {
            return;
        }
        fail("The modem reset its connection.");
    }

    void on_hello(const Frame& frame, const ResultPayload& result)
    {
        if (result.outcome.phase != st::Phase::completed || result.outcome.status != st::Status::ok)
        {
            std::string reason{"The modem refused the connection"};
            if (result.outcome.status == st::Status::busy)
            {
                reason = "Another controller is already connected to the modem";
            }
            else if (result.outcome.status == st::Status::incompatible)
            {
                reason = "The modem does not speak this protocol version";
            }
            if (!result.outcome.diagnostic.empty())
            {
                reason += ": ";
                reason += result.outcome.diagnostic.view();
            }
            fail(reason);
            return;
        }
        Reader reader{result.body};
        HelloInfo info;
        if (!decode_hello_info(reader, info) || !reader.done() || info.major != 1U || info.minor > highest_minor || info.transport_epoch != ready_epoch || frame.header.boot != ready_boot ||
            frame.header.session == 0U)
        {
            fail("The modem's Hello answer is not valid.");
            return;
        }
        // ALE1 1.2 is the settings record with the link inactivity timeout, and a
        // station says it has the setting with a feature bit. The two must agree:
        // a 1.2 session without the bit, or the bit in an earlier session, would
        // leave the record's schema undecided.
        const bool timeout_feature = (info.station_features & st::feature_link_timeout) != 0U;
        if (timeout_feature != (info.minor >= minor_link_timeout))
        {
            fail("The modem's Hello answer is not valid: its version and its link timeout feature disagree.");
            return;
        }
        // Only the operations this contract defines are kept: those of ALE1 1.0
        // and the two radio operations of 1.1, each by its own number. A later
        // version's operations must not appear available here, so nothing is
        // admitted by a range above ReadEvents. A modem lists the radio
        // operations only in a session of 1.1 or later and only when it has a
        // radio service to choose for; a modem that lists neither has no radio
        // choice, and the request is then refused here as unsupported.
        st::BoundedList<st::Capability, st::max_capabilities> known{};
        for (const auto& capability : info.capabilities.values())
        {
            const bool radio = info.minor >= minor_radio && (capability.operation == st::Operation::read_radio || capability.operation == st::Operation::apply_radio);
            if (capability.operation <= st::Operation::read_events || radio)
            {
                static_cast<void>(known.push_back(capability)); // No more than the list it came from.
            }
        }
        info.capabilities = known;
        // A sequence number belongs to one device and one boot. Retain same-boot
        // reconnect history, but never let a former stream advance the new cursor
        // or be presented again as this modem's live traffic. The PC reception log
        // owns long-term history independently of this transport cache.
        if (events_device != info.device_id || events_boot != frame.header.boot)
        {
            events.clear();
            events_device = info.device_id;
            events_boot = frame.header.boot;
        }
        hello = info;
        session = frame.header.session;
        boot = frame.header.boot;
        session_floor.reset(); // A new session: its own events begin at its own first Snapshot.
        binding = issue_binding();
        had_session = true;
        phase = ConnectionPhase::reading;
        next_heartbeat_us = now();
        heartbeat_confirmed_us = now(); // Hello establishes the initial liveness window.
        snapshot_due_us = now();
        utc_due_us = now();
        utc_offset_baseline_ms = clock.utc_unix_ms() - static_cast<std::int64_t>(now() / ms);
        bump();
    }

    void apply_snapshot(WireSnapshot incoming)
    {
        wire = std::move(incoming);
        wire_revision = wire.revision;
        have_snapshot = true;
        snapshot_stale = false;
        // The result that brought this Snapshot carried this session and this boot
        // (on_frame drops any other). Sequences start at 1, so a zero here is not a
        // boundary and none is taken from it.
        if (!session_floor && wire.snapshot.event_next != 0U)
        {
            session_floor = wire.snapshot.event_next;
        }
        wire.snapshot.binding = binding;
        bump();
        if (phase == ConnectionPhase::reading)
        {
            phase = ConnectionPhase::connected;
        }
    }

    void on_snapshot(const ResultPayload& result)
    {
        if (result.outcome.phase == st::Phase::rejected && result.outcome.status == st::Status::stale)
        {
            wire_revision = 0U; // Ask for a full copy next time.
            return;
        }
        if (result.outcome.phase != st::Phase::completed)
        {
            return;
        }
        Reader reader{result.body};
        bool present{};
        WireSnapshot incoming;
        if (!decode_snapshot_body(reader, present, incoming) || !reader.done())
        {
            fail("The modem's snapshot is not valid.");
            return;
        }
        if (present)
        {
            apply_snapshot(std::move(incoming));
        }
        else if (phase == ConnectionPhase::reading && have_snapshot)
        {
            phase = ConnectionPhase::connected;
            bump();
        }
    }

    // Keeps this device/boot stream by sequence and drops the oldest; an event
    // already held keeps the delivery it was first taken in with.
    void store_event(st::StationEvent event)
    {
        const auto same = [&event](const st::StationEvent& held) { return held.meta.boot == event.meta.boot && held.meta.sequence == event.meta.sequence; };
        if (std::ranges::any_of(events, same))
        {
            return;
        }
        const auto position = std::ranges::upper_bound(events, event.meta.sequence, {}, [](const st::StationEvent& held) { return held.meta.sequence; });
        events.insert(position, std::move(event));
        if (events.size() > event_store_capacity)
        {
            events.erase(events.begin());
        }
        // Whatever is now held contiguously from the cursor is read.
        while (std::ranges::any_of(events, [this](const st::StationEvent& held) { return held.meta.sequence == read_cursor && read_cursor != 0U; }))
        {
            ++read_cursor;
        }
        bump();
    }

    void on_events(const ResultPayload& result)
    {
        if (result.outcome.phase != st::Phase::completed)
        {
            return;
        }
        Reader reader{result.body};
        EventBatchView batch;
        if (!decode_event_batch(reader, batch) || !reader.done())
        {
            fail("The modem's event batch is not valid.");
            return;
        }
        for (std::size_t index = 0U; index < batch.count; ++index)
        {
            st::StationEvent event;
            if (!decode_event_record(batch.records[index], event) || event.meta.boot != boot)
            {
                fail("The modem sent an invalid event record.");
                return;
            }
            // Read back, not pushed. It is this session's own event only when its
            // number says so; how late or soon it arrived here says nothing.
            event.delivery = (session_floor && event.meta.sequence >= *session_floor) ? st::EventDelivery::live : st::EventDelivery::recovered;
            store_event(std::move(event));
        }
        read_cursor = std::max(read_cursor, batch.next_cursor);
        history_read_started = true;
    }

    void on_push_event(const Frame& frame)
    {
        st::StationEvent event;
        if (!decode_event_record(frame.payload, event) || frame.header.session != session || static_cast<std::uint64_t>(event.meta.kind) != frame.header.code ||
            event.meta.sequence != frame.header.request || event.meta.boot != frame.header.boot || frame.header.boot != boot)
        {
            fail("The modem sent an invalid event.");
            return;
        }
        event.delivery = st::EventDelivery::live; // Produced after this session's Hello.
        store_event(std::move(event));
    }

    void begin_set_utc(const ResultPayload& result)
    {
        Reader reader{result.body};
        if (result.outcome.phase != st::Phase::completed || !decode_time_sample(reader, time_sample) || !reader.done())
        {
            utc_step = UtcStep::idle;
            utc_due_us = now() + utc_retry_us;
            utc_ok = false;
            return;
        }
        const auto utc_after = clock.utc_unix_ms();
        const auto mono_after = now();
        const auto wall_delta = utc_after - utc_before_ms;
        const auto mono_delta = static_cast<std::int64_t>((mono_after - mono_before_us) / ms);
        const auto step = wall_delta > mono_delta ? wall_delta - mono_delta : mono_delta - wall_delta;
        if (step > clock_step_tolerance_ms)
        {
            utc_step = UtcStep::idle; // The PC clock moved during the exchange: not a measurement.
            utc_due_us = now() + utc_retry_us;
            utc_ok = false;
            return;
        }
        // The midpoint of the two PC readings is the PC time at the modem's anchor.
        const auto anchor = (utc_before_ms + utc_after + 1) / 2;
        SetUtcRequest request{};
        request.expected_utc_revision = time_sample.clock.utc_revision;
        request.reference_time_request = time_request;
        request.anchor_unix_ms = anchor;
        request.valid_for_ms = utc_validity_ms; // Host accuracy is unknown: no uncertainty is claimed.
        set_pending = request;
        utc_step = UtcStep::ready_to_set; // Sent at the next frame boundary.
    }

    void on_set_utc(const ResultPayload& result)
    {
        const bool good = result.outcome.phase == st::Phase::completed;
        utc_step = UtcStep::idle;
        utc_ok = good;
        utc_due_us = now() + (good ? utc_period_us : utc_retry_us);
        if (good)
        {
            utc_offset_baseline_ms = clock.utc_unix_ms() - static_cast<std::int64_t>(now() / ms);
        }
        // A new mapping changes the snapshot's clock: read it again.
        wire_revision = 0U;
        snapshot_due_us = 0U;
    }

    void on_command_result(Tracked& slot, const ResultPayload& result)
    {
        st::StationCommandResult out{};
        out.correlation = slot.correlation;
        out.operation = slot.operation;
        out.binding = slot.binding;
        out.origin = st::ResultOrigin::station;
        out.outcome = result.outcome;
        if (result.outcome.phase == st::Phase::completed && slot.operation == st::Operation::read_settings)
        {
            Reader reader{result.body};
            st::SettingsRecord record;
            if (!decode_settings_record(reader, record) || !reader.done())
            {
                fail("The modem's settings are not valid.");
                return;
            }
            // The record must be in the schema of this session, checked before the
            // record is brought to the current schema: ALE1 1.2 carries schema 2,
            // and 1.0 and 1.1 carry schema 1. Any other schema, or the other one
            // of the two, is a modem that does not keep the contract, and its
            // record is not shown as the station's settings.
            if (record.settings.schema != session_schema())
            {
                fail("The modem's settings are not in the schema of this session.");
                return;
            }
            if (record.settings.link_timeout_seconds > st::max_link_timeout_seconds)
            {
                fail("The modem's settings are not valid: the link timeout is out of range.");
                return;
            }
            // A modem from before the link timeout sends a schema 1 record, which
            // reads with the default. The PC keeps every record at the current schema.
            record.settings = st::at_current_schema(record.settings);
            out.settings = record;
        }
        if (result.outcome.phase == st::Phase::completed && slot.operation == st::Operation::read_radio)
        {
            Reader reader{result.body};
            st::RadioInfo info;
            if (decode_radio_info(reader, info) && reader.done())
            {
                out.radio = info;
            }
            else
            {
                // The radio records are beside the station, not part of it: an
                // answer this version cannot read is reported as this read's
                // failure, in the provider's own name, and the session goes on.
                // Receive, scan and links do not depend on the radio page.
                out.origin = st::ResultOrigin::provider;
                out.outcome = {};
                out.outcome.phase = st::Phase::failed;
                out.outcome.status = st::Status::incompatible;
                static_cast<void>(out.outcome.diagnostic.assign("The modem's radio information is not valid for this version of modem-terminal."));
            }
        }
        const bool terminal = st::is_terminal(result.outcome.phase);
        const bool read_only = slot.operation == st::Operation::read_radio;
        push_result(std::move(out));
        if (terminal)
        {
            slot = {};
            if (!read_only)
            {
                wire_revision = 0U; // State has probably changed: read it now.
                snapshot_due_us = 0U;
            }
        }
        else if (!slot.accepted_seen)
        {
            slot.accepted_seen = true;
            slot.deadline_us = now() + completion_timeout_us;
        }
    }

    void on_result(const Frame& frame)
    {
        auto* slot = find_tracked(frame.header.request);
        if (slot == nullptr)
        {
            return; // An answer to nothing outstanding; nothing in it is acted on.
        }
        if (static_cast<std::uint16_t>(slot->operation) != frame.header.code)
        {
            fail("The modem answered with the wrong operation.");
            return;
        }
        if (slot->purpose != Purpose::hello && (frame.header.session != session || frame.header.boot != boot))
        {
            return; // A stale answer from another session or boot has no effect.
        }
        ResultPayload result;
        if (!split_result(frame.payload, result))
        {
            fail("The modem's result is not valid.");
            return;
        }
        const auto purpose = slot->purpose;
        const bool terminal = st::is_terminal(result.outcome.phase);
        if (purpose != Purpose::command && terminal)
        {
            *slot = {};
        }
        switch (purpose)
        {
        case Purpose::hello:
            on_hello(frame, result);
            break;
        case Purpose::heartbeat:
            heartbeat_outstanding = false;
            if (!terminal || result.outcome.phase != st::Phase::completed)
            {
                fail("The modem refused a heartbeat.");
            }
            else
            {
                heartbeat_confirmed_us = now();
            }
            break;
        case Purpose::snapshot:
            on_snapshot(result);
            break;
        case Purpose::events:
            on_events(result);
            break;
        case Purpose::get_time:
            begin_set_utc(result);
            break;
        case Purpose::set_utc:
            on_set_utc(result);
            break;
        case Purpose::detach:
            if (phase == ConnectionPhase::detaching)
            {
                finish_detach();
            }
            break;
        case Purpose::command:
            on_command_result(*slot, result);
            break;
        }
    }

    void handle_frame(const Frame& frame)
    {
        switch (frame.header.kind)
        {
        case FrameKind::transport_ready:
            on_ready(frame);
            break;
        case FrameKind::result:
            on_result(frame);
            break;
        case FrameKind::event:
            if (phase == ConnectionPhase::reading || phase == ConnectionPhase::connected)
            {
                on_push_event(frame);
            }
            break;
        case FrameKind::request:
            fail("The modem sent a request.");
            break;
        }
    }

    void read_input()
    {
        std::array<std::byte, 4096> chunk{};
        for (unsigned round = 0U; round < 8U && live(); ++round)
        {
            const auto read = transport.read(chunk);
            if (!read.ok)
            {
                fail(transport.error().empty() ? "The serial port failed." : transport.error());
                return;
            }
            if (read.count == 0U)
            {
                break;
            }
            std::span<const std::byte> input{chunk.data(), read.count};
            while (!input.empty() && live())
            {
                Frame frame;
                const auto status = parser.feed(input, frame);
                if (status == ParseStatus::error)
                {
                    fail("The modem sent data that is not valid ALE1.");
                    return;
                }
                if (status == ParseStatus::frame)
                {
                    handle_frame(frame);
                }
            }
        }
        if (live() && parser.partial())
        {
            if (partial_since_us == 0U)
            {
                partial_since_us = now();
            }
            else if (now() - partial_since_us > incomplete_frame_timeout_us)
            {
                fail("The modem stopped in the middle of a frame.");
            }
        }
        else
        {
            partial_since_us = 0U;
        }
    }

    // --- Timers and the next frame ----------------------------------------------------

    void restart_handshake(std::string_view why)
    {
        if (attempts >= handshake_attempts)
        {
            fail(why);
            return;
        }
        ++attempts;
        have_ready = false;
        hello_sent = false;
        next_request = 1U;
        tx_length = 0U;
        tx_sent = 0U;
        tracked = {};
        parser.reset();
        if (!transport.reset())
        {
            fail(transport.error().empty() ? "The serial port could not be reset." : transport.error());
            return;
        }
        handshake_deadline_us = now() + handshake_timeout_us;
    }

    void run_handshake()
    {
        if (have_ready && !hello_sent)
        {
            constexpr std::size_t id_bytes = 8U;
            // ALE1 1.0 to 1.2. A modem from before the link timeout answers 1.0 or
            // 1.1 and is used as before.
            const HelloRequest request{ready_epoch, 1U, 0U, 1U, highest_minor, std::span<const std::byte>{identity.id.data(), id_bytes}, identity.name};
            const auto size = encode_hello(request, payload);
            if (size && stage(Purpose::hello, st::Operation::hello, std::span<const std::byte>{payload.data(), *size}, 0U, 0U, true))
            {
                hello_sent = true;
                handshake_deadline_us = now() + handshake_timeout_us;
            }
            return;
        }
        if (now() > handshake_deadline_us)
        {
            restart_handshake(have_ready ? "The modem did not answer Hello." : "The modem did not say TransportReady.");
        }
    }

    bool stage_command(std::deque<QueuedCommand>& queue)
    {
        if (queue.empty())
        {
            return false;
        }
        auto& next = queue.front();
        const auto size = encode_station_request(next.request, payload);
        if (!size)
        {
            provider_result(next.request.correlation, next.request.operation, next.request.binding, st::Phase::rejected, st::Status::invalid, "The command could not be encoded.");
            queue.pop_front();
            return true;
        }
        if (!stage(Purpose::command, next.request.operation, std::span<const std::byte>{payload.data(), *size}, next.request.correlation, next.request.binding, false, next.cleanup))
        {
            return false;
        }
        queue.pop_front();
        return true;
    }

    bool stage_internal()
    {
        const auto at = now();
        if (phase == ConnectionPhase::detaching)
        {
            const bool waiting_cleanup = !cleanup_queue.empty() || commands_outstanding(true) != 0U;
            if (waiting_cleanup && at - detach_requested_us < cleanup_before_detach_us)
            {
                if (stage_command(cleanup_queue))
                {
                    return true;
                }
                // Waiting for cleanup results still services heartbeats below.
            }
            else
            {
                reject_queue(cleanup_queue, "Cleanup could not be sent within the disconnect budget.");
                if (!purpose_outstanding(Purpose::detach) && detach_started_us == 0U && stage(Purpose::detach, st::Operation::detach, {}, 0U, 0U))
                {
                    detach_started_us = at;
                    return true;
                }
                return false;
            }
        }
        if (!heartbeat_outstanding && at >= next_heartbeat_us)
        {
            if (stage(Purpose::heartbeat, st::Operation::heartbeat, {}, 0U, 0U))
            {
                heartbeat_outstanding = true;
                next_heartbeat_us = at + heartbeat_period_us;
                return true;
            }
            return false;
        }
        if (phase == ConnectionPhase::detaching)
        {
            return false;
        }
        if (utc_step == UtcStep::ready_to_set)
        {
            const auto size = encode_set_utc(set_pending, payload);
            if (size && stage(Purpose::set_utc, st::Operation::set_utc, std::span<const std::byte>{payload.data(), *size}, 0U, 0U))
            {
                utc_step = UtcStep::waiting_set;
                return true;
            }
            if (!size)
            {
                utc_step = UtcStep::idle;
                utc_due_us = at + utc_retry_us;
            }
            return false;
        }
        // The first read of the PC's UTC comes before the first snapshot.
        if (utc_step == UtcStep::idle && at >= utc_due_us)
        {
            utc_attempted = true;
            utc_before_ms = clock.utc_unix_ms();
            mono_before_us = at;
            const auto next_id = next_request;
            if (stage(Purpose::get_time, st::Operation::get_time, {}, 0U, 0U))
            {
                time_request = next_id;
                utc_step = UtcStep::waiting_time;
                return true;
            }
            return false;
        }
        if (phase == ConnectionPhase::reading && !utc_attempted)
        {
            return false;
        }
        if (!purpose_outstanding(Purpose::snapshot) && at >= snapshot_due_us)
        {
            const auto size = encode_get_snapshot(wire_revision, payload);
            if (size && stage(Purpose::snapshot, st::Operation::get_snapshot, std::span<const std::byte>{payload.data(), *size}, 0U, 0U))
            {
                snapshot_due_us = at + snapshot_period_us;
                return true;
            }
            return false;
        }
        if (phase == ConnectionPhase::connected && at >= events_due_us && !purpose_outstanding(Purpose::events) && have_snapshot && (!history_read_started || wire.snapshot.event_next > read_cursor))
        {
            const auto size = encode_read_events(boot, history_read_started ? read_cursor : 0U, st::max_events_per_read, payload);
            if (size && stage(Purpose::events, st::Operation::read_events, std::span<const std::byte>{payload.data(), *size}, 0U, 0U))
            {
                return true;
            }
        }
        return false;
    }

    void service()
    {
        if (!live())
        {
            return;
        }
        read_input();
        if (!live())
        {
            return;
        }
        const auto at = now();
        if (phase == ConnectionPhase::reading || phase == ConnectionPhase::connected)
        {
            expire_requests(at);
        }
        if (phase == ConnectionPhase::handshaking)
        {
            run_handshake();
        }
        else
        {
            // A partial outgoing frame may prevent staging the next heartbeat.
            // Liveness must expire even when no heartbeat could be put on the wire.
            if (at - heartbeat_confirmed_us > heartbeat_loss_us)
            {
                fail("The modem stopped answering.");
                return;
            }
            // A change of the PC clock calls for a fresh synchronisation.
            if (phase == ConnectionPhase::connected && utc_ok && utc_step == UtcStep::idle && at < utc_due_us)
            {
                const auto offset = clock.utc_unix_ms() - static_cast<std::int64_t>(at / ms);
                const auto drift = offset > utc_offset_baseline_ms ? offset - utc_offset_baseline_ms : utc_offset_baseline_ms - offset;
                if (drift > clock_adjust_ms)
                {
                    utc_due_us = at;
                }
            }
            const bool flushed_late = detach_started_us != 0U && at - detach_started_us > detach_flush_us;
            const bool never_sent = detach_started_us == 0U && at - detach_requested_us > cleanup_before_detach_us + 3U * detach_flush_us;
            if (phase == ConnectionPhase::detaching && (flushed_late || never_sent))
            {
                finish_detach(); // The result did not arrive in time; the policy is already in force.
                return;
            }
        }
        // At a frame boundary: cleanup, then the rest of the station's own traffic, then
        // ordinary commands.
        if (live() && tx_free() && phase != ConnectionPhase::handshaking)
        {
            bool staged = phase == ConnectionPhase::connected && stage_command(cleanup_queue);
            staged = staged || stage_internal();
            if (!staged && phase == ConnectionPhase::connected)
            {
                static_cast<void>(stage_command(ordinary_queue));
            }
        }
        if (live())
        {
            pump_write();
        }
    }
};

// --- Public ------------------------------------------------------------------------

RemoteClient::RemoteClient(SerialTransport& transport, ClientClock& clock, ClientIdentity identity) : mState{std::make_unique<State>(transport, clock, std::move(identity))} {}

RemoteClient::~RemoteClient() noexcept
{
    auto& state = *mState;
    if (state.live())
    {
        state.transport.close();
    }
}

void RemoteClient::connect(std::string_view port)
{
    auto& state = *mState;
    if (state.live())
    {
        return;
    }
    state.begin_connection();
    state.port = std::string{port};
    state.attempts = 1U;
    state.phase = ConnectionPhase::resetting;
    if (!state.transport.open(port))
    {
        const std::string reason{state.transport.error()};
        state.diagnostic = reason.empty() ? "The serial port could not be opened." : reason;
        state.phase = ConnectionPhase::failed;
        state.bump();
        return;
    }
    if (!state.transport.reset())
    {
        const std::string reason{state.transport.error()};
        state.transport.close();
        state.diagnostic = reason.empty() ? "The serial port could not be reset." : reason;
        state.phase = ConnectionPhase::failed;
        state.bump();
        return;
    }
    state.parser.reset();
    state.phase = ConnectionPhase::handshaking;
    state.handshake_deadline_us = state.now() + handshake_timeout_us;
    state.bump();
}

void RemoteClient::service() noexcept
{
    mState->service();
}

bool RemoteClient::idle() const noexcept
{
    const auto& state = *mState;
    const bool nothing_pending =
        state.cleanup_queue.empty() && state.ordinary_queue.empty() && state.results.empty() && state.commands_outstanding(true) == 0U && state.commands_outstanding(false) == 0U;
    return nothing_pending;
}

bool RemoteClient::live() const noexcept
{
    return mState->live();
}

ConnectionStatus RemoteClient::connection() const
{
    const auto& state = *mState;
    return {state.phase, state.port, state.diagnostic, state.attempts, state.utc_ok};
}

st::ProviderInfo RemoteClient::info() const noexcept
{
    const auto& state = *mState;
    st::ProviderInfo out{};
    out.location = st::StationLocation::remote;
    if (!state.had_session)
    {
        out.connection = state.live() ? st::Readiness::not_ready : (state.phase == ConnectionPhase::failed ? st::Readiness::faulted : st::Readiness::unavailable);
        return out;
    }
    out.binding = state.binding;
    out.device_id = state.hello.device_id;
    out.firmware = state.hello.firmware;
    out.core_revision = state.hello.core_revision;
    out.station_revision = state.hello.station_revision;
    out.boot_id = state.boot;
    out.session_id = state.session;
    out.limits = state.hello.limits;
    out.capabilities = state.hello.capabilities;
    out.station_features = state.hello.station_features;
    out.event_kinds = state.hello.event_kinds;
    switch (state.phase)
    {
    case ConnectionPhase::connected:
        out.connection = st::Readiness::ready;
        break;
    case ConnectionPhase::failed:
        out.connection = st::Readiness::faulted;
        break;
    case ConnectionPhase::detached:
        out.connection = st::Readiness::unavailable;
        break;
    default:
        out.connection = st::Readiness::not_ready;
        break;
    }
    return out;
}

namespace
{

// Whether the modem advertised this variant of this operation (section 5).
bool supported(const HelloInfo& hello, const st::StationRequest& request) noexcept
{
    std::uint8_t variant = 0U;
    switch (request.operation)
    {
    case st::Operation::read_settings:
        variant = static_cast<std::uint8_t>(request.settings_selector);
        break;
    case st::Operation::apply_settings:
        variant = static_cast<std::uint8_t>(request.apply_mode);
        break;
    case st::Operation::scan:
        variant = static_cast<std::uint8_t>(request.scan_action);
        break;
    case st::Operation::set_receive_enabled:
    case st::Operation::set_transmit_enabled:
        variant = request.enabled ? 1U : 0U;
        break;
    case st::Operation::sound:
        variant = static_cast<std::uint8_t>(request.sound_kind);
        break;
    case st::Operation::call:
        variant = request.directed_lqa ? 1U : 0U;
        break;
    default:
        break;
    }
    return std::ranges::any_of(hello.capabilities.values(),
                               [&](const st::Capability& capability) { return capability.operation == request.operation && (capability.variants & (1U << variant)) != 0U; });
}

} // namespace

st::SubmitStatus RemoteClient::submit(const st::StationRequestView& request) noexcept
{
    auto& state = *mState;
    st::StationRequest copy{};
    switch (st::copy_request(request, copy))
    {
    case st::Status::ok:
        break;
    case st::Status::unsupported:
        return st::SubmitStatus::unsupported;
    default:
        return st::SubmitStatus::invalid;
    }
    if (state.phase != ConnectionPhase::connected)
    {
        return st::SubmitStatus::unavailable;
    }
    if (copy.binding != state.binding)
    {
        return st::SubmitStatus::stale;
    }
    if (!supported(state.hello, copy))
    {
        return st::SubmitStatus::unsupported;
    }
    const bool duplicate = std::ranges::any_of(state.tracked, [&copy](const Tracked& slot) { return slot.used && slot.purpose == Purpose::command && slot.correlation == copy.correlation; }) ||
                           std::ranges::any_of(state.cleanup_queue, [&copy](const QueuedCommand& queued) { return queued.request.correlation == copy.correlation; }) ||
                           std::ranges::any_of(state.ordinary_queue, [&copy](const QueuedCommand& queued) { return queued.request.correlation == copy.correlation; });
    if (duplicate)
    {
        return st::SubmitStatus::invalid;
    }
    const bool cleanup = st::admission_class(copy.operation, copy.enabled) == st::AdmissionClass::cleanup;
    auto& queue = cleanup ? state.cleanup_queue : state.ordinary_queue;
    const std::size_t limit = cleanup ? st::max_cleanup_outstanding : st::max_ordinary_outstanding;
    if (queue.size() + state.commands_outstanding(cleanup) >= limit || state.results.size() >= max_results_held)
    {
        return st::SubmitStatus::busy;
    }
    if (copy.candidate)
    {
        // The record goes out in the schema this session carries. A modem from
        // before the link timeout takes schema 1, which has no place for the
        // value: the default is what such a record means, and any other value is
        // refused here, by name, and never dropped on the way.
        auto& candidate = *copy.candidate;
        const bool default_timeout = candidate.link_timeout_seconds == st::default_link_timeout_seconds;
        if (state.link_timeout_offered())
        {
            if (default_timeout)
            {
                candidate.schema = st::settings_schema;
            }
        }
        else if (!default_timeout)
        {
            state.refuse_link_timeout(copy);
            return st::SubmitStatus::accepted;
        }
        else
        {
            candidate.schema = st::settings_schema_without_link_timeout;
        }
    }
    queue.push_back({std::move(copy), cleanup});
    return st::SubmitStatus::accepted;
}

st::ResultCount RemoteClient::poll_results(std::span<st::StationCommandResult> out) noexcept
{
    auto& state = *mState;
    st::ResultCount count{};
    while (count.written < out.size() && !state.results.empty())
    {
        out[count.written] = std::move(state.results.front());
        state.results.pop_front();
        ++count.written;
    }
    count.more_pending = !state.results.empty();
    return count;
}

st::SnapshotCopy RemoteClient::copy_snapshot(st::Revision after, st::Snapshot& snapshot) noexcept
{
    auto& state = *mState;
    if (!state.have_snapshot)
    {
        return {st::SnapshotStatus::unavailable, 0U, 0U};
    }
    if (after == state.provider_revision)
    {
        return {st::SnapshotStatus::unchanged, state.provider_revision, state.binding};
    }
    snapshot = state.wire.snapshot;
    snapshot.revision = state.provider_revision;
    snapshot.binding = state.binding;
    if (state.phase != ConnectionPhase::connected)
    {
        // A snapshot kept after the connection ended is the last known state, not the
        // modem's present one: nothing is available and nothing is ready.
        snapshot.rx_readiness = st::Readiness::unavailable;
        snapshot.tx_readiness = st::Readiness::unavailable;
        snapshot.tx_effective = false;
        for (auto& action : snapshot.actions.values())
        {
            action.available = false;
            action.reason = st::Inhibit::controller_loss;
        }
        static_cast<void>(snapshot.diagnostic.assign(state.diagnostic.empty() ? std::string_view{"Not connected to the modem."} : std::string_view{state.diagnostic}));
    }
    return {state.snapshot_stale || after > state.provider_revision ? st::SnapshotStatus::stale : st::SnapshotStatus::current, state.provider_revision, state.binding};
}

st::EventBatch RemoteClient::read_events(st::EventCursor cursor, std::span<st::StationEvent> out) noexcept
{
    auto& state = *mState;
    st::EventBatch batch{};
    if (!state.had_session)
    {
        return batch; // unavailable
    }
    if (cursor.boot != 0U && cursor.boot != state.boot)
    {
        batch.status = st::EventBatchStatus::reset_required;
        return batch;
    }
    if (!cursor.device.empty() && !(cursor.device == state.hello.device_id))
    {
        batch.status = st::EventBatchStatus::reset_required;
        return batch;
    }
    batch.status = st::EventBatchStatus::ok;
    batch.next_cursor = {state.hello.device_id, state.boot, cursor.next_sequence};
    const auto first = std::ranges::find_if(state.events, [&cursor](const st::StationEvent& held) { return held.meta.sequence >= cursor.next_sequence; });
    auto taken = first;
    while (taken != state.events.end() && batch.written < out.size())
    {
        out[batch.written] = *taken;
        ++batch.written;
        ++taken;
    }
    if (batch.written != 0U)
    {
        const auto first_sequence = first->meta.sequence;
        batch.lost_before_first = cursor.next_sequence != 0U && first_sequence > cursor.next_sequence ? first_sequence - cursor.next_sequence : 0U;
        batch.next_cursor.next_sequence = out[batch.written - 1U].meta.sequence + 1U;
    }
    batch.more_pending = taken != state.events.end();
    return batch;
}

st::DetachStatus RemoteClient::request_detach() noexcept
{
    auto& state = *mState;
    switch (state.phase)
    {
    case ConnectionPhase::detached:
        return st::DetachStatus::detached;
    case ConnectionPhase::detaching:
        return st::DetachStatus::already_detaching;
    case ConnectionPhase::connected:
    case ConnectionPhase::reading:
        // Detach is the last request on the session; anything not yet sent is not.
        state.reject_queue(state.ordinary_queue, "The connection is detaching; the command was not sent.");
        state.detach_requested = true;
        state.detach_requested_us = state.now();
        state.detach_started_us = 0U;
        state.phase = ConnectionPhase::detaching;
        state.bump();
        return st::DetachStatus::started;
    case ConnectionPhase::failed:
    case ConnectionPhase::idle:
    case ConnectionPhase::resetting:
    case ConnectionPhase::handshaking:
        state.finish_detach();
        return st::DetachStatus::detached;
    }
    return st::DetachStatus::failed;
}

st::ProviderLifecycle RemoteClient::lifecycle() const noexcept
{
    const auto& state = *mState;
    st::ProviderLifecycle out{};
    switch (state.phase)
    {
    case ConnectionPhase::idle:
    case ConnectionPhase::resetting:
    case ConnectionPhase::handshaking:
    case ConnectionPhase::reading:
        out.phase = st::LifecyclePhase::connecting;
        break;
    case ConnectionPhase::connected:
        out.phase = st::LifecyclePhase::connected;
        break;
    case ConnectionPhase::detaching:
        out.phase = st::LifecyclePhase::detaching;
        break;
    case ConnectionPhase::detached:
        out.phase = st::LifecyclePhase::detached;
        out.drained = true;
        break;
    case ConnectionPhase::failed:
        out.phase = st::LifecyclePhase::faulted;
        out.drained = true; // The port is closed and nothing of the caller's is held.
        break;
    }
    out.disposition = st::StationDisposition::attached;
    if (state.phase == ConnectionPhase::detached || state.phase == ConnectionPhase::failed)
    {
        // What is left running is set by the modem's loss policy, and a closed port does
        // not confirm it: only a policy that keeps going says "continuing".
        const auto policy = state.have_snapshot ? state.wire.snapshot.active_loss_policy : st::LossPolicy::unconfigured;
        const bool continues = policy == st::LossPolicy::continue_operation || policy == st::LossPolicy::receive_scan_only;
        out.disposition = !state.had_session ? st::StationDisposition::stopped : (continues ? st::StationDisposition::continuing : st::StationDisposition::unknown);
    }
    static_cast<void>(out.diagnostic.assign(state.diagnostic));
    return out;
}

} // namespace modem_app::remote
