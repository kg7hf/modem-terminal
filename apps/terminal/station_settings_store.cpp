/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_settings_store.hpp"

#include "answer_policy_store.hpp"
#include "platform/file_io.hpp"
#include "shared/ale/station_profile.hpp"
#include "shared/station/settings_validator.hpp"
#include "shared/station/station_profile_store.hpp"
#include "tx_permission_store.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace modem_app::terminal
{
namespace
{
using CoreStatus = ::modem::common::Status;
using CoreCode = ::modem::common::StatusCode;
template <typename T> using CoreResult = ::modem::common::Result<T>;

constexpr std::string_view format_header = "modem-terminal station-settings v1";
constexpr std::size_t maximum_file_bytes = 64U * 1024U;
constexpr auto shutdown_wait = std::chrono::milliseconds{250};
static_assert(1024U + station::max_channels * (station::max_id_bytes + station::max_name_bytes + 64U) +
                  station::max_groups * (station::max_id_bytes + station::max_name_bytes + 64U + station::max_group_members * 4U) <
              maximum_file_bytes);

CoreStatus invalid() noexcept
{
    return {CoreCode::invalid_configuration, "Invalid complete station settings record"};
}

ModuleStatus module_status(CoreStatus status) noexcept
{
    switch (status.code)
    {
    case CoreCode::ok:
        return ModuleStatus::ok;
    case CoreCode::invalid_argument:
    case CoreCode::invalid_configuration:
    case CoreCode::buffer_too_small:
        return ModuleStatus::invalid;
    case CoreCode::unavailable:
        return ModuleStatus::unavailable;
    case CoreCode::busy:
        return ModuleStatus::busy;
    default:
        return ModuleStatus::failed;
    }
}

CoreResult<bool> present(const std::filesystem::path& path)
{
    if (path.empty())
    {
        return false;
    }
    std::error_code error;
    const bool found = std::filesystem::exists(path, error);
    if (error)
    {
        return CoreStatus{CoreCode::io_error, "Cannot inspect station settings path"};
    }
    return found;
}

template <typename Integer> bool integer(std::string_view text, Integer& value) noexcept
{
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return !text.empty() && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

bool boolean(std::string_view text, bool& value) noexcept
{
    if (text != "0" && text != "1")
    {
        return false;
    }
    value = text == "1";
    return true;
}

template <typename Integer> bool optional_integer(std::string_view text, std::optional<Integer>& value) noexcept
{
    if (text == "-")
    {
        value.reset();
        return true;
    }
    Integer number{};
    if (!integer(text, number))
    {
        return false;
    }
    value = number;
    return true;
}

// Fixed-field, ordered text records. Valid station names/IDs cannot contain
// control characters, so tabs/newlines need no escaping. Counts are bounded
// before loops and the complete file is capped before parsing.
class Reader
{
public:
    explicit Reader(std::string_view text) noexcept : mText{text} {}
    std::optional<std::string_view> line() noexcept
    {
        const auto end = mText.find('\n');
        if (end == std::string_view::npos)
        {
            return std::nullopt;
        }
        auto value = mText.substr(0U, end);
        mText.remove_prefix(end + 1U);
        if (!value.empty() && value.back() == '\r')
        {
            value.remove_suffix(1U);
        }
        return value;
    }
    std::optional<std::size_t> fields(std::string_view key, std::span<std::string_view> values) noexcept
    {
        const auto next = line();
        if (!next)
        {
            return std::nullopt;
        }
        auto text = *next;
        const auto separator = text.find('\t');
        if (separator == std::string_view::npos || text.substr(0U, separator) != key)
        {
            return std::nullopt;
        }
        text.remove_prefix(separator + 1U);
        std::size_t count{};
        for (;;)
        {
            if (count == values.size())
            {
                return std::nullopt;
            }
            const auto end = text.find('\t');
            values[count++] = text.substr(0U, end);
            if (end == std::string_view::npos)
            {
                return count;
            }
            text.remove_prefix(end + 1U);
        }
    }
    bool count(std::string_view key, std::size_t maximum, std::size_t& value) noexcept
    {
        std::array<std::string_view, 1U> fields{};
        return this->fields(key, fields) == 1U && integer(fields[0], value) && value <= maximum;
    }
    bool empty() const noexcept { return mText.empty(); }

private:
    std::string_view mText;
};

bool parse_identity(Reader& reader, station::SettingsRecord& record) noexcept
{
    std::array<std::string_view, 5U> values{};
    if (reader.fields("identity", values) != values.size())
    {
        return false;
    }
    return integer(values[0], record.revision) && record.revision != 0U && integer(values[1], record.settings.schema) && record.settings.profile_id.assign(values[2]) &&
           record.settings.profile_name.assign(values[3]) && record.settings.own.assign(values[4]);
}

// A schema 1 record has seven policy values. Schema 2 appends the link
// inactivity timeout; a file written before the setting existed has no such
// value and its record keeps the default. The count must match the schema the
// identity line gave, so a cut or padded line is refused, not guessed.
bool parse_policy(Reader& reader, station::Settings& settings) noexcept
{
    constexpr std::size_t earlier_values = 7U;
    std::array<std::string_view, earlier_values + 1U> values{};
    const bool with_timeout = settings.schema >= station::settings_schema;
    if (reader.fields("policy", values) != (with_timeout ? values.size() : earlier_values))
    {
        return false;
    }
    if (with_timeout && !integer(values[earlier_values], settings.link_timeout_seconds))
    {
        return false;
    }
    std::uint8_t policy{};
    if (!integer(values[0], settings.sounding_seconds) || !integer(values[1], settings.call_scan_seconds) || !boolean(values[2], settings.tx_preference) || !boolean(values[3], settings.auto_answer) ||
        !integer(values[4], policy))
    {
        return false;
    }
    settings.loss_policy = static_cast<station::LossPolicy>(policy);
    return optional_integer(values[5], settings.parked_tx_hz) && optional_integer(values[6], settings.selected_group);
}

bool parse_channels(Reader& reader, station::Settings& settings) noexcept
{
    std::size_t count{};
    if (!reader.count("channels", station::max_channels, count))
    {
        return false;
    }
    for (std::size_t index = 0U; index < count; ++index)
    {
        std::array<std::string_view, 4U> values{};
        station::Channel channel{};
        if (reader.fields("channel", values) != values.size() || !channel.id.assign(values[0]) || !channel.name.assign(values[1]) || !integer(values[2], channel.frequency_hz) ||
            !boolean(values[3], channel.tx_allowed) || !settings.channels.push_back(channel))
        {
            return false;
        }
    }
    return true;
}

bool parse_group(Reader& reader, station::Group& group) noexcept
{
    std::array<std::string_view, 6U + station::max_group_members> values{};
    const auto count = reader.fields("group", values);
    std::size_t members{};
    if (!count || *count < 6U || !integer(values[5], members) || members > station::max_group_members || *count != members + 6U)
    {
        return false;
    }
    if (!group.id.assign(values[0]) || !group.name.assign(values[1]) || !integer(values[2], group.dwell_ms) || !boolean(values[3], group.tx_allowed) || !boolean(values[4], group.sounding_allowed))
    {
        return false;
    }
    for (std::size_t index = 0U; index < members; ++index)
    {
        std::uint8_t member{};
        if (!integer(values[index + 6U], member) || !group.channel_indices.push_back(member))
        {
            return false;
        }
    }
    return true;
}

bool parse_groups(Reader& reader, station::Settings& settings) noexcept
{
    std::size_t count{};
    if (!reader.count("groups", station::max_groups, count))
    {
        return false;
    }
    for (std::size_t index = 0U; index < count; ++index)
    {
        station::Group group{};
        if (!parse_group(reader, group) || !settings.groups.push_back(group))
        {
            return false;
        }
    }
    return true;
}

CoreResult<station::SettingsRecord> load_record(const std::filesystem::path& path)
{
    std::vector<char> buffer(maximum_file_bytes);
    const auto read = read_text_file(path, buffer);
    if (!read)
    {
        return read.error();
    }
    Reader reader{{buffer.data(), read.value()}};
    station::SettingsRecord record{};
    if (reader.line() != format_header || !parse_identity(reader, record) || !parse_policy(reader, record.settings) || !parse_channels(reader, record.settings) ||
        !parse_groups(reader, record.settings) || !reader.empty() || !station::validate_settings(record.settings).ok())
    {
        return invalid();
    }
    return record;
}

void field(std::string& text, std::string_view value)
{
    text.push_back('\t');
    text.append(value);
}

template <typename Integer> void number(std::string& text, Integer value)
{
    field(text, std::to_string(value));
}

template <typename Integer> void optional_number(std::string& text, const std::optional<Integer>& value)
{
    if (value)
    {
        number(text, *value);
    }
    else
    {
        field(text, "-");
    }
}

std::string serialize(const station::SettingsRecord& record)
{
    std::string text;
    text.reserve(maximum_file_bytes);
    text.append(format_header);
    text.append("\nidentity");
    number(text, record.revision);
    const auto& settings = record.settings;
    number(text, settings.schema);
    field(text, settings.profile_id.view());
    field(text, settings.profile_name.view());
    field(text, settings.own.view());
    text.append("\npolicy");
    number(text, settings.sounding_seconds);
    number(text, settings.call_scan_seconds);
    number(text, settings.tx_preference);
    number(text, settings.auto_answer);
    number(text, static_cast<std::uint8_t>(settings.loss_policy));
    optional_number(text, settings.parked_tx_hz);
    optional_number(text, settings.selected_group);
    if (settings.schema >= station::settings_schema)
    {
        number(text, settings.link_timeout_seconds);
    }
    text.append("\nchannels");
    number(text, settings.channels.size());
    for (const auto& channel : settings.channels.values())
    {
        text.append("\nchannel");
        field(text, channel.id.view());
        field(text, channel.name.view());
        number(text, channel.frequency_hz);
        number(text, channel.tx_allowed);
    }
    text.append("\ngroups");
    number(text, settings.groups.size());
    for (const auto& group : settings.groups.values())
    {
        text.append("\ngroup");
        field(text, group.id.view());
        field(text, group.name.view());
        number(text, group.dwell_ms);
        number(text, group.tx_allowed);
        number(text, group.sounding_allowed);
        number(text, group.channel_indices.size());
        for (const auto member : group.channel_indices.values())
        {
            number(text, member);
        }
    }
    text.push_back('\n');
    return text;
}

CoreStatus commit_record(const std::filesystem::path& path, const station::SettingsRecord& record)
{
    if (path.empty())
    {
        return {CoreCode::unavailable, "No station settings destination"};
    }
    if (record.revision == 0U || !station::validate_settings(record.settings).ok())
    {
        return invalid();
    }
    const auto text = serialize(record);
    if (text.size() > maximum_file_bytes)
    {
        return invalid();
    }
    std::error_code error;
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), error);
    }
    if (error)
    {
        return {CoreCode::io_error, "Cannot create station settings directory"};
    }
    return write_text_file_atomic(path, text);
}

