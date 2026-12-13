/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// Portable ALE station values.
//
// 50K view: one set of records describes an ALE station to whoever controls
// it. The local provider on the PC, the remote modem provider, the USB codec
// and the embedded endpoint all exchange these values. The fields, units,
// enum numbers and bounds are those of the ALE1 v1.0 wire reference
// (docs/AI/design/modem.terminal.remote-ale-wire.md); this header is their
// in-memory form and is never serialized by layout.
//
// Detailed view: every record is a fixed-size value. Text and lists carry
// their own length inside fixed storage, so a record can be copied into a
// queue slot without touching the heap. Writing past a bound is refused and
// leaves the destination unchanged; nothing is ever truncated. The header
// uses the standard library only: no Qt, no terminal module headers, no
// threads, no files, no exceptions and no RTTI.
//
// 5th-grade view: these are the forms the station and its controller fill
// in for each other. Every box on a form has a fixed size, so a form always
// fits in the tray it is passed in.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace modem_app::station
{

// --- Fixed v1 bounds (wire reference, section 1) ---------------------------

inline constexpr std::size_t max_channels = 32U;
inline constexpr std::size_t max_groups = 16U;
inline constexpr std::size_t max_group_members = 32U;
inline constexpr std::size_t max_id_bytes = 63U;
inline constexpr std::size_t max_name_bytes = 127U;
inline constexpr std::size_t max_profile_name_bytes = 63U;
inline constexpr std::size_t max_address_bytes = 15U;
inline constexpr std::size_t max_amd_bytes = 90U;
inline constexpr std::size_t max_reason_bytes = 160U;
inline constexpr std::size_t max_received_text_bytes = 128U;
inline constexpr std::size_t max_device_id_bytes = 32U;
inline constexpr std::size_t max_firmware_bytes = 63U;
inline constexpr std::size_t max_revision_text_bytes = 64U;
inline constexpr std::size_t max_field_errors = 8U;
inline constexpr std::size_t max_capabilities = 32U;
inline constexpr std::size_t max_pending = 10U;
inline constexpr std::size_t max_actions = 32U;
inline constexpr std::size_t max_raw_words = 128U;
inline constexpr std::size_t max_received_commands = 20U;
inline constexpr std::size_t max_events_per_read = 3U;
inline constexpr std::size_t event_ring_records = 128U;
// The radio records of ALE1 1.1 (an embedded modem's radio catalog and setup).
inline constexpr std::size_t max_radio_models = 8U;
inline constexpr std::size_t max_radio_bauds = 4U;
inline constexpr std::size_t max_radio_name_bytes = 31U;
inline constexpr std::size_t max_radio_reason_bytes = 63U;

// Requests that may be outstanding at once, by admission class.
inline constexpr std::size_t max_ordinary_outstanding = 8U;
inline constexpr std::size_t max_cleanup_outstanding = 2U;
inline constexpr std::size_t max_control_outstanding = 4U;

// The settings record's schema. Schema 2 appends the link inactivity timeout;
// a schema 1 record does not carry it and means the default. A station that
// offers the setting reports feature_link_timeout.
inline constexpr std::uint16_t settings_schema = 2U;
inline constexpr std::uint16_t settings_schema_without_link_timeout = 1U;
// Seconds an established link may carry no ALE traffic before the station
// leaves it (MIL-STD-188-141 A.5.5.3.5.2, Twa). Zero disables the timer.
inline constexpr std::uint32_t default_link_timeout_seconds = 30U;
inline constexpr std::uint32_t max_link_timeout_seconds = 3600U;
inline constexpr std::uint64_t min_frequency_hz = 1'800'000ULL;
inline constexpr std::uint64_t max_frequency_hz = 54'000'000ULL;
inline constexpr std::uint32_t min_dwell_ms = 1U;
inline constexpr std::uint32_t max_dwell_ms = 60'000U;
inline constexpr std::uint32_t min_duration_seconds = 5U;
inline constexpr std::uint32_t max_duration_seconds = 60U;

// --- Bounded containers ----------------------------------------------------

// Bytes of text with their length. The bytes are not interpreted here: the
// character rules of an address, an ID or an AMD message belong to the
// shared station validators.
template <std::size_t Capacity> class BoundedText
{
public:
    static_assert(Capacity > 0U && Capacity <= 0xFFFFU);

    constexpr BoundedText() noexcept = default;

    // False leaves the previous content in place. A longer text is never cut.
    // The source may be this text's own view() or any part of it, so
    // assign(view().substr(1)) drops the first byte. Byte i is read before
    // it is written and the unused tail is cleared last.
    [[nodiscard]] constexpr bool assign(std::string_view text) noexcept
    {
        if (text.size() > Capacity)
        {
            return false;
        }
        for (std::size_t index = 0U; index < text.size(); ++index)
        {
            mBytes[index] = text[index];
        }
        std::fill(mBytes.begin() + static_cast<std::ptrdiff_t>(text.size()), mBytes.end(), '\0');
        mSize = static_cast<std::uint16_t>(text.size());
        return true;
    }

    constexpr void clear() noexcept
    {
        mBytes.fill('\0');
        mSize = 0U;
    }

    // Valid while this object lives and is not assigned again.
    [[nodiscard]] constexpr std::string_view view() const noexcept { return {mBytes.data(), mSize}; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return mSize; }
    [[nodiscard]] constexpr bool empty() const noexcept { return mSize == 0U; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

    friend constexpr bool operator==(const BoundedText& left, const BoundedText& right) noexcept { return left.view() == right.view(); }

private:
    std::array<char, Capacity> mBytes{};
    std::uint16_t mSize{};
};

// An ordered list of at most Capacity values, held in place.
template <typename Value, std::size_t Capacity> class BoundedList
{
public:
    static_assert(Capacity > 0U && Capacity <= 0xFFFFU);

    constexpr BoundedList() noexcept = default;

    // False when the list is full; the list is unchanged.
    [[nodiscard]] constexpr bool push_back(const Value& value) noexcept
    {
        if (mSize == Capacity)
        {
            return false;
        }
        mValues[mSize] = value;
        ++mSize;
        return true;
    }

    // False leaves the previous content in place. A longer list is never cut.
    // The source may be this list's own values() or any part of it, so
    // assign(values().subspan(1)) removes the first element. Element i is
    // read before it is written and the unused tail is cleared last.
    [[nodiscard]] constexpr bool assign(std::span<const Value> values) noexcept
    {
        if (values.size() > Capacity)
        {
            return false;
        }
        const std::size_t previous = mSize;
        for (std::size_t index = 0U; index < values.size(); ++index)
        {
            mValues[index] = values[index];
        }
        mSize = static_cast<std::uint16_t>(values.size());
        for (std::size_t index = mSize; index < previous; ++index)
        {
            mValues[index] = Value{};
        }
        return true;
    }

    constexpr void clear() noexcept
    {
        std::fill_n(mValues.begin(), mSize, Value{});
        mSize = 0U;
    }

    // Valid while this object lives and is not changed.
    [[nodiscard]] constexpr std::span<const Value> values() const noexcept { return {mValues.data(), mSize}; }
    [[nodiscard]] constexpr std::span<Value> values() noexcept { return {mValues.data(), mSize}; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return mSize; }
    [[nodiscard]] constexpr bool empty() const noexcept { return mSize == 0U; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

    friend constexpr bool operator==(const BoundedList& left, const BoundedList& right) noexcept { return std::ranges::equal(left.values(), right.values()); }

private:
    std::array<Value, Capacity> mValues{};
    std::uint16_t mSize{};
};

using Id = BoundedText<max_id_bytes>;
using Name = BoundedText<max_name_bytes>;
using ProfileName = BoundedText<max_profile_name_bytes>;
using Address = BoundedText<max_address_bytes>;
using AmdText = BoundedText<max_amd_bytes>;
using Reason = BoundedText<max_reason_bytes>;
using ReceivedText = BoundedText<max_received_text_bytes>;
using DeviceId = BoundedList<std::uint8_t, max_device_id_bytes>;

// Nonzero once established, never reused; zero only where a field says so.
using Token = std::uint64_t;
using Revision = std::uint64_t;

// A provider's own name for the one station authority it is attached to.
// The provider issues a new value whenever that authority may have changed:
// a new controller session, a new boot, another device, or a replaced local
// engine. A value is nonzero and is never issued twice in a provider's
// life. It is opaque to the caller and is not a wire field: a remote
// provider keeps the device, boot and session it stands for to itself.
//
// A caller copies the binding and the Scope out of the SAME snapshot into
// its request. The provider compares the binding at submit and again just
// before it hands the command on, so an action prepared against a station
// that has since rebooted or reconnected is refused as stale, and is never
// carried over to the new session.
using Binding = std::uint64_t;

// --- Enumerations, with their wire numbers (section 4) ---------------------

enum class Phase : std::uint8_t
{
    accepted = 1,
    rejected = 2,
    completed = 3,
    failed = 4,
    cancelled = 5,
    unknown = 6
};

enum class Status : std::uint16_t
{
    ok = 0,
    invalid = 1,
    unsupported = 2,
    busy = 3,
    stale = 4,
    unavailable = 5,
    incompatible = 6,
    persistence_failure = 7,
    transport_failure = 8,
    station_failure = 9,
    unknown_outcome = 10,
    denied = 11,
    limit = 12,
    cancelled = 13,
    cursor_reset_required = 14,
    controller_lost = 15
};

enum class LossPolicy : std::uint8_t
{
    unconfigured = 0,
    continue_operation = 1,
    receive_scan_only = 2,
    stop_ale = 3
};
enum class ReceivePhase : std::uint8_t
{
    stopped = 0,
    starting = 1,
    receiving = 2,
    stopping = 3,
    faulted = 4
};
enum class ScanPhase : std::uint8_t
{
    stopped = 0,
    tuning = 1,
    settling = 2,
    scanning = 3,
    signal_hold = 4,
    manual_hold = 5,
    faulted = 6
};
enum class LinkPhase : std::uint8_t
{
    idle = 0,
    calling = 1,
    waiting_response = 2,
    responding = 3,
    waiting_ack = 4,
    linked = 5,
    retiring = 6,
    faulted = 7
};
enum class MessagePhase : std::uint8_t
{
    idle = 0,
    pending = 1,
    cancelling = 2,
    transmitted = 3,
    failed = 4,
    cancelled = 5
};
enum class CleanupPhase : std::uint8_t
{
    none = 0,
    pending = 1,
    failed = 2
};
enum class HoldCause : std::uint8_t
{
    none = 0,
    policy_unconfigured = 1,
    controller_receive_only = 2,
    controller_stop = 3,
    explicit_stop = 4,
    runtime_fault = 5
};
enum class PersistencePhase : std::uint8_t
{
    clean = 0,
    saving = 1,
    saved_not_active = 2,
    failed = 3
};
enum class Inhibit : std::uint16_t
{
    none = 0,
    permission_off = 1,
    channel_denied = 2,
    group_denied = 3,
    radio_not_ready = 4,
    output_not_ready = 5,
    cleanup_pending = 6,
    controller_loss = 7,
    policy_unconfigured = 8,
    save_failed_disable = 9,
    runtime_fault = 10,
    no_channel = 11,
    busy = 12,
    station_unconfigured = 13
};
enum class Readiness : std::uint8_t
{
    unavailable = 0,
    not_ready = 1,
    ready = 2,
    faulted = 3
};
enum class Source : std::uint8_t
{
    live = 0,
    replay = 1,
    injected = 2
};
enum class UtcSource : std::uint8_t
{
    unset = 0,
    execution_host_clock = 1,
    synchronized_external = 2,
    pc_estimate = 3
};
enum class ObservationKind : std::uint8_t
{
    sounding = 0,
    call = 1,
    partial_frame = 2,
    discontinuity = 3
};
enum class Conclusion : std::uint8_t
{
    none = 0,
    tis = 1,
    twas = 2,
    from = 3
};
enum class ReceivedCommandKind : std::uint8_t
{
    unknown = 0,
    amd = 1,
    lqa = 2
};
enum class TimeBasis : std::uint8_t
{
    occurrence = 0,
    capture = 1,
    publication_only = 2
};
enum class EventKind : std::uint16_t
{
    reception = 1,
    amd_received = 2,
    link_transition = 3,
    local_quality = 4,
    peer_lqa = 5,
    config_change = 6,
    health = 7,
    gap = 8
};
enum class LinkOrigin : std::uint8_t
{
    local = 0,
    incoming = 1
};
enum class LinkCause : std::uint8_t
{
    progress = 0,
    completed = 1,
    operator_stop = 2,
    controller_loss = 3,
    protocol_timeout = 4,
    device_fault = 5,
    peer_closed = 6,
    local_unlink = 7,
    inactivity = 8 // The link's inactivity timeout ran out; the station left the link and sent nothing.
};
enum class HealthSeverity : std::uint8_t
{
    info = 0,
    warning = 1,
    fault = 2
};
enum class GapReason : std::uint8_t
{
    ring_overwrite = 0,
    producer_drop = 1
};

// Operation IDs as the wire table writes them (hexadecimal).
enum class Operation : std::uint16_t
{
    hello = 0x0001,
    heartbeat = 0x0002,
    get_snapshot = 0x0003,
    get_request_result = 0x0004,
    detach = 0x0005,
    get_time = 0x0006,
    set_utc = 0x0007,
    read_settings = 0x0010,
    validate_settings = 0x0011,
    apply_settings = 0x0012,
    save_settings = 0x0013,
    set_receive_enabled = 0x0020,
    scan = 0x0021,
    set_transmit_enabled = 0x0022,
    sound = 0x0023,
    call = 0x0024,
    call_with_message = 0x0025,
    send_linked_message = 0x0026,
    unlink = 0x0027,
    stop_ale = 0x0028,
    resume_after_controller_loss = 0x0029,
    read_events = 0x0030,
    // ALE1 1.1: the radio an embedded modem drives. Only a modem lists them.
    read_radio = 0x0040,
    apply_radio = 0x0041
};

enum class SettingsSelector : std::uint8_t
{
    active = 0,
    saved = 1
};
enum class ApplyMode : std::uint8_t
{
    volatile_only = 0,
    durable = 1
};
enum class ScanAction : std::uint8_t
{
    start = 0,
    hold = 1,
    resume = 2,
    stop = 3
};
enum class SoundKind : std::uint8_t
{
    twas = 0,
    tis = 1
};

// Station feature bits (section 5).
inline constexpr std::uint16_t feature_parked_tx_frequency = 1U << 0U;
inline constexpr std::uint16_t feature_local_estimated_snr = 1U << 1U;
inline constexpr std::uint16_t feature_local_vote_quality = 1U << 2U;
inline constexpr std::uint16_t feature_peer_lqa = 1U << 3U;
// The station has the link inactivity timeout and takes it from a schema 2
// settings record. Without the bit the setting does not exist on the station.
inline constexpr std::uint16_t feature_link_timeout = 1U << 4U;

// Reception flag bits (section 9).
inline constexpr std::uint16_t reception_origin_complete = 1U << 0U;
inline constexpr std::uint16_t reception_destination_complete = 1U << 1U;
inline constexpr std::uint16_t reception_chain_broken = 1U << 2U;
inline constexpr std::uint16_t reception_truncated = 1U << 3U;
inline constexpr std::uint16_t reception_acquired_mid_chain = 1U << 4U;
inline constexpr std::uint16_t reception_invites_response = 1U << 5U;
inline constexpr std::uint16_t reception_group_call = 1U << 6U;

// --- Scopes and outcomes ---------------------------------------------------

// The precondition tokens a command was built against. A field a command
// does not use is zero. The station compares the used fields at admission
// and again immediately before the first effect.
struct Scope
{
    Token station_epoch{};
    Token command_scope{};
    Revision config_revision{};
    Token channel_generation{};
    Token link_epoch{};
    friend constexpr bool operator==(const Scope&, const Scope&) noexcept = default;
};

struct FieldError
{
    std::uint16_t field{};                // Field ID from the wire reference; zero is the whole record.
    std::optional<Id> element{};          // The channel or group ID, when one applies.
    std::optional<std::uint8_t> member{}; // Zero-based array index, when one helps.
    Status status{Status::invalid};
    friend constexpr bool operator==(const FieldError&, const FieldError&) noexcept = default;
};

struct Outcome
{
    Phase phase{Phase::unknown};
    Status status{Status::unknown_outcome};
    Scope scope{}; // The station's state when the outcome was produced, not the requested state.
    Revision saved_revision{};
    Reason diagnostic{};
    BoundedList<FieldError, max_field_errors> errors{};
    friend constexpr bool operator==(const Outcome&, const Outcome&) noexcept = default;
};

// --- Settings and capabilities (section 5) ---------------------------------

struct Channel
{
    Id id{};
    Name name{};
    std::uint64_t frequency_hz{};
    bool tx_allowed{};
    friend constexpr bool operator==(const Channel&, const Channel&) noexcept = default;
};

struct Group
{
    Id id{};
    Name name{};
    BoundedList<std::uint8_t, max_group_members> channel_indices{}; // Ordered indices into Settings::channels.
    std::uint32_t dwell_ms{};
    bool tx_allowed{};
    bool sounding_allowed{};
    friend constexpr bool operator==(const Group&, const Group&) noexcept = default;
};

// The complete station settings record. It holds no file path, no device
// binding and no Audio or Radio selection.
struct Settings
{
    std::uint16_t schema{settings_schema};
    Id profile_id{};
    ProfileName profile_name{};
    Address own{};
    BoundedList<Channel, max_channels> channels{};
    BoundedList<Group, max_groups> groups{};
    std::optional<std::uint8_t> selected_group{};
    std::optional<std::uint64_t> parked_tx_hz{};
    std::uint32_t sounding_seconds{};
    std::uint32_t call_scan_seconds{};
    bool tx_preference{};
    bool auto_answer{};
    LossPolicy loss_policy{LossPolicy::unconfigured};
    // Zero disables the timer. A schema 1 record holds the default here.
    std::uint32_t link_timeout_seconds{default_link_timeout_seconds};
    friend constexpr bool operator==(const Settings&, const Settings&) noexcept = default;
};

// The same record at the current schema. A valid schema 1 record holds the
// default link timeout, so only the schema number changes. A station, a store
// and a client keep their records in this form, so two records that mean the
// same compare equal; schema 1 exists on the wire and in older files only.
// Validate first: this does not make an invalid record valid.
[[nodiscard]] constexpr Settings at_current_schema(Settings settings) noexcept
{
    settings.schema = settings_schema;
    return settings;
}

struct SettingsRecord
{
    Revision revision{};
    Settings settings{};
    friend constexpr bool operator==(const SettingsRecord&, const SettingsRecord&) noexcept = default;
};

struct FieldLimit
{
    std::uint8_t max_channels{};
    std::uint8_t max_groups{};
    std::uint8_t max_members{};
    std::uint8_t max_address{};
    std::uint8_t max_amd{};
    friend constexpr bool operator==(const FieldLimit&, const FieldLimit&) noexcept = default;
};

struct Capability
{
    Operation operation{};
    std::uint16_t variants{}; // Bit n set: variant n of this operation is supported.
    friend constexpr bool operator==(const Capability&, const Capability&) noexcept = default;
};

// Where the station that answers this provider runs.
enum class StationLocation : std::uint8_t
{
    local = 0,
    remote = 1
};

// What a provider is and what it can do. A local provider fills the same
// identity fields from its own process; it has no USB session.
struct ProviderInfo
{
    StationLocation location{StationLocation::local};
    Binding binding{}; // Zero while the provider is attached to no station.
    DeviceId device_id{};
    BoundedText<max_firmware_bytes> firmware{};
    BoundedText<max_revision_text_bytes> core_revision{};    // Empty means unknown.
    BoundedText<max_revision_text_bytes> station_revision{}; // Empty means unknown.
    Token boot_id{};
    Token session_id{};
    FieldLimit limits{};
    BoundedList<Capability, max_capabilities> capabilities{}; // Ascending operation, no duplicates.
    std::uint16_t station_features{};
    std::uint16_t event_kinds{}; // Bit (kind - 1) set: that event kind is published.
    Readiness connection{Readiness::unavailable};
};

// --- Clock and snapshot (sections 6 and 8) ---------------------------------

struct UtcMapping
{
    Revision revision{};
    std::uint64_t anchor_monotonic_us{};
    std::int64_t anchor_unix_ms{};
    std::optional<std::uint32_t> uncertainty_ms{};       // Absent means unknown, not zero.
    std::optional<std::uint32_t> rate_uncertainty_ppm{}; // Absent means unknown, not zero.
    std::uint64_t valid_until_monotonic_us{};
    UtcSource source{UtcSource::unset};
    friend constexpr bool operator==(const UtcMapping&, const UtcMapping&) noexcept = default;
};

struct ClockStatus
{
    Revision utc_revision{};
    std::optional<UtcMapping> mapping{};
    friend constexpr bool operator==(const ClockStatus&, const ClockStatus&) noexcept = default;
};

// A peer's own report. An unavailable metric is absent, never zero.
struct PeerLqa
{
    bool report_requested{};
    std::optional<std::uint8_t> ber_code{};     // 0..30
    std::optional<std::uint8_t> sinad_db{};     // 0..30
    std::optional<std::uint8_t> multipath_ms{}; // 0..6
    friend constexpr bool operator==(const PeerLqa&, const PeerLqa&) noexcept = default;
};

// Whether the station would admit one variant of one operation right now.
// The presenter shows this; it does not work eligibility out for itself.
struct ActionState
{
    Operation operation{};
    std::uint8_t variant{};
    bool available{};
    Inhibit reason{Inhibit::none}; // None exactly when available.
    friend constexpr bool operator==(const ActionState&, const ActionState&) noexcept = default;
};

struct Pending
{
    Token session{};
    std::uint64_t request{};
    Operation operation{};
    Phase phase{Phase::accepted};
    friend constexpr bool operator==(const Pending&, const Pending&) noexcept = default;
};

struct Snapshot
{
    // The provider's own revision of this copy, not the station's wire
    // revision. It is nonzero, only ever grows in a provider's life, and
    // moves on every published change and on every new binding. A revision
    // therefore never names two different states, also across a reboot or
    // a reconnect of the station.
    Revision revision{};
    Binding binding{}; // The station authority this state was read from.
    Scope scope{};
    Revision saved_revision{};
    ReceivePhase receive{ReceivePhase::stopped};
    ScanPhase scan{ScanPhase::stopped};
    LinkPhase link{LinkPhase::idle};
    MessagePhase message{MessagePhase::idle};
    std::optional<std::uint8_t> channel_index{};
    std::optional<std::uint8_t> group_index{};
    Address peer{};
    std::optional<std::uint64_t> current_exchange{};
    std::optional<std::uint64_t> requested_hz{};
    std::optional<std::uint64_t> confirmed_hz{};
    bool tx_preference{}; // The remembered permission.
    bool tx_effective{};  // Whether the station may transmit now.
    Inhibit inhibit{Inhibit::none};
    Readiness rx_readiness{Readiness::unavailable};
    Readiness tx_readiness{Readiness::unavailable};
    CleanupPhase cleanup{CleanupPhase::none};
    HoldCause hold{HoldCause::none};
    PersistencePhase persistence{PersistencePhase::clean};
    LossPolicy active_loss_policy{LossPolicy::unconfigured};
    LossPolicy saved_loss_policy{LossPolicy::unconfigured};
    std::optional<PeerLqa> peer_lqa{};
    BoundedList<Pending, max_pending> pending{};
    std::uint64_t event_next{};
    std::uint64_t event_first_retained{};
    std::uint64_t event_dropped{};
    std::uint64_t source_frames{};
    std::uint64_t source_gap_events{};
    std::uint64_t observation_drops{};
    BoundedList<ActionState, max_actions> actions{}; // Ascending (operation, variant).
    Reason diagnostic{};
    ClockStatus clock{};
    friend constexpr bool operator==(const Snapshot&, const Snapshot&) noexcept = default;
};

// --- Events (section 9) ----------------------------------------------------

struct SamplePosition
{
    std::uint64_t segment{};
    std::uint64_t sample_index{};
    friend constexpr bool operator==(const SamplePosition&, const SamplePosition&) noexcept = default;
};

struct UtcTime
{
    std::int64_t unix_milliseconds{};
    UtcSource source{UtcSource::unset};
    Revision mapping_revision{};
    std::optional<std::uint32_t> uncertainty_ms{};
    friend constexpr bool operator==(const UtcTime&, const UtcTime&) noexcept = default;
};

struct EventMeta
{
    EventKind kind{EventKind::gap};
    Token boot{};
    std::uint64_t sequence{}; // Starts at one in each boot and never wraps.
    Token station_epoch{};
    Token input_epoch{};
    Token channel_generation{};
    std::optional<SamplePosition> sample{};
    std::uint64_t monotonic_us{};
    TimeBasis time_basis{TimeBasis::occurrence};
    std::optional<std::uint32_t> time_uncertainty_us{}; // Absent means unknown, not zero.
    std::optional<UtcTime> utc{};                       // Absent when it cannot be established.
    Source source{Source::live};
    friend constexpr bool operator==(const EventMeta&, const EventMeta&) noexcept = default;
};

struct LocalQuality
{
    std::uint8_t mean_vote_disagreements{}; // 0..48
    std::uint32_t accepted_words{};         // Nonzero.
    friend constexpr bool operator==(const LocalQuality&, const LocalQuality&) noexcept = default;
};

// The shared estimator's figure in dB. It is not SINAD and not a peer report.
struct EstimatedSnr
{
    double db{};
    std::uint32_t signal_symbols{};
    std::uint32_t baseline_symbols{};
    friend constexpr bool operator==(const EstimatedSnr&, const EstimatedSnr&) noexcept = default;
};

struct ReceivedCommand
{
    ReceivedCommandKind kind{ReceivedCommandKind::unknown};
    std::uint32_t raw_word{}; // Lower 24 bits.
    bool valid{};
    ReceivedText text{};
    std::optional<PeerLqa> peer_lqa{};
    friend constexpr bool operator==(const ReceivedCommand&, const ReceivedCommand&) noexcept = default;
};

struct Reception
{
    ObservationKind observation_kind{ObservationKind::sounding};
    Address own{};
    Address origin{};
    Address destination{};
    Id channel_id{};
    std::optional<std::uint64_t> declared_hz{};
    std::optional<std::uint64_t> confirmed_hz{};
    Conclusion conclusion{Conclusion::none};
    std::uint16_t flags{};
    std::optional<SamplePosition> first_sample{};
    BoundedList<std::uint32_t, max_raw_words> raw_words{};
    std::uint32_t raw_words_omitted{};
    BoundedList<ReceivedCommand, max_received_commands> commands{};
    std::optional<LocalQuality> local_quality{};
    std::optional<EstimatedSnr> estimated_snr{};
    friend constexpr bool operator==(const Reception&, const Reception&) noexcept = default;
};

struct AmdReceived
{
    std::uint64_t reception_sequence{};
    std::uint8_t command_index{};
    Address origin{};
    Address destination{};
    ReceivedText text{};
    bool complete{};
    friend constexpr bool operator==(const AmdReceived&, const AmdReceived&) noexcept = default;
};

struct LinkTransition
{
    std::uint64_t exchange_id{};
    Token link_epoch{};
    LinkOrigin origin{LinkOrigin::local};
    LinkPhase old_phase{LinkPhase::idle};
    LinkPhase new_phase{LinkPhase::idle};
    Address peer{};
    // The next four are the station's facts at the moment of the transition.
    // They are captured then and are never rebuilt from a later snapshot.
    Address own{};                                // Own address in force for this exchange.
    std::optional<std::uint64_t> confirmed_hz{};  // Absent when no frequency was confirmed.
    bool lqa_requested{};                         // The exchange carried a directed LQA request.
    std::optional<std::uint8_t> local_ber_code{}; // Local BER code 0..30; absent when not measured.
    LinkCause cause{LinkCause::progress};
    bool terminal{};
    Status status{Status::ok};
    Reason diagnostic{};
    friend constexpr bool operator==(const LinkTransition&, const LinkTransition&) noexcept = default;
};

struct LocalQualityEvent
{
    std::uint64_t reception_sequence{};
    Address peer{};
    std::uint64_t confirmed_hz{};
    std::optional<LocalQuality> quality{};
    std::optional<EstimatedSnr> snr{};
    friend constexpr bool operator==(const LocalQualityEvent&, const LocalQualityEvent&) noexcept = default;
};

struct PeerLqaEvent
{
    std::uint64_t reception_sequence{};
    std::uint64_t exchange_id{}; // Zero only for a report outside an admitted exchange.
    Token link_epoch{};
    Address peer{};
    PeerLqa report{};
    friend constexpr bool operator==(const PeerLqaEvent&, const PeerLqaEvent&) noexcept = default;
};

struct ConfigChange
{
    Revision active_revision{};
    Revision saved_revision{};
    LossPolicy active_policy{LossPolicy::unconfigured};
    LossPolicy saved_policy{LossPolicy::unconfigured};
    PersistencePhase persistence{PersistencePhase::clean};
    friend constexpr bool operator==(const ConfigChange&, const ConfigChange&) noexcept = default;
};

struct Health
{
    HealthSeverity severity{HealthSeverity::info};
    Status status{Status::ok};
    Inhibit inhibit{Inhibit::none};
    Reason diagnostic{};
    friend constexpr bool operator==(const Health&, const Health&) noexcept = default;
};

struct Gap
{
    std::uint64_t first_missing{};
    std::uint64_t last_missing{};
    GapReason reason{GapReason::ring_overwrite};
    friend constexpr bool operator==(const Gap&, const Gap&) noexcept = default;
};

using EventBody = std::variant<Gap, Reception, AmdReceived, LinkTransition, LocalQualityEvent, PeerLqaEvent, ConfigChange, Health>;

// One complete event. Its identity is (device, boot, sequence); the device
// identity travels with the provider, not with each record.
// How this event reached the PC provider. It is delivery information held by
// the provider and is never part of the ALE1 wire format; the station and an
// embedded endpoint neither set nor read it. It is separate from
// EventMeta::source, which says where the received signal came from.
//
// live: the event was produced after this provider's present attachment to
// the station began. The station pushed it, or the provider read it back and
// the station's own event numbering proves it: its sequence is at or past the
// station's next-event number in the first Snapshot of the attachment, on the
// same boot. When it arrived at the PC is never the proof. Every event of a
// local provider's own running engine is live.
// recovered: everything else the provider read from the station's retained
// history: what was there before the attachment began, after a connect or a
// reconnect, and anything whose place cannot be proven.
//
// The provider classifies an event once, when it first takes it in, and the
// answer stays the same for that (device, boot, sequence) for every reader
// and every later read. Only live events may feed automatic reporting.
// Recovered events are for display, history and deduplication. The default
// is recovered, so an event nobody classified is never reported as new.
// History, logs, report policy and HFLINK posting are PC work throughout.
enum class EventDelivery : std::uint8_t
{
    live = 0,
    recovered = 1
};

struct StationEvent
{
    EventMeta meta{};
    EventDelivery delivery{EventDelivery::recovered};
    EventBody body{};
    friend constexpr bool operator==(const StationEvent&, const StationEvent&) noexcept = default;
};

// --- The radio an embedded modem drives (ALE1 1.1) -------------------------
//
// An embedded modem owns its radio. It publishes a catalog of the radios its
// firmware can drive, keeps one saved setup, and reports what it bound. The
// PC shows these records and sends a setup back; it holds no radio list of
// its own for a modem. A station on this PC has no such records: its radio
// belongs to the PC's radio module.

// The model number that means "the modem picks by USB identity", among the
// catalog entries marked usb_auto. Every other number is the catalog's own
// and is never reused for another radio.
inline constexpr std::uint16_t radio_model_automatic = 0U;
// The control protocols this version has a name for. A catalog may list
// another number; it is carried and shown as that number.
inline constexpr std::uint8_t radio_protocol_icom_civ = 1U;
inline constexpr std::uint8_t radio_protocol_yaesu_cat = 2U;
// Bits of RadioModel::stop_bits. A setup's stop_bits is the count, 1 or 2.
inline constexpr std::uint8_t radio_stop_bits_one = 1U << 0U;
inline constexpr std::uint8_t radio_stop_bits_two = 1U << 1U;
// Bit numbers of RadioModel::ptt_methods and RadioModel::audio_paths. A
// setup's ptt and audio_path are the bit number. A catalog may set bits this
// version has no name for.
inline constexpr std::uint8_t radio_ptt_cat = 0U;
inline constexpr std::uint8_t radio_audio_own_usb = 0U;
inline constexpr std::uint8_t radio_audio_data_jack = 1U;
inline constexpr std::uint8_t radio_audio_mic_jack = 2U;
inline constexpr std::uint8_t min_civ_address = 0x01U;
inline constexpr std::uint8_t max_civ_address = 0xDFU;
// FieldError field IDs of a refused radio setup.
inline constexpr std::uint16_t field_radio_model = 27U;
inline constexpr std::uint16_t field_radio_baud = 28U;
inline constexpr std::uint16_t field_radio_stop_bits = 29U;
inline constexpr std::uint16_t field_radio_ptt = 30U;
inline constexpr std::uint16_t field_radio_civ_address = 31U;
inline constexpr std::uint16_t field_radio_tuner = 32U;
inline constexpr std::uint16_t field_radio_audio_path = 33U;

// One radio the modem's firmware can drive, and what may be chosen for it.
struct RadioModel
{
    std::uint16_t model{};
    BoundedText<max_radio_name_bytes> name{};
    std::uint8_t protocol{};
    BoundedList<std::uint32_t, max_radio_bauds> bauds{};
    std::uint32_t default_baud{};
    std::uint8_t stop_bits{};                  // radio_stop_bits_one | radio_stop_bits_two
    std::uint8_t default_stop_bits{};          // 1 or 2
    std::uint8_t ptt_methods{};                // Bit n set: a setup may name PTT method n.
    std::optional<std::uint8_t> civ_address{}; // The default bus address; absent for a radio without one.
    bool tuner{};                              // The station may switch this radio's antenna tuner.
    std::uint8_t audio_paths{};                // Bit n set: a setup may name audio path n.
    bool usb_auto{};                           // The modem recognises it by USB identity alone.
    friend constexpr bool operator==(const RadioModel&, const RadioModel&) noexcept = default;
};

// The setup in force on the modem: a catalog model with its choices, or
// automatic, where every other field is zero and there is no address.
struct RadioSetup
{
    std::uint16_t model{radio_model_automatic};
    std::uint32_t baud{};
    std::uint8_t stop_bits{}; // 1 or 2
    std::uint8_t ptt{};
    std::optional<std::uint8_t> civ_address{}; // 0x01..0xDF, for a CI-V radio only.
    bool use_tuner{};
    std::uint8_t audio_path{};
    friend constexpr bool operator==(const RadioSetup&, const RadioSetup&) noexcept = default;
};

// The setup the modem has saved. The revision starts at 1 and grows with
// every applied setup. A modem with no record runs automatic.
struct RadioRecord
{
    Revision revision{};
    RadioSetup setup{};
    friend constexpr bool operator==(const RadioRecord&, const RadioRecord&) noexcept = default;
};

enum class RadioBindingState : std::uint8_t
{
    none = 0,    // No radio, and nothing to wait for.
    waiting = 1, // No device the setup accepts is attached.
    bound = 2,
    refused = 3 // A device the setup accepts is attached and could not be used.
};

// The bound radio's control state, in the modem's numbering.
enum class RadioControlState : std::uint8_t
{
    disabled = 0,
    disconnected = 1,
    preparing = 2,
    transmitting = 3,
    restoring = 4,
    receive = 5,
    fault = 6,
    unknown = 7
};

// What the modem did with the setup. A saved setup is a request; this is the
// result, and the two are never shown as one.
struct RadioBinding
{
    RadioBindingState state{RadioBindingState::none};
    std::uint16_t model{}; // The model bound or refused.
    std::uint16_t usb_vid{};
    std::uint16_t usb_pid{};
    std::uint8_t port{}; // The control port's serial index on the modem.
    RadioControlState radio_state{RadioControlState::disconnected};
    BoundedText<max_radio_reason_bytes> reason{}; // Why it is waiting or refused; empty when bound.
    friend constexpr bool operator==(const RadioBinding&, const RadioBinding&) noexcept = default;
};

// The completed body of read_radio.
struct RadioInfo
{
    BoundedList<RadioModel, max_radio_models> catalog{};
    std::optional<RadioRecord> saved{}; // Absent: nothing saved, the modem runs automatic.
    RadioBinding binding{};
    bool apply_available{};               // Whether apply_radio would be admitted now.
    Inhibit apply_inhibit{Inhibit::none}; // None exactly when available.
    friend constexpr bool operator==(const RadioInfo&, const RadioInfo&) noexcept = default;
};

[[nodiscard]] constexpr const RadioModel* find_radio_model(std::span<const RadioModel> catalog, std::uint16_t model) noexcept
{
    for (const auto& entry : catalog)
    {
        if (entry.model == model)
        {
            return &entry;
        }
    }
    return nullptr;
}

// Whether a setup for this model carries a CI-V address. A model of a
// protocol this version has no name for takes one when its catalog entry
// gives a default.
[[nodiscard]] constexpr bool radio_takes_civ_address(const RadioModel& model) noexcept
{
    return model.protocol == radio_protocol_icom_civ || model.civ_address.has_value();
}

[[nodiscard]] constexpr bool radio_bit_offered(std::uint8_t bits, std::uint8_t bit) noexcept
{
    return bit < 8U && (bits & static_cast<std::uint8_t>(1U << bit)) != 0U;
}

[[nodiscard]] constexpr bool radio_stop_bits_offered(const RadioModel& model, std::uint8_t stop_bits) noexcept
{
    return (stop_bits == 1U && (model.stop_bits & radio_stop_bits_one) != 0U) || (stop_bits == 2U && (model.stop_bits & radio_stop_bits_two) != 0U);
}

// The rules a modem applies to a setup before it saves one (ALE1 1.1), with
// its field IDs and statuses, so the same setups are turned down on the PC,
// with the same fields named, before anything is sent. Empty: the setup is valid for
// this catalog.
[[nodiscard]] constexpr BoundedList<FieldError, max_field_errors> check_radio_setup(const RadioSetup& setup, std::span<const RadioModel> catalog) noexcept
{
    BoundedList<FieldError, max_field_errors> errors{};
    const auto add = [&errors](std::uint16_t field, Status status) noexcept
    { static_cast<void>(errors.push_back(FieldError{.field = field, .element = std::nullopt, .member = std::nullopt, .status = status})); };
    if (setup.model == radio_model_automatic)
    {
        if (setup.baud != 0U || setup.stop_bits != 0U || setup.ptt != 0U || setup.civ_address.has_value() || setup.use_tuner || setup.audio_path != 0U)
        {
            add(field_radio_model, Status::invalid);
        }
        return errors;
    }
    const RadioModel* const model = find_radio_model(catalog, setup.model);
    if (model == nullptr)
    {
        add(field_radio_model, Status::unsupported);
        return errors;
    }
    const auto bauds = model->bauds.values();
    if (setup.baud == 0U || std::ranges::find(bauds, setup.baud) == bauds.end())
    {
        add(field_radio_baud, Status::invalid);
    }
    if (!radio_stop_bits_offered(*model, setup.stop_bits))
    {
        add(field_radio_stop_bits, Status::invalid);
    }
    if (!radio_bit_offered(model->ptt_methods, setup.ptt))
    {
        add(field_radio_ptt, Status::unsupported);
    }
    const bool takes_address = radio_takes_civ_address(*model);
    const bool address_in_range = setup.civ_address && *setup.civ_address >= min_civ_address && *setup.civ_address <= max_civ_address;
    if (takes_address ? !address_in_range : setup.civ_address.has_value())
    {
        add(field_radio_civ_address, Status::invalid);
    }
    if (setup.use_tuner && !model->tuner)
    {
        add(field_radio_tuner, Status::unsupported);
    }
    if (!radio_bit_offered(model->audio_paths, setup.audio_path))
    {
        add(field_radio_audio_path, Status::unsupported);
    }
    return errors;
}

// --- Requests and results --------------------------------------------------

// A caller's command, borrowed for the length of one submit call. Fields an
// operation does not use keep their defaults. The provider copies what it
// admits into a StationRequest before it returns and keeps nothing borrowed.
struct StationRequestView
{
    std::uint64_t correlation{}; // Nonzero, unique for a provider lifetime, never reused.
    Operation operation{};
    Binding binding{}; // From the same snapshot as scope.
    Scope scope{};
    SettingsSelector settings_selector{SettingsSelector::active}; // read_settings
    ApplyMode apply_mode{ApplyMode::volatile_only};               // apply_settings
    ScanAction scan_action{ScanAction::start};                    // scan
    SoundKind sound_kind{SoundKind::twas};                        // sound
    bool enabled{};                                               // set_receive_enabled, set_transmit_enabled
    bool directed_lqa{};                                          // call
    std::string_view peer{};                                      // call, call_with_message, send_linked_message
    std::string_view text{};                                      // call_with_message, send_linked_message
    const Settings* candidate{};                                  // validate_settings, apply_settings
    const RadioSetup* radio{};                                    // apply_radio
};

// The owned copy of an admitted command.
struct StationRequest
{
    std::uint64_t correlation{};
    Operation operation{};
    Binding binding{};
    Scope scope{};
    SettingsSelector settings_selector{SettingsSelector::active};
    ApplyMode apply_mode{ApplyMode::volatile_only};
    ScanAction scan_action{ScanAction::start};
    SoundKind sound_kind{SoundKind::twas};
    bool enabled{};
    bool directed_lqa{};
    Address peer{};
    AmdText text{};
    std::optional<Settings> candidate{};
    std::optional<RadioSetup> radio{};
    friend constexpr bool operator==(const StationRequest&, const StationRequest&) noexcept = default;
};

// The commands a controller may submit through a station provider. Session,
// time, snapshot and event traffic are the provider's own business and are
// reached through its other calls.
[[nodiscard]] constexpr bool is_station_command(Operation operation) noexcept
{
    // The settings operations 0010..0013, the station operations 0020..0029 and
    // the two radio operations of ALE1 1.1, each by its own ID: a number between
    // or after them is not a command this contract has.
    const auto id = static_cast<std::uint16_t>(operation);
    return (id >= 0x0010U && id <= 0x0013U) || (id >= 0x0020U && id <= 0x0029U) || operation == Operation::read_radio || operation == Operation::apply_radio;
}

// The three queues a request can be admitted to (section 3). Cleanup has its
// own places so that Stop ALE and Disable TX are never crowded out.
enum class AdmissionClass : std::uint8_t
{
    control,
    cleanup,
    ordinary
};

[[nodiscard]] constexpr AdmissionClass admission_class(Operation operation, bool enabled) noexcept
{
    if (operation == Operation::stop_ale || (operation == Operation::set_transmit_enabled && !enabled))
    {
        return AdmissionClass::cleanup;
    }
    // Control is 0001..0006, 0010, 0011, 0030 and 0040; every other request mutates.
    const auto id = static_cast<std::uint16_t>(operation);
    const bool control = (id >= 0x0001U && id <= 0x0006U) || operation == Operation::read_settings || operation == Operation::validate_settings || operation == Operation::read_events ||
                         operation == Operation::read_radio;
    return control ? AdmissionClass::control : AdmissionClass::ordinary;
}

// Copies a borrowed command into owned storage. Only the shape is checked
// here: a usable correlation and binding, a station command, text that fits, a
// candidate where one is required and a radio setup where one is required.
// Addresses, AMD characters, settings content and the radio setup's values are
// judged by the station. On any status but ok the destination
// is unchanged.
[[nodiscard]] constexpr Status copy_request(const StationRequestView& view, StationRequest& destination) noexcept
{
    if (view.correlation == 0U || view.binding == 0U)
    {
        return Status::invalid;
    }
    if (!is_station_command(view.operation))
    {
        return Status::unsupported;
    }
    const bool takes_candidate = view.operation == Operation::validate_settings || view.operation == Operation::apply_settings;
    if (takes_candidate != (view.candidate != nullptr))
    {
        return Status::invalid;
    }
    const bool takes_radio = view.operation == Operation::apply_radio;
    if (takes_radio != (view.radio != nullptr))
    {
        return Status::invalid;
    }
    if (view.peer.size() > max_address_bytes || view.text.size() > max_amd_bytes)
    {
        return Status::limit;
    }
    StationRequest copy{};
    copy.correlation = view.correlation;
    copy.binding = view.binding;
    copy.operation = view.operation;
    copy.scope = view.scope;
    copy.settings_selector = view.settings_selector;
    copy.apply_mode = view.apply_mode;
    copy.scan_action = view.scan_action;
    copy.sound_kind = view.sound_kind;
    copy.enabled = view.enabled;
    copy.directed_lqa = view.directed_lqa;
    static_cast<void>(copy.peer.assign(view.peer));
    static_cast<void>(copy.text.assign(view.text));
    if (takes_candidate)
    {
        copy.candidate = *view.candidate;
    }
    if (takes_radio)
    {
        copy.radio = *view.radio;
    }
    destination = copy;
    return Status::ok;
}

// Who produced a result. A provider that loses its connection may report a
// transport failure of its own; that is never presented as the station's word.
enum class ResultOrigin : std::uint8_t
{
    station = 0,
    provider = 1
};

// One result for one admitted command. An accepted result says the station
// took the command; exactly one terminal result follows it. Only a completed
// read_settings carries a settings record, and only a completed read_radio
// carries the radio information.
struct StationCommandResult
{
    std::uint64_t correlation{};
    Operation operation{};
    Binding binding{}; // The binding the command was admitted under.
    ResultOrigin origin{ResultOrigin::station};
    Outcome outcome{};
    std::optional<SettingsRecord> settings{};
    std::optional<RadioInfo> radio{};
    friend constexpr bool operator==(const StationCommandResult&, const StationCommandResult&) noexcept = default;
};

[[nodiscard]] constexpr bool is_terminal(Phase phase) noexcept
{
    return phase != Phase::accepted;
}

// --- Provider call results -------------------------------------------------

// Local admission only. Accepted means the provider owns a copy and has
// reserved the results; it does not mean the station has taken the command.
enum class SubmitStatus : std::uint8_t
{
    accepted = 0,
    busy = 1,
    invalid = 2,
    unsupported = 3,
    stale = 4,
    unavailable = 5
};

struct ResultCount
{
    std::size_t written{};
    bool more_pending{};
};

enum class SnapshotStatus : std::uint8_t
{
    current = 0,
    unchanged = 1,
    stale = 2,
    unavailable = 3
};

// The caller's snapshot is written for current and stale and left alone for
// unchanged and unavailable.
struct SnapshotCopy
{
    SnapshotStatus status{SnapshotStatus::unavailable};
    Revision revision{}; // The provider's revision; see Snapshot::revision.
    Binding binding{};
};

// A reader's own place in one producer's events. A fresh cursor (sequence
// zero) asks for the oldest retained event. Reading never consumes events.
struct EventCursor
{
    DeviceId device{};
    Token boot{};
    std::uint64_t next_sequence{};
    friend constexpr bool operator==(const EventCursor&, const EventCursor&) noexcept = default;
};

enum class EventBatchStatus : std::uint8_t
{
    ok = 0,
    reset_required = 1,
    unavailable = 2
};

struct EventBatch
{
    EventBatchStatus status{EventBatchStatus::unavailable};
    std::size_t written{};
    EventCursor next_cursor{};
    std::uint64_t lost_before_first{};
    bool more_pending{};
};

enum class DetachStatus : std::uint8_t
{
    started = 0,
    already_detaching = 1,
    detached = 2,
    failed = 3
};

enum class LifecyclePhase : std::uint8_t
{
    connecting = 0,
    connected = 1,
    detaching = 2,
    detached = 3,
    faulted = 4
};

// What became of the station when its provider detached. A local provider
// stops its own station and reports stopped. A remote provider reports what
// the modem's loss policy left running, or unknown when it could not learn it.
enum class StationDisposition : std::uint8_t
{
    attached = 0,
    stopped = 1,
    continuing = 2,
    unknown = 3
};

struct ProviderLifecycle
{
    LifecyclePhase phase{LifecyclePhase::connecting};
    bool drained{}; // True once the provider holds no work, callback or buffer of its caller.
    StationDisposition disposition{StationDisposition::attached};
    Reason diagnostic{};
    friend constexpr bool operator==(const ProviderLifecycle&, const ProviderLifecycle&) noexcept = default;
};

} // namespace modem_app::station