CoreStatus migrate_channels(const AleStationProfile& profile, station::Settings& settings)
{
    for (const auto& channel : profile.channels)
    {
        station::Channel copied{};
        if (!channel.receive_permitted || !copied.id.assign(channel.id) || !copied.name.assign(channel.name))
        {
            return invalid();
        }
        copied.frequency_hz = channel.frequency_hz;
        copied.tx_allowed = channel.transmit_permitted;
        if (!settings.channels.push_back(copied))
        {
            return invalid();
        }
    }
    return CoreStatus::success();
}

CoreStatus migrate_groups(const AleStationProfile& profile, station::Settings& settings)
{
    for (const auto& list : profile.scan_lists)
    {
        station::Group copied{};
        if (!copied.id.assign(list.id) || !copied.name.assign(list.name))
        {
            return invalid();
        }
        copied.dwell_ms = list.dwell_ms;
        const auto policy = list.group_policy.value_or(AleScanListPolicy{true, true});
        copied.tx_allowed = policy.transmit_permitted;
        copied.sounding_allowed = policy.sounding_permitted;
        for (const auto& id : list.channel_ids)
        {
            const auto found = std::ranges::find(profile.channels, id, &AleChannelProfile::id);
            if (found == profile.channels.end() || !copied.channel_indices.push_back(static_cast<std::uint8_t>(found - profile.channels.begin())))
            {
                return invalid();
            }
        }
        if (!settings.groups.push_back(copied))
        {
            return invalid();
        }
    }
    if (!profile.selected_scan_list_id.empty())
    {
        const auto found = std::ranges::find(profile.scan_lists, profile.selected_scan_list_id, &AleScanListProfile::id);
        if (found == profile.scan_lists.end())
        {
            return invalid();
        }
        settings.selected_group = static_cast<std::uint8_t>(found - profile.scan_lists.begin());
    }
    if (profile.radio_policy)
    {
        settings.parked_tx_hz = profile.radio_policy->parked_vfo_b_hz;
    }
    return CoreStatus::success();
}

template <typename Value, typename Load> CoreResult<std::optional<Value>> load_optional(const std::filesystem::path& path, Load load)
{
    const auto found = present(path);
    if (!found)
    {
        return found.error();
    }
    if (!found.value())
    {
        return std::optional<Value>{};
    }
    auto loaded = load(path);
    if (!loaded)
    {
        return loaded.error();
    }
    return std::optional<Value>{std::move(loaded.value())};
}

CoreResult<std::optional<station::SettingsRecord>> migrated_record(const std::optional<StationDraft>& identity, const std::optional<AleStationProfile>& plan, const AnswerPolicyDraft& answer,
                                                                   const TxPermissionDraft& tx, bool& incomplete_preferences)
{
    if (!identity && !plan)
    {
        // No valid station can carry these remembered choices yet. Do not hide
        // a saved OFF selection behind the provider's first-use ON defaults.
        if (!tx.enabled || !answer.auto_answer)
        {
            incomplete_preferences = true; // Valid choices; no identity exists to carry a complete record.
            return invalid();
        }
        return std::optional<station::SettingsRecord>{};
    }
    station::SettingsRecord record{.revision = 1U, .settings = {}};
    auto& settings = record.settings;
    static_cast<void>(settings.profile_id.assign("standalone"));
    const auto name = identity ? std::string_view{identity->profile_name} : std::string_view{plan->name};
    const auto own = identity ? std::string_view{identity->own_address} : std::string_view{plan->own_address};
    if (!settings.profile_name.assign(name) || !settings.own.assign(own))
    {
        return invalid();
    }
    settings.sounding_seconds = identity ? identity->sounding_duration_s : plan->sounding_duration_s.value_or(::modem::m141::ale_default_sounding_duration_s);
    settings.call_scan_seconds = identity ? identity->call_scan_duration_s : plan->call_scan_duration_s.value_or(::modem::m141::ale_default_call_scan_duration_s);
    settings.auto_answer = answer.auto_answer;
    settings.tx_preference = tx.enabled;
    settings.loss_policy = station::LossPolicy::unconfigured;
    if (plan)
    {
        const auto channels = migrate_channels(*plan, settings);
        const auto groups = channels.is_ok() ? migrate_groups(*plan, settings) : channels;
        if (!groups.is_ok())
        {
            return groups;
        }
    }
    if (!station::validate_settings(settings).ok())
    {
        return invalid();
    }
    return std::optional<station::SettingsRecord>{record};
}

CoreResult<std::optional<station::SettingsRecord>> migrate(const PcStationSettingsPaths& paths, bool& incomplete_preferences)
{
    const auto identity = load_optional<StationDraft>(paths.legacy_station, load_station_draft);
    if (!identity)
    {
        return identity.error();
    }
    const auto plan = load_optional<AleStationProfile>(paths.legacy_plan, load_ale_station_profile);
    if (!plan)
    {
        return plan.error();
    }
    const auto answer = load_answer_policy(paths.legacy_answer);
    const auto tx = load_tx_permission(paths.legacy_tx);
    if (!answer || !tx)
    {
        return !answer ? answer.error() : tx.error();
    }
    return migrated_record(identity.value(), plan.value(), answer.value(), tx.value(), incomplete_preferences);
}

CoreResult<std::optional<station::SettingsRecord>> load_settings(const PcStationSettingsPaths& paths, bool& incomplete_preferences)
{
    const auto authoritative = present(paths.record);
    if (!authoritative)
    {
        return authoritative.error();
    }
    if (!authoritative.value())
    {
        return migrate(paths, incomplete_preferences);
    }
    const auto loaded = load_record(paths.record);
    if (!loaded)
    {
        return loaded.error(); // An existing record never falls back to older files.
    }
    return std::optional<station::SettingsRecord>{loaded.value()};
}

} // namespace

// One producer (the station owner) and one disk worker. Phase publication
// transfers ownership of slot; neither side waits for the other to copy it.
// The wake counter prevents a notification arriving just before wait from
// being lost. This is one private job slot, not a general task/message queue.
struct PcStationSettingsStore::State
{
    enum class Phase : std::uint8_t
    {
        idle,
        queued,
        working,
        completed
    };
    explicit State(PcStationSettingsPaths selected) : paths{std::move(selected)} {}
    const PcStationSettingsPaths paths;
    std::atomic<Phase> phase{Phase::idle};
    std::atomic<std::uint64_t> wake{};
    std::atomic<bool> stopping{};
    StationSettingsJob slot{};
    bool incomplete_preferences{}; // Published with the job phase; consumed by its one owner.

    void notify() noexcept
    {
        wake.fetch_add(1U, std::memory_order_release);
        wake.notify_one();
    }
};

PcStationSettingsStore::PcStationSettingsStore(PcStationSettingsPaths paths) : mState{std::make_shared<State>(std::move(paths))}
{
    auto task = std::packaged_task<void()>{[state = mState] { run(state); }};
    mFinished = task.get_future();
    mWorker = std::thread{std::move(task)};
}

PcStationSettingsStore::~PcStationSettingsStore() noexcept
{
    mState->stopping.store(true, std::memory_order_release);
    mState->notify();
    if (mWorker.joinable())
    {
        if (mFinished.valid() && mFinished.wait_for(shutdown_wait) == std::future_status::ready)
        {
            mWorker.join();
        }
        else
        {
            mWorker.detach(); // Worker owns paths, request and result; no module pointer survives here.
        }
    }
}

ModuleStatus PcStationSettingsStore::admit(StationSettingsJob::Kind kind, const station::SettingsRecord* record) noexcept
{
    if (mState->stopping.load(std::memory_order_acquire))
    {
        return ModuleStatus::unavailable;
    }
    if (mState->phase.load(std::memory_order_acquire) != State::Phase::idle)
    {
        return ModuleStatus::busy;
    }
    mIncompleteLegacyPreferences = false;
    mState->incomplete_preferences = false;
    mState->slot = {.kind = kind, .status = ModuleStatus::failed, .record = record != nullptr ? std::optional{*record} : std::nullopt};
    mState->phase.store(State::Phase::queued, std::memory_order_release);
    mState->notify();
    return ModuleStatus::ok;
}

ModuleStatus PcStationSettingsStore::request_load() noexcept
{
    return admit(StationSettingsJob::Kind::load, nullptr);
}

ModuleStatus PcStationSettingsStore::request_commit(const station::SettingsRecord& record) noexcept
{
    if (mState->paths.record.empty())
    {
        return ModuleStatus::unavailable;
    }
    if (record.revision == 0U || !station::validate_settings(record.settings).ok())
    {
        return ModuleStatus::invalid;
    }
    return admit(StationSettingsJob::Kind::commit, &record);
}

ModuleResult<std::optional<StationSettingsJob>> PcStationSettingsStore::poll() noexcept
{
    if (mState->phase.load(std::memory_order_acquire) != State::Phase::completed)
    {
        return std::optional<StationSettingsJob>{};
    }
    auto completed = mState->slot;
    mIncompleteLegacyPreferences = completed.kind == StationSettingsJob::Kind::load && mState->incomplete_preferences;
    mState->incomplete_preferences = false;
    mState->slot = {};
    mState->phase.store(State::Phase::idle, std::memory_order_release);
    return std::optional<StationSettingsJob>{std::move(completed)};
}

void PcStationSettingsStore::run(const std::shared_ptr<State>& state)
{
    for (;;)
    {
        const auto notified = state->wake.load(std::memory_order_acquire);
        if (state->phase.load(std::memory_order_acquire) != State::Phase::queued)
        {
            if (state->stopping.load(std::memory_order_acquire))
            {
                return;
            }
            state->wake.wait(notified, std::memory_order_acquire);
            continue;
        }
        auto job = state->slot;
        state->phase.store(State::Phase::working, std::memory_order_release);
        if (job.kind == StationSettingsJob::Kind::load)
        {
            const auto loaded = load_settings(state->paths, state->incomplete_preferences);
            job.status = loaded ? ModuleStatus::ok : module_status(loaded.error());
            job.record = loaded ? loaded.value() : std::optional<station::SettingsRecord>{};
        }
        else
        {
            job.status = module_status(commit_record(state->paths.record, *job.record));
        }
        state->slot = std::move(job);
        state->phase.store(State::Phase::completed, std::memory_order_release);
        if (state->stopping.load(std::memory_order_acquire))
        {
            return;
        }
    }
}

} // namespace modem_app::terminal
