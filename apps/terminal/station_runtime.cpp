/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "station_runtime.hpp"
#include "station_phase_mapping.hpp"

#include "exchange_history_writer.hpp"
#include "framework/identity.hpp"
#include "modem/m141/modulation/ale_tx_render.hpp"
#include "reception_intake.hpp"
#include "shared/ale/station_profile.hpp"
#include "shared/station/settings_validator.hpp"
#include "shared/station/station_draft.hpp"
#include "station_event_adapter.hpp"
#include "station_host_services.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <expected>
#include <thread>
#include <utility>

// 50K view: the operator screen's side of the local ALE station. The station is
// a loaded module; this file carries the screen's requests to it and brings back
// what it says. No station rule lives here.
//
// Detailed view: a request becomes a station-role command with the scope the
// last snapshot carried (a scope the screen held is kept, so a stale choice is
// refused by the module). The module's snapshot becomes the screen's snapshot;
// the sentence that says why an action is unavailable is chosen here from the
// typed reason the module gives and the PC state (the plan, the Radio, the
// receive route), so the screen's words are the ones it has always had. The
// module's events become the saved exchange history through the adapter, on this
// runtime's own step. The plan the screen shows is the plan the module holds, read
// back whenever its settings revision changes.
//
// 5th-grade view: the person who carries notes between the operator and the
// radio desk. The notes are copied word for word; nothing is decided on the way.

namespace modem_app::terminal
{
namespace
{

constexpr const char* module_unavailable = "The ALE station module is not available.";
constexpr const char* stale_scope_text = "The station context changed. Review the current channel and retry.";
constexpr std::uint8_t unknown_index = 0xFFU; // Never a valid index: a record holds at most 32 channels and 16 groups.

static_assert(static_cast<std::size_t>(StationAction::count) == 13U);

StationPeerLqa panel_lqa(const station::PeerLqa& lqa)
{
    return {lqa.ber_code, lqa.sinad_db, lqa.multipath_ms};
}

ModuleStatus module_status(station::SubmitStatus value) noexcept
{
    switch (value)
    {
    case station::SubmitStatus::accepted:
        return ModuleStatus::ok;
    case station::SubmitStatus::busy:
        return ModuleStatus::busy;
    case station::SubmitStatus::invalid:
        return ModuleStatus::invalid;
    case station::SubmitStatus::stale:
        return ModuleStatus::stale;
    case station::SubmitStatus::unsupported:
    case station::SubmitStatus::unavailable:
        break;
    }
    return ModuleStatus::unavailable;
}

ModuleStatus module_status(station::Status value) noexcept
{
    switch (value)
    {
    case station::Status::ok:
        return ModuleStatus::ok;
    case station::Status::busy:
        return ModuleStatus::busy;
    case station::Status::invalid:
        return ModuleStatus::invalid;
    case station::Status::stale:
        return ModuleStatus::stale;
    case station::Status::unavailable:
    case station::Status::unsupported:
        return ModuleStatus::unavailable;
    default:
        break;
    }
    return ModuleStatus::failed;
}

// --- The operator's plan as the module's settings -------------------------------

// 50K view: turn the operator's channel plan into the module's settings record.
// Detailed view: ids and names are copied into the record's bounded text; a
// group's channel ids become indices into the channel list, and an id that names
// no channel becomes an index the validator rejects. A value that does not fit
// its field is refused here with the sentence the earlier profile validator used
// for it. Nothing is cut to fit.
// 5th-grade view: the plan is written on the module's own form, one box per
// letter, and a word too long for its box is sent back.
struct MappedPlan
{
    station::Settings settings{};
    const char* failure{};
};

constexpr const char* too_many_items = "Invalid or oversized ALE profile bindings or collections";
constexpr const char* channel_text_fault = "ALE channels require unique IDs and a positive representable frequency in Hz";
constexpr const char* group_text_fault = "ALE scan lists require unique IDs and bounded membership and dwell";
constexpr const char* identity_fault = "ALE profile needs a name and an individual address of 1-15 uppercase letters or digits";

std::uint8_t index_of_channel(const StationPlanDraft& draft, std::string_view id) noexcept
{
    const auto found = std::ranges::find(draft.channels, id, &StationChannel::id);
    return found == draft.channels.end() ? unknown_index : static_cast<std::uint8_t>(found - draft.channels.begin());
}

const char* map_channels(const StationPlanDraft& draft, station::Settings& settings) noexcept
{
    for (const auto& source : draft.channels)
    {
        station::Channel channel{};
        if (!channel.id.assign(source.id) || !channel.name.assign(source.name))
        {
            return channel_text_fault;
        }
        channel.frequency_hz = source.frequency_hz;
        channel.tx_allowed = source.transmit_allowed;
        if (!settings.channels.push_back(channel))
        {
            return too_many_items;
        }
    }
    return nullptr;
}

const char* map_groups(const StationPlanDraft& draft, station::Settings& settings) noexcept
{
    for (const auto& source : draft.groups)
    {
        station::Group group{};
        if (!group.id.assign(source.id) || !group.name.assign(source.name))
        {
            return group_text_fault;
        }
        for (const auto& channel_id : source.channel_ids)
        {
            if (!group.channel_indices.push_back(index_of_channel(draft, channel_id)))
            {
                return group_text_fault;
            }
        }
        group.dwell_ms = source.dwell_ms;
        group.tx_allowed = source.transmit_allowed;
        group.sounding_allowed = source.sounding_allowed;
        if (!settings.groups.push_back(group))
        {
            return too_many_items;
        }
    }
    return nullptr;
}

MappedPlan map_plan(const StationPlanDraft& draft, std::string_view own_address)
{
    MappedPlan mapped{};
    auto& settings = mapped.settings;
    static_cast<void>(settings.profile_id.assign("standalone"));
    static_cast<void>(settings.profile_name.assign("Standalone ALE station"));
    if (!settings.own.assign(own_address))
    {
        mapped.failure = identity_fault;
        return mapped;
    }
    if (const char* failure = map_channels(draft, settings); failure != nullptr)
    {
        mapped.failure = failure;
        return mapped;
    }
    if (const char* failure = map_groups(draft, settings); failure != nullptr)
    {
        mapped.failure = failure;
        return mapped;
    }
    if (!draft.selected_group_id.empty())
    {
        const auto found = std::ranges::find(draft.groups, draft.selected_group_id, &StationScanGroup::id);
        settings.selected_group = found == draft.groups.end() ? unknown_index : static_cast<std::uint8_t>(found - draft.groups.begin());
    }
    settings.parked_tx_hz = draft.parked_vfo_b_hz;
    return mapped;
}

// The plan the module holds, as the operator's draft.
StationPlanDraft draft_from_settings(const station::Settings& settings)
{
    StationPlanDraft plan{};
    const auto channels = settings.channels.values();
    for (const auto& channel : channels)
    {
        plan.channels.push_back({std::string{channel.id.view()}, std::string{channel.name.view()}, channel.frequency_hz, channel.tx_allowed});
    }
    for (const auto& group : settings.groups.values())
    {
        StationScanGroup out{};
        out.id = std::string{group.id.view()};
        out.name = std::string{group.name.view()};
        for (const auto member : group.channel_indices.values())
        {
            if (member < channels.size())
            {
                out.channel_ids.emplace_back(channels[member].id.view());
            }
        }
        out.dwell_ms = group.dwell_ms;
        out.transmit_allowed = group.tx_allowed;
        out.sounding_allowed = group.sounding_allowed;
        plan.groups.push_back(std::move(out));
    }
    if (settings.selected_group && *settings.selected_group < settings.groups.values().size())
    {
        plan.selected_group_id = std::string{settings.groups.values()[*settings.selected_group].id.view()};
    }
    plan.parked_vfo_b_hz = settings.parked_tx_hz;
    return plan;
}

// --- The saved plan file of an earlier version -----------------------------------

// A saved profile written by an earlier version: its plan as the operator's draft.
// A legacy scan list inherited the physical channel's TX policy for both calls and
// soundings; that configured eligibility is kept.
StationPlanDraft draft_from_profile(const AleStationProfile& profile)
{
    StationPlanDraft plan{};
    for (const auto& channel : profile.channels)
    {
        plan.channels.push_back({channel.id, channel.name, channel.frequency_hz, channel.transmit_permitted});
    }
    for (const auto& list : profile.scan_lists)
    {
        const auto policy = list.group_policy.value_or(AleScanListPolicy{true, true});
        plan.groups.push_back({list.id, list.name, list.channel_ids, list.dwell_ms, policy.transmit_permitted, policy.sounding_permitted});
    }
    plan.selected_group_id = profile.selected_scan_list_id;
    if (profile.radio_policy)
    {
        plan.parked_vfo_b_hz = profile.radio_policy->parked_vfo_b_hz;
    }
    return plan;
}

// The shared file format supports receive-disabled channels, which the standalone
// tuner cannot represent. Everything else the station checks is the settings
// validator's.
const char* receive_disabled_fault(const AleStationProfile& profile) noexcept
{
    const bool disabled = std::ranges::any_of(profile.channels, [](const AleChannelProfile& channel) { return !channel.receive_permitted; });
    return disabled ? "Receive-disabled channels are not supported in the standalone plan." : nullptr;
}

// What the operator is told about the saved plan once the module has finished
// loading its settings: loaded, missing, or the reason it could not be used. The
// file of an earlier version is read only to say why, and to carry the one notice
// its Radio policy still earns; the module has already taken whatever it could use.
StationPlanPersistence load_note(const std::filesystem::path& plan_path, bool activated)
{
    std::error_code error;
    const bool present = std::filesystem::exists(plan_path, error);
    if (error)
    {
        return {StationPlanPhase::failed, "The saved channel plan could not be read."};
    }
    if (!present)
    {
        return activated ? StationPlanPersistence{StationPlanPhase::loaded, "Saved channel plan loaded."}
                         : StationPlanPersistence{StationPlanPhase::missing, "No channel plan is saved yet. Use Apply plan to save these channels."};
    }
    const auto saved = load_ale_station_profile(plan_path);
    if (!saved)
    {
        return {StationPlanPhase::failed, "The saved channel plan could not be loaded. The file is preserved."};
    }
    const auto& profile = saved.value();
    if (const char* fault = receive_disabled_fault(profile); fault != nullptr)
    {
        return {StationPlanPhase::failed, std::string{fault} + " The saved file is preserved."};
    }
    if (!activated)
    {
        const auto mapped = map_plan(draft_from_profile(profile), profile.own_address);
        const char* reason = mapped.failure;
        if (reason == nullptr)
        {
            const auto check = station::validate_settings(mapped.settings);
            reason = check.ok() ? "The saved channel plan could not be loaded." : check.reason;
        }
        return {StationPlanPhase::failed, std::string{reason} + " The saved file is preserved."};
    }
    return {StationPlanPhase::loaded,
            profile.radio_policy && profile.radio_policy->use_tuner_for_tx ? "Channel plan loaded. Tuner setup now belongs to Radio settings; review Use tuner there." : "Saved channel plan loaded."};
}

// --- Why an action is unavailable ------------------------------------------------

std::string_view inhibit_text_impl(station::Inhibit inhibit) noexcept
{
    using station::Inhibit;
    switch (inhibit)
    {
    case Inhibit::none:
        return "";
    case Inhibit::permission_off:
        return "TX permission is off.";
    case Inhibit::channel_denied:
        return "The channel does not allow TX.";
    case Inhibit::group_denied:
        return "The network does not allow TX.";
    case Inhibit::radio_not_ready:
        return "The modem's radio is not ready.";
    case Inhibit::output_not_ready:
        return "The modem's audio output is not ready.";
    case Inhibit::cleanup_pending:
        return "The modem is finishing a cleanup.";
    case Inhibit::controller_loss:
        return "The modem is holding after it lost its controller. Use Resume station on ALE, or Resume on the Modem tab.";
    case Inhibit::policy_unconfigured:
        return "Choose the modem's controller-loss policy first.";
    case Inhibit::save_failed_disable:
        return "The modem could not save the TX setting.";
    case Inhibit::runtime_fault:
        return "The modem reports a fault.";
    case Inhibit::no_channel:
        return "The modem has no channel to use.";
    case Inhibit::busy:
        return "The modem is busy with another operation.";
    case Inhibit::station_unconfigured:
        return "The modem has no station settings yet.";
    }
    return "The modem cannot do it now.";
}

// The PC state that the module's typed reason does not carry.
struct ReasonContext
{
    const StationPlanDraft& plan;
    StationRadioState radio;
    bool live_input{};
    bool scan_stopped{};
    bool remote{}; // The station is on a modem: its readiness is the modem's.
};

const StationScanGroup* selected_group(const StationPlanDraft& plan) noexcept
{
    const auto found = std::ranges::find(plan.groups, plan.selected_group_id, &StationScanGroup::id);
    return plan.selected_group_id.empty() || found == plan.groups.end() ? nullptr : &*found;
}

const char* radio_phase_reason(StationRadioPhase phase) noexcept
{
    switch (phase)
    {
    case StationRadioPhase::no_provider:
        return "The Radio provider is unavailable.";
    case StationRadioPhase::disconnected:
        return "Connect the radio on the Radio tab.";
    case StationRadioPhase::connecting:
        return "Wait for Radio to connect and confirm receive.";
    case StationRadioPhase::unknown:
        return "Radio has not confirmed receive. Check the Radio tab.";
    case StationRadioPhase::stopping:
        return "Wait for Radio to disconnect.";
    default:
        break;
    }
    return "Radio receive is unavailable.";
}

// The sentence for a scan that cannot start, from the typed reason and the state
// the station checks in the order an operator would put it right.
const char* scan_start_reason(station::Inhibit inhibit, const ReasonContext& context) noexcept
{
    if (context.remote && inhibit != station::Inhibit::none)
    {
        // The modem's own reason, in the words of the Modem tab; the PC's Radio is not its.
        return inhibit_text_impl(inhibit).data();
    }
    const auto* group = selected_group(context.plan);
    switch (inhibit)
    {
    case station::Inhibit::cleanup_pending:
        return context.radio.phase == StationRadioPhase::cleanup_pending ? "Retry Radio Stop before starting a scan." : "Finish ALE cleanup before starting a scan.";
    case station::Inhibit::no_channel:
        return group == nullptr ? "Select a network in Settings > ALE channel plan." : "Add a channel to the selected network in Settings > ALE channel plan.";
    case station::Inhibit::station_unconfigured:
        return "Set the own address in Settings > ALE station.";
    case station::Inhibit::radio_not_ready:
        if (context.remote)
        {
            return "The modem's radio is not ready.";
        }
        if (!context.live_input)
        {
            return "Enable the ALE receive route on a live 48 kHz mono PCM16 input.";
        }
        if (context.plan.parked_vfo_b_hz && !context.radio.split_scan)
        {
            return "The connected Radio provider does not support this ALE VFO parking policy.";
        }
        return radio_phase_reason(context.radio.phase);
    case station::Inhibit::busy:
        if (!context.scan_stopped)
        {
            return "Stop the current ALE scan before starting a new one.";
        }
        if (context.radio.phase == StationRadioPhase::preparing_transmit || context.radio.phase == StationRadioPhase::transmit_confirmed)
        {
            return "Wait for Radio to return to receive.";
        }
        return "Wait for the current ALE or Radio operation.";
    default:
        break;
    }
    return "Radio receive is unavailable.";
}

// The sentence for a call that cannot be placed. With a scan running the call
// needs a held channel. On a stopped scan the station takes the radio's own
// frequency for the call, so the sentence names what that lacks. A modem's
// station has its own rule and keeps the one sentence.
const char* call_reason(station::Inhibit inhibit, const ReasonContext& context) noexcept
{
    constexpr const char* held_channel = "Enable TX on a held eligible channel.";
    if (context.remote || !context.scan_stopped)
    {
        return held_channel;
    }
    switch (inhibit)
    {
    case station::Inhibit::permission_off:
        return "Enable TX to call on the radio's frequency.";
    case station::Inhibit::station_unconfigured:
        return "Set the own address in Settings > ALE station.";
    case station::Inhibit::no_channel:
        return "The radio has not confirmed a frequency. Tune the radio, or hold a scan channel.";
    case station::Inhibit::channel_denied:
    case station::Inhibit::group_denied:
        return "The ALE channel plan does not allow TX on the radio's frequency.";
    case station::Inhibit::output_not_ready:
        return "The modem audio output is not ready.";
    case station::Inhibit::cleanup_pending:
        return context.radio.phase == StationRadioPhase::cleanup_pending ? "Retry Radio Stop before calling." : "Finish ALE cleanup before calling.";
    case station::Inhibit::radio_not_ready:
        if (!context.live_input)
        {
            return "Enable the ALE receive route on a live 48 kHz mono PCM16 input.";
        }
        if (context.plan.parked_vfo_b_hz && !context.radio.split_scan)
        {
            return "The connected Radio provider does not support this ALE VFO parking policy.";
        }
        return radio_phase_reason(context.radio.phase);
    case station::Inhibit::busy:
        if (context.radio.phase == StationRadioPhase::preparing_transmit || context.radio.phase == StationRadioPhase::transmit_confirmed)
        {
            return "Wait for Radio to return to receive.";
        }
        return "Wait for the current ALE or Radio operation.";
    default:
        break;
    }
    return held_channel;
}

// What a modem that does not list an operation says of it.
constexpr const char* not_implemented_by_modem = "This modem does not implement it.";

const station::ActionState* find_action(const station::Snapshot& snapshot, station::Operation operation, std::uint8_t variant) noexcept
{
    for (const auto& state : snapshot.actions.values())
    {
        if (state.operation == operation && state.variant == variant)
        {
            return &state;
        }
    }
    return nullptr;
}

// The operator screen's twelve actions from the module's typed ones. An action
// whose target state already holds is harmless on the wire; the screen disables it
// from the state, with the sentence it has always shown.
void fill_actions(StationPanelSnapshot& out, const station::Snapshot& snap, const ReasonContext& context)
{
    using station::Operation;
    // An operation the station does not list is one it does not offer. A modem says so
    // plainly; the sentences below stay for an operation it offers and cannot do now.
    bool listed = true;
    const auto set = [&out, &listed, &context](StationAction action, bool available, const char* reason)
    { out.actions[static_cast<std::size_t>(action)] = {available, available ? "" : (context.remote && !listed ? not_implemented_by_modem : reason)}; };
    const auto typed = [&snap, &listed](Operation operation, std::uint8_t variant)
    {
        const auto* found = find_action(snap, operation, variant);
        listed = found != nullptr;
        return found != nullptr ? *found : station::ActionState{operation, variant, false, station::Inhibit::busy};
    };

    set(StationAction::configure_channels, typed(Operation::apply_settings, 1U).available, "Stop the scan and exchange before changing the channel plan.");
    const auto scan = typed(Operation::scan, 0U);
    set(StationAction::scan_start, scan.available, scan_start_reason(scan.reason, context));
    set(StationAction::scan_hold, typed(Operation::scan, 1U).available, "Wait for a settled listening channel.");
    set(StationAction::scan_resume, typed(Operation::scan, 2U).available, "Hold a channel or finish the current exchange.");
    // A scan is active while it runs, while a link is up or retiring, while cleanup
    // is owed, and while the radio's scan preparation is under way, which the
    // module reports as a start held back by cleanup.
    const bool scan_active = snap.scan != station::ScanPhase::stopped || snap.link != station::LinkPhase::idle || snap.cleanup != station::CleanupPhase::none ||
                             (scan.reason == station::Inhibit::cleanup_pending && context.radio.phase != StationRadioPhase::cleanup_pending);
    set(StationAction::scan_stop, scan_active, "No scan is active.");
    set(StationAction::arm_transmit, !snap.tx_preference, "TX is already enabled.");
    set(StationAction::disarm_transmit, snap.tx_preference || snap.cleanup == station::CleanupPhase::pending, "TX is already disabled.");
    const auto* group = selected_group(context.plan);
    const bool sound_allowed = group != nullptr && group->sounding_allowed;
    const char* sound_reason = sound_allowed ? "Enable TX on a held eligible channel." : "Enable sounding for the selected network in Settings > ALE channel plan.";
    set(StationAction::sound_twas, typed(Operation::sound, 0U).available, sound_reason);
    set(StationAction::sound_tis, typed(Operation::sound, 1U).available, sound_reason);
    const auto call = typed(Operation::call, 0U);
    set(StationAction::call, call.available, call_reason(call.reason, context));
    set(StationAction::unlink, typed(Operation::unlink, 0U).available, "Wait for a complete link.");
    const auto message_call = typed(Operation::call_with_message, 0U);
    set(StationAction::call_with_message, message_call.available, call_reason(message_call.reason, context));
    set(StationAction::send_message, typed(Operation::send_linked_message, 0U).available, "Wait for a linked peer, enabled TX, and ready Radio and Audio output.");
}

// The scan operation's variant for each scan action.
station::ScanAction scan_variant(StationAction action) noexcept
{
    switch (action)
    {
    case StationAction::scan_hold:
        return station::ScanAction::hold;
    case StationAction::scan_resume:
        return station::ScanAction::resume;
    case StationAction::scan_stop:
        return station::ScanAction::stop;
    default:
        break;
    }
    return station::ScanAction::start;
}

// The permission and sounding actions.
bool transmit_operation_for(StationAction action, station::StationRequestView& view) noexcept
{
    if (action == StationAction::arm_transmit || action == StationAction::disarm_transmit)
    {
        view.operation = station::Operation::set_transmit_enabled;
        view.enabled = action == StationAction::arm_transmit;
        return true;
    }
    view.operation = station::Operation::sound;
    view.sound_kind = action == StationAction::sound_twas ? station::SoundKind::twas : station::SoundKind::tis;
    return true;
}

// A station operation for each operator action that is a command of its own.
bool operation_for(StationAction action, station::StationRequestView& view) noexcept
{
    using station::Operation;
    switch (action)
    {
    case StationAction::scan_start:
    case StationAction::scan_hold:
    case StationAction::scan_resume:
    case StationAction::scan_stop:
        view.operation = Operation::scan;
        view.scan_action = scan_variant(action);
        return true;
    case StationAction::arm_transmit:
    case StationAction::disarm_transmit:
    case StationAction::sound_twas:
    case StationAction::sound_tis:
        return transmit_operation_for(action, view);
    case StationAction::call:
        view.operation = Operation::call;
        return true;
    case StationAction::call_with_message:
        view.operation = Operation::call_with_message;
        return true;
    case StationAction::send_message:
        view.operation = Operation::send_linked_message;
        return true;
    case StationAction::unlink:
        view.operation = Operation::unlink;
        return true;
    case StationAction::configure_channels:
    case StationAction::count:
        break;
    }
    return false;
}

} // namespace

std::string_view station_inhibit_text(station::Inhibit inhibit) noexcept
{
    return inhibit_text_impl(inhibit);
}

struct StationRuntime::State
{
    State(ModuleRegistry& registry_in, std::optional<ModuleId> module_in, SessionStamp session_in, HostStationServices& host_in, std::filesystem::path plan, std::filesystem::path history_path,
          bool durable_in)
        : registry{registry_in}, module{module_in}, session{session_in}, host{host_in}, plan_path{std::move(plan)}, exchange_path{std::move(history_path)}, durable{durable_in}
    {
        // Restored history is display-only and the event watermark stays
        // untouched. The load RESULT is kept: a rejected file is preserved
        // byte-identical for the whole run (the writer never opens it), the
        // state says so, and live identities continue ABOVE every saved one
        // so {id, restored} never collides across restarts.
        const auto loaded = history.load(exchange_path);
        writer.start(exchange_path, loaded,
                     loaded == ModuleStatus::invalid
                         ? "The saved exchange history was rejected and is preserved unchanged; nothing will overwrite it this run."
                         : (loaded == ModuleStatus::failed ? "The saved exchange history could not be read; it is preserved and nothing will overwrite it this run." : std::string{}));
        context.session = {detail::issue_identity(), 1U};
        context.exchange_id_base = history.highest_exchange_id();
        if (module)
        {
            refresh();
            if (const auto info = registry.station_info(*module, session))
            {
                context.device = info->device_id;
            }
        }
        else
        {
            persistence = {StationPlanPhase::unavailable, {}};
        }
    }

    [[nodiscard]] bool present() const noexcept { return module.has_value() && !closed; }

    // --- The module's snapshot and settings --------------------------------------

    void refresh() noexcept
    {
        if (!present())
        {
            return;
        }
        station::Snapshot next{};
        const auto copied = registry.copy_station_snapshot(*module, session, have_snap ? snap.revision : 0U, next);
        if (copied && (copied->status == station::SnapshotStatus::current || copied->status == station::SnapshotStatus::stale))
        {
            const bool rebound = !have_snap || next.binding != snap.binding;
            snap = std::move(next);
            have_snap = true;
            ++generation;
            if (rebound)
            {
                // A new binding may be another device: its events are that device's.
                if (const auto info = registry.station_info(*module, session); info && !info->device_id.empty())
                {
                    context.device = info->device_id;
                }
            }
        }
    }

    // Submits one command with the scope the last snapshot carried, unless the
    // caller built one of its own. Returns the correlation, or why it was refused.
    [[nodiscard]] std::expected<std::uint64_t, ModuleStatus> submit(station::StationRequestView view) noexcept
    {
        if (!present() || !have_snap)
        {
            return std::unexpected(ModuleStatus::unavailable);
        }
        view.correlation = ++correlation;
        view.binding = snap.binding;
        if (view.scope == station::Scope{})
        {
            view.scope = snap.scope;
        }
        const auto status = registry.submit_station(*module, session, view);
        if (!status)
        {
            return std::unexpected(status.error());
        }
        if (*status != station::SubmitStatus::accepted)
        {
            return std::unexpected(module_status(*status));
        }
        return view.correlation;
    }

    // The last word the module has said on a command: its terminal result when it
    // has one, else its accepted result.
    [[nodiscard]] std::optional<station::StationCommandResult> find_result(std::uint64_t correlation_in) const
    {
        std::optional<station::StationCommandResult> found;
        for (const auto& result : recent)
        {
            if (result.correlation == correlation_in && (!found || station::is_terminal(result.outcome.phase)))
            {
                found = result;
            }
        }
        return found;
    }

    // One turn of the module, then what it left: results, events, the snapshot, the
    // settings it now holds, and the first word on the saved plan.
    void pump() noexcept
    {
        if (!present())
        {
            return;
        }
        static_cast<void>(registry.step_station(*module, session));
        drain_results();
        drain_events();
        refresh();
        serve_radio();
        if (have_snap && snap.scope.config_revision != 0U && snap.scope.config_revision != active_seen && !read_correlation)
        {
            station::StationRequestView read{};
            read.operation = station::Operation::read_settings;
            read.settings_selector = station::SettingsSelector::active;
            if (const auto sent = submit(read))
            {
                read_correlation = *sent;
                static_cast<void>(registry.step_station(*module, session));
                drain_results();
                refresh();
            }
        }
        resolve_load();
    }

    void drain_results() noexcept
    {
        std::array<station::StationCommandResult, 4U> buffer{};
        for (unsigned rounds = 0U; rounds < 16U; ++rounds)
        {
            const auto count = registry.poll_station_results(*module, session, buffer);
            if (!count)
            {
                return;
            }
            for (std::size_t index = 0U; index < count->written; ++index)
            {
                take(buffer[index]);
            }
            if (!count->more_pending)
            {
                return;
            }
        }
    }

    void take(const station::StationCommandResult& result)
    {
        ++generation;
        recent.push_back(result);
        while (recent.size() > 32U)
        {
            recent.pop_front();
        }
        radio.result(result, now_ms()); // Its own requests only; any other result changes nothing there.
        if (station::is_terminal(result.outcome.phase))
        {
            finish(result);
        }
    }

    // Takes the one correlation the terminal result answers and clears it.
    [[nodiscard]] static bool answers(std::optional<std::uint64_t>& waiting, std::uint64_t correlation_in) noexcept
    {
        if (waiting != correlation_in)
        {
            return false;
        }
        waiting.reset();
        return true;
    }

    void finish(const station::StationCommandResult& result)
    {
        const auto id = result.correlation;
        if (answers(read_correlation, id))
        {
            take_settings(result);
        }
        else if (answers(tx_correlation, id))
        {
            finish_transmit(result);
        }
        else if (answers(receive_correlation, id))
        {
            if (result.outcome.phase != station::Phase::completed)
            {
                receive_fault = result.outcome.diagnostic.empty() ? std::string{"The station refused the receive command."} : std::string{result.outcome.diagnostic.view()};
            }
        }
        else if (answers(identity_correlation, id))
        {
            // A refusal that says why is shown in its own words: a busy station, or a modem
            // whose firmware has no link timeout setting.
            identity_fault = result.outcome.phase == station::Phase::completed ? std::string{}
                             : result.outcome.diagnostic.empty()               ? std::string{"ALE station identity could not be saved. The previous identity is unchanged."}
                                                                               : std::string{result.outcome.diagnostic.view()};
            // The screen shows what the module holds, so a refused change shows as undone.
            active_seen = 0U;
        }
        else if (answers(answer_correlation, id))
        {
            finish_answer(result);
        }
        else if (answers(answer_save_correlation, id))
        {
            answer_fault = result.outcome.phase == station::Phase::completed ? std::string{} : "The automatic-answer preference was applied but could not be saved.";
        }
        else if (answers(configure_correlation, id))
        {
            finish_configure(result);
        }
        else if (answers(pc_apply_correlation, id))
        {
            finish_pc_apply(result);
        }
        else if (answers(sync_correlation, id) && result.outcome.phase != station::Phase::completed)
        {
            refused = wanted;
        }
    }

    // The settings the module reads back are the truth from here on: what the
    // operator's settings are is what it holds.
    void take_settings(const station::StationCommandResult& result)
    {
        if (!result.settings)
        {
            if (remote_station && result.outcome.phase != station::Phase::completed)
            {
                // The modem answered that it holds no record: that is an answer, not a wait.
                have_active = false;
                read_empty = true;
                active_seen = snap.scope.config_revision;
                ++record_generation;
                ++generation;
            }
            return;
        }
        read_empty = false;
        active = *result.settings;
        have_active = true;
        active_seen = active.revision;
        plan = draft_from_settings(active.settings);
        own = std::string{active.settings.own.view()};
        tx = active.settings.tx_preference;
        if (!answer_dirty)
        {
            answer = active.settings.auto_answer;
        }
        sounding_s = active.settings.sounding_seconds;
        call_scan_s = active.settings.call_scan_seconds;
        ++record_generation;
    }

    // A TX permission command is told truthfully: admitted is not saved. A failed
    // save of a disable leaves TX off and says so; a failed save of an enable
    // leaves TX as it was.
    void finish_transmit(const station::StationCommandResult& result)
    {
        if (result.outcome.phase == station::Phase::completed)
        {
            tx_fault.clear();
        }
        else if (result.outcome.phase == station::Phase::cancelled)
        {
            return; // A newer Disable TX stands.
        }
        else
        {
            tx_fault = result.operation == station::Operation::set_transmit_enabled && tx_enabling ? "TX permission could not be saved; Enable TX was not applied."
                                                                                                   : "Disable TX was requested, but the selection could not be saved.";
        }
    }

    // The answer preference takes effect at once, then its record is saved.
    void finish_answer(const station::StationCommandResult& result)
    {
        answer_dirty = false; // Done, or refused: it is not asked again by itself.
        if (result.outcome.phase != station::Phase::completed)
        {
            answer_fault = "The automatic-answer preference could not be applied.";
            return;
        }
        station::StationRequestView save{};
        save.operation = station::Operation::save_settings;
        if (const auto sent = submit(save))
        {
            answer_save_correlation = *sent;
        }
    }

    // The modem's answer to the operator's "use modem-terminal's settings". Completed means the
    // modem saved them and made them active; the record is read back so the screens show it.
    void finish_pc_apply(const station::StationCommandResult& result)
    {
        SyncApplyResult done{};
        done.completed = result.outcome.phase == station::Phase::completed;
        done.status = result.outcome.status;
        done.diagnostic = std::string{result.outcome.diagnostic.view()};
        done.field_errors = describe_field_errors(result.outcome);
        pc_apply_result = std::move(done);
        active_seen = 0U; // Read the modem's record again: after a completed Apply or a stale refusal.
    }

    void finish_configure(const station::StationCommandResult& result)
    {
        if (result.outcome.phase == station::Phase::completed)
        {
            persistence =
                durable_save ? StationPlanPersistence{StationPlanPhase::saved, "Channel plan saved."} : StationPlanPersistence{StationPlanPhase::applied, "Channel plan applied for this session."};
            note = persistence.detail;
            note_base = std::string{snap.diagnostic.view()};
            return;
        }
        const auto reason = result.outcome.diagnostic.empty() ? std::string{"The channel plan could not be applied."} : std::string{result.outcome.diagnostic.view()};
        persistence = {StationPlanPhase::failed, reason};
    }

    // The first time the module has nothing left to do after its start, it has
    // finished loading what was saved: say what became of the saved plan.
    void resolve_load() noexcept
    {
        if (load_resolved || !have_snap)
        {
            return;
        }
        const auto quiet = registry.station_idle(*module, session);
        if (!quiet || !*quiet)
        {
            return;
        }
        load_resolved = true;
        ++generation;
        if (!plan_path.empty())
        {
            persistence = load_note(plan_path, have_active);
        }
        if (!remote_station && !have_active && snap.persistence == station::PersistencePhase::failed && persistence.phase != StationPlanPhase::failed && !host.incomplete_legacy_preferences())
        {
            // A missing legacy plan cannot hide a failed load. Valid preferences
            // without an identity remain the earlier migration case, not corrupt
            // input. Keep any more specific legacy diagnosis.
            persistence = {StationPlanPhase::failed, "The saved station settings could not be loaded. The file is preserved; review the settings before Apply."};
        }
    }

    void drain_events()
    {
        std::array<station::StationEvent, station::max_events_per_read> buffer{};
        for (unsigned rounds = 0U; rounds < 64U; ++rounds)
        {
            const auto batch = registry.read_station_events(*module, session, cursor, buffer);
            if (!batch)
            {
                return;
            }
            if (batch->status == station::EventBatchStatus::reset_required)
            {
                cursor = {};
                continue;
            }
            if (batch->status != station::EventBatchStatus::ok)
            {
                return;
            }
            for (std::size_t index = 0U; index < batch->written; ++index)
            {
                admit(buffer[index]);
            }
            cursor = batch->next_cursor;
            if (!batch->more_pending)
            {
                return;
            }
        }
    }

    // One directed-exchange event, admitted on this runtime's own step with the
    // values of its moment; the bounded history takes it before any UI snapshot
    // could evict or rebuild anything.
    // One reception, read back into the observation the screen's consumers read. The
    // same producer, boot and sequence is taken once; the PC's receipt time is taken
    // at that first live delivery and at no other.
    void admit_reception(const station::StationEvent& event)
    {
        const auto pc_utc_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        if (auto adapted = receptions.admit(event, context, input_identity, remote_station, pc_utc_ms))
        {
            ++generation;
            heard.push_back({std::move(adapted->observation), adapted->delivery, adapted->meta.source, adapted->time_basis});
        }
    }

    void admit(const station::StationEvent& event)
    {
        if (event.meta.kind == station::EventKind::reception)
        {
            admit_reception(event);
            return;
        }
        if (event.meta.kind == station::EventKind::config_change && remote_station && event.delivery == station::EventDelivery::live)
        {
            // A modem publishes this after a settings or a radio write. One produced
            // in this session makes one read of its radio records due; one from before
            // the session is covered by the read the session began with. The event
            // goes on to the exchange history's adapter as it always has.
            radio.config_changed();
        }
        auto adapted = exchange_event_from(event, context, ++publication);
        if (!adapted)
        {
            return;
        }
        if (history.admit(adapted->exchange) == ExchangeAdmission::recorded)
        {
            ++exchange_revision;
            ++generation;
            // Durability is the asynchronous writer's: a bounded copied record
            // set per change; no file I/O ever runs on this worker.
            writer.submit(history.records_oldest_first());
        }
    }

    // --- The radio an embedded modem drives ------------------------------------

    [[nodiscard]] static std::uint64_t now_ms() noexcept
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    // Tells the radio session how the modem's session stands and sends the one
    // request it asks for. A station on this PC is never a modem's session, so
    // nothing is ever sent for one.
    void serve_radio() noexcept
    {
        ModemRadioLink link{};
        if (remote_station)
        {
            const auto status = registry.remote_status(*module, session);
            const auto info = registry.station_info(*module, session);
            if (status && status->phase == RemoteLinkPhase::connected && have_snap && info && info->binding != 0U && info->binding == snap.binding)
            {
                link.connected = true;
                link.binding = snap.binding;
                link.station_epoch = snap.scope.station_epoch;
                for (const auto& capability : info->capabilities.values())
                {
                    link.can_read = link.can_read || capability.operation == station::Operation::read_radio;
                    link.can_apply = link.can_apply || capability.operation == station::Operation::apply_radio;
                }
            }
        }
        const auto before = radio.view().revision;
        const auto now = now_ms();
        const auto step = radio.observe(link, now);
        if (step.kind != ModemRadioStep::Kind::none)
        {
            station::StationRequestView request{};
            request.operation = step.kind == ModemRadioStep::Kind::read ? station::Operation::read_radio : station::Operation::apply_radio;
            request.radio = step.kind == ModemRadioStep::Kind::apply ? &step.setup : nullptr;
            if (const auto sent = submit(request))
            {
                radio.sent(step.kind, *sent);
            }
            else
            {
                radio.not_sent(step.kind,
                               sent.error() == ModuleStatus::busy ? "The modem connection is busy. Nothing was changed: apply again in a moment."
                                                                  : "The setup could not be sent to the modem. Nothing was changed.",
                               now);
            }
        }
        if (radio.view().revision != before)
        {
            ++generation;
        }
    }

    // --- The operator's settings, applied when the module holds others ---------

    // True when the module keeps what it is given: a station on this PC with a settings file, or a
    // modem, which saves on its own storage.
    [[nodiscard]] bool saves_durably() const noexcept { return durable || remote_station; }

    [[nodiscard]] bool quiet_scan() const noexcept { return snap.scan == station::ScanPhase::stopped && snap.link == station::LinkPhase::idle; }

    // Hands the operator's answer preference to the module when it holds another and
    // nothing else is being changed, so that one record is never built from a copy
    // that an earlier change has already replaced.
    void sync_answer() noexcept
    {
        if (!present() || !have_snap || !have_active || answer == active.settings.auto_answer)
        {
            answer_dirty = false;
            return;
        }
        if (answer_correlation || answer_save_correlation || sync_correlation || identity_correlation || configure_correlation)
        {
            return;
        }
        auto want = active.settings;
        want.auto_answer = answer;
        station::StationRequestView apply{};
        apply.operation = station::Operation::apply_settings;
        apply.apply_mode = station::ApplyMode::volatile_only;
        apply.candidate = &want;
        if (const auto sent = submit(apply))
        {
            answer_correlation = *sent;
        }
    }

    // Applies the operator's identity, preferences and durations when they differ
    // from the settings the module holds. A change of address waits for a quiet
    // station; the preferences and durations do not.
    void reconcile() noexcept
    {
        if (!present() || !have_snap || !have_active || sync_correlation || configure_correlation)
        {
            return;
        }
        auto want = active.settings;
        want.sounding_seconds = sounding_s;
        want.call_scan_seconds = call_scan_s;
        if (want == active.settings || (refused && *refused == want))
        {
            return;
        }
        station::StationRequestView apply{};
        apply.operation = station::Operation::apply_settings;
        apply.apply_mode = station::ApplyMode::volatile_only;
        apply.candidate = &want;
        if (const auto sent = submit(apply))
        {
            sync_correlation = *sent;
            wanted = want;
        }
    }

    ModuleRegistry& registry;
    const std::optional<ModuleId> module;
    const SessionStamp session;
    HostStationServices& host;
    const std::filesystem::path plan_path;
    const std::filesystem::path exchange_path;
    const bool durable;

    bool closed{};
    bool remote_station{};
    bool last_idle{true};
    // Moves whenever anything the screen shows has changed.
    std::uint64_t generation{};
    station::Snapshot snap{};
    bool have_snap{};
    station::SettingsRecord active{};
    bool have_active{};
    station::Revision active_seen{};
    std::uint64_t correlation{};
    std::deque<station::StationCommandResult> recent{};
    std::optional<std::uint64_t> read_correlation{};
    std::optional<std::uint64_t> configure_correlation{};
    std::optional<std::uint64_t> sync_correlation{};
    std::optional<std::uint64_t> pc_apply_correlation{};
    std::optional<SyncApplyResult> pc_apply_result{};
    bool read_empty{}; // The modem answered that it holds no settings record.
    ModemRadioSession radio{}; // The modem's radio records and the setup sent to it; idle for a station on this PC.
    std::optional<std::uint64_t> tx_correlation{};
    std::optional<std::uint64_t> identity_correlation{};
    std::optional<std::uint64_t> answer_correlation{};
    std::optional<std::uint64_t> answer_save_correlation{};
    std::optional<std::uint64_t> receive_correlation{};
    std::string receive_fault{};
    bool tx_enabling{};
    // The operator asked for an answer preference the module does not yet hold.
    bool answer_dirty{};
    std::string tx_fault{};
    std::string identity_fault{};
    std::string answer_fault{};
    std::uint64_t record_generation{};
    std::optional<station::Settings> wanted{};
    std::optional<station::Settings> refused{};
    bool durable_save{};

    // The operator's own settings.
    std::string own{};
    std::string profile_name{};
    bool tx{true};
    bool answer{true};
    std::uint32_t sounding_s{::modem::m141::ale_default_sounding_duration_s};
    std::uint32_t call_scan_s{::modem::m141::ale_default_call_scan_duration_s};

    StationPlanDraft plan{};
    StationPlanPersistence persistence{};
    bool load_resolved{};
    std::string note{};
    std::string note_base{};

    AleExchangeHistory history{};
    ExchangeHistoryWriter writer{};
    std::uint64_t exchange_revision{1U};
    std::uint64_t publication{};
    // What the receiver heard, as the screen reads it, until it is taken.
    std::vector<HeardReception> heard{};
    std::string input_identity{};
    ReceptionIntake receptions{}; // Dedup, the PC's stamp for a modem's input, the row sequence.
    station::EventCursor cursor{};
    ExchangeEventContext context{};
};

StationRuntime::StationRuntime(ModuleRegistry& registry, std::optional<ModuleId> module, SessionStamp session, HostStationServices& host, std::filesystem::path plan_path,
                               std::filesystem::path exchange_history_path, bool durable_store)
    : mState{std::make_unique<State>(registry, module, session, host, std::move(plan_path), std::move(exchange_history_path), durable_store)}
{
}

StationRuntime::~StationRuntime() noexcept = default;

ExchangeHistorySnapshot StationRuntime::exchange_history() const
{
    auto snapshot = mState->history.snapshot();
    snapshot.persistence = mState->writer.persistence();
    return snapshot;
}

std::uint64_t StationRuntime::generation() const noexcept
{
    return mState->generation + mState->writer.state_revision();
}

std::uint64_t StationRuntime::exchange_revision() const noexcept
{
    // Both monotonic: event admissions AND the writer's persistence
    // transitions change the published revision, so the Disk line can never
    // go stale behind the controller's revision gate.
    return mState->exchange_revision + mState->writer.state_revision();
}

void StationRuntime::set_identity(std::string_view own_address, std::string_view profile_name, std::uint32_t sounding_duration_s, std::uint32_t call_scan_duration_s)
{
    // Once the module holds a record, that record names the station.
    if (!mState->have_active)
    {
        mState->own = std::string{own_address};
        mState->profile_name = std::string{profile_name};
        if (sounding_duration_s != 0U)
        {
            mState->sounding_s = sounding_duration_s;
        }
        if (call_scan_duration_s != 0U)
        {
            mState->call_scan_s = call_scan_duration_s;
        }
    }
}

void StationRuntime::set_answer_preference(bool enabled) noexcept
{
    auto& state = *mState;
    state.answer_dirty = state.answer != enabled || state.answer_dirty;
    state.answer = enabled;
    // The same preference asked again after its save failed saves it again; nothing retries by itself.
    if (state.have_active && !state.answer_dirty && !state.answer_fault.empty() && !state.answer_save_correlation && !state.answer_correlation && state.answer == state.active.settings.auto_answer)
    {
        station::StationRequestView save{};
        save.operation = station::Operation::save_settings;
        if (const auto sent = state.submit(save))
        {
            state.answer_save_correlation = *sent;
        }
    }
    state.sync_answer();
    state.pump();
}

void StationRuntime::set_transmit_permission(bool enabled) noexcept
{
    auto& state = *mState;
    const bool changed = state.tx != enabled;
    state.tx = enabled;
    const auto refused = [&state, enabled]
    {
        // A later refusal must not be cleared by an older accepted command's
        // completion. The snapshot remains the authority on the modem's state.
        state.tx_correlation.reset();
        state.tx_fault = enabled ? "Enable TX was not accepted by the station. Try again when it is connected and ready."
                                 : "Disable TX was not accepted by the station; its TX state is unconfirmed. Reconnect if needed and try again.";
        ++state.generation;
    };
    if (!state.present() || !state.have_snap)
    {
        if (state.remote_station)
        {
            refused();
        }
        return; // Local first-use preferences may precede the provider's first snapshot.
    }
    // A permission the module already holds is not asked again, and so is not saved again.
    if (state.have_active && !changed && state.active.settings.tx_preference == enabled && state.tx_fault.empty())
    {
        return;
    }
    // Disabling takes effect at once, ahead of anything else; enabling takes
    // effect when its record has been saved.
    station::StationRequestView request{};
    request.operation = station::Operation::set_transmit_enabled;
    request.enabled = enabled;
    if (const auto sent = state.submit(request))
    {
        state.tx_enabling = enabled;
        state.tx_correlation = *sent;
        state.tx_fault.clear();
    }
    else
    {
        refused();
    }
    state.pump();
}

std::optional<StationRecordView> StationRuntime::record() const
{
    const auto& state = *mState;
    // Only a record that is saved is the source; one held in memory alone is not. A modem
    // saves what it is given on its own storage, so its record counts.
    if (!state.have_active || !state.saves_durably())
    {
        return std::nullopt;
    }
    const auto& settings = state.active.settings;
    const auto info = state.registry.station_info(*state.module, state.session);
    const bool link_timeout_supported = info && (info->station_features & station::feature_link_timeout) != 0U;
    return StationRecordView{std::string{settings.profile_name.view()},
                             std::string{settings.own.view()},
                             settings.sounding_seconds,
                             settings.call_scan_seconds,
                             settings.tx_preference,
                             settings.auto_answer,
                             settings.link_timeout_seconds,
                             link_timeout_supported};
}

std::uint64_t StationRuntime::record_generation() const noexcept
{
    return mState->record_generation;
}

bool StationRuntime::load_resolved() const noexcept
{
    return !mState->present() || mState->load_resolved;
}

bool StationRuntime::settings_saving() const noexcept
{
    const auto& state = *mState;
    return state.identity_correlation || state.answer_correlation || state.answer_save_correlation || state.answer_dirty;
}

std::string StationRuntime::identity_fault() const
{
    return mState->identity_fault;
}

std::string StationRuntime::answer_fault() const
{
    return mState->answer_fault;
}

std::string StationRuntime::transmit_fault() const
{
    return mState->tx_fault;
}

std::string StationRuntime::receive_fault() const
{
    return mState->receive_fault;
}

bool StationRuntime::serving() const noexcept
{
    return mState->present();
}

void StationRuntime::set_input_identity(std::string_view identity)
{
    mState->input_identity = std::string{identity};
}

std::vector<HeardReception> StationRuntime::take_observations()
{
    return std::exchange(mState->heard, {});
}

void StationRuntime::set_receive_enabled(bool enabled) noexcept
{
    auto& state = *mState;
    if (!state.present() || !state.have_snap)
    {
        return;
    }
    station::StationRequestView request{};
    request.operation = station::Operation::set_receive_enabled;
    request.enabled = enabled;
    if (const auto sent = state.submit(request))
    {
        state.receive_correlation = *sent;
        state.receive_fault.clear();
    }
    else
    {
        state.receive_correlation.reset();
        state.receive_fault = "The station did not accept the receive command.";
    }
    state.pump();
}

void StationRuntime::resume_after_controller_loss() noexcept
{
    auto& state = *mState;
    if (!state.present() || !state.have_snap)
    {
        return;
    }
    station::StationRequestView request{};
    request.operation = station::Operation::resume_after_controller_loss;
    if (const auto sent = state.submit(request))
    {
        state.receive_correlation = *sent;
        state.receive_fault.clear();
    }
    else
    {
        state.receive_correlation.reset();
        state.receive_fault = "The station did not accept the resume command.";
    }
    state.pump();
}

static_assert(station_default_link_timeout_s == station::default_link_timeout_seconds && station_max_link_timeout_s == station::max_link_timeout_seconds,
              "the draft's link timeout limits are the settings record's");

void StationRuntime::apply_identity(std::string_view profile_name, std::string_view own_address, std::uint32_t sounding_duration_s, std::uint32_t call_scan_duration_s, std::uint32_t link_timeout_s)
{
    auto& state = *mState;
    if (!state.present() || !state.have_snap || !state.have_active || state.identity_correlation)
    {
        return;
    }
    auto want = state.active.settings;
    if (!want.own.assign(own_address) || !want.profile_name.assign(profile_name))
    {
        state.identity_fault = "ALE station identity could not be saved. The previous identity is unchanged.";
        return;
    }
    want.sounding_seconds = sounding_duration_s;
    want.call_scan_seconds = call_scan_duration_s;
    // The station validates the value. A change it cannot take comes back as a
    // rejected result with the reason: a modem from before the setting takes only
    // the default.
    want.link_timeout_seconds = link_timeout_s;
    station::StationRequestView apply{};
    apply.operation = station::Operation::apply_settings;
    apply.apply_mode = state.saves_durably() ? station::ApplyMode::durable : station::ApplyMode::volatile_only;
    apply.candidate = &want;
    if (const auto sent = state.submit(apply))
    {
        state.identity_correlation = *sent;
    }
    else
    {
        state.identity_fault = "ALE station identity could not be saved. The previous identity is unchanged.";
    }
    state.pump();
}

StationCommandResult StationRuntime::configure(const StationPlanDraft& draft)
{
    auto& state = *mState;
    const auto reject = [&state](ModuleStatus status, std::string detail)
    {
        state.persistence = {StationPlanPhase::failed, detail};
        return StationCommandResult{status, std::move(detail)};
    };
    if (!state.present() || !state.have_snap)
    {
        return reject(ModuleStatus::unavailable, module_unavailable);
    }
    auto mapped = map_plan(draft, state.own);
    if (mapped.failure != nullptr)
    {
        return reject(ModuleStatus::invalid, mapped.failure);
    }
    if (state.have_active)
    {
        // The plan replaces the plan's own fields in the settings the module holds;
        // the profile, the address, the preferences, the durations and the loss
        // policy stay as they are.
        auto merged = state.active.settings;
        merged.channels = mapped.settings.channels;
        merged.groups = mapped.settings.groups;
        merged.selected_group = mapped.settings.selected_group;
        merged.parked_tx_hz = mapped.settings.parked_tx_hz;
        mapped.settings = merged;
    }
    else
    {
        if (!state.profile_name.empty())
        {
            static_cast<void>(mapped.settings.profile_name.assign(state.profile_name));
        }
        mapped.settings.tx_preference = state.tx;
        mapped.settings.auto_answer = state.answer;
        mapped.settings.sounding_seconds = state.sounding_s;
        mapped.settings.call_scan_seconds = state.call_scan_s;
    }
    // On this PC the plan is saved when there is a file for it; a modem always saves it on its own storage.
    state.durable_save = state.remote_station || (state.durable && !state.plan_path.empty());
    station::StationRequestView apply{};
    apply.operation = station::Operation::apply_settings;
    apply.apply_mode = state.durable_save ? station::ApplyMode::durable : station::ApplyMode::volatile_only;
    apply.candidate = &mapped.settings;
    const auto sent = state.submit(apply);
    if (!sent)
    {
        return reject(sent.error(), "The channel plan could not be sent to the station.");
    }
    state.configure_correlation = *sent;
    state.persistence = {StationPlanPhase::pending, "Saving channel plan..."};
    state.pump();
    return {ModuleStatus::ok, state.persistence.detail};
}

StationCommandResult StationRuntime::perform(StationAction action, std::uint64_t scope, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t sounding_duration_s,
                                             std::uint32_t call_scan_duration_s)
{
    auto& state = *mState;
    if (!state.present() || !state.have_snap)
    {
        return {ModuleStatus::unavailable, module_unavailable};
    }
    if (!state.remote_station)
    {
        // A modem's durations are its own: an action never hands it the PC's.
        state.sounding_s = sounding_duration_s;
        state.call_scan_s = call_scan_duration_s;
    }
    station::StationRequestView request{};
    if (!operation_for(action, request))
    {
        return {ModuleStatus::invalid, "Invalid station action."};
    }
    request.directed_lqa = request_lqa;
    request.peer = peer;
    request.text = message;
    // The durations the command will run with go first, in the same turn.
    state.refresh();
    state.reconcile();
    if (state.sync_correlation)
    {
        // A change of address or durations is applied first, and it moves the scope
        // the command is built against.
        state.pump();
    }
    request.scope = state.snap.scope;
    if (scope != 0U)
    {
        request.scope.command_scope = scope; // The screen's own choice, so a stale one is refused.
    }
    const auto sent = state.submit(request);
    if (!sent)
    {
        return {sent.error(), sent.error() == ModuleStatus::stale ? stale_scope_text : "The station did not take the command."};
    }
    state.pump();
    const auto result = state.find_result(*sent);
    if (!result)
    {
        return {ModuleStatus::ok, {}};
    }
    const auto& outcome = result->outcome;
    if (outcome.phase == station::Phase::accepted || outcome.phase == station::Phase::completed)
    {
        return {ModuleStatus::ok, {}};
    }
    const auto status = module_status(outcome.status);
    if (status == ModuleStatus::stale)
    {
        return {status, stale_scope_text};
    }
    return {status == ModuleStatus::ok ? ModuleStatus::failed : status, std::string{outcome.diagnostic.view()}};
}

void StationRuntime::step() noexcept
{
    auto& state = *mState;
    if (!state.present())
    {
        return;
    }
    state.pump();
    state.reconcile();
    state.sync_answer();
    // Becoming idle or busy changes what the screen may offer even when the
    // module's snapshot did not change.
    const bool now_idle = idle();
    if (now_idle != state.last_idle)
    {
        state.last_idle = now_idle;
        ++state.generation;
    }
}

ModuleStatus StationRuntime::stop(StationStopCause cause) noexcept
{
    auto& state = *mState;
    if (!state.present())
    {
        return ModuleStatus::ok;
    }
    const auto stopped = state.registry.stop_station(*state.module, state.session, cause);
    state.refresh();
    return stopped;
}

bool StationRuntime::idle() const noexcept
{
    const auto& state = *mState;
    if (!state.present())
    {
        return true;
    }
    const auto quiet = state.registry.station_idle(*state.module, state.session);
    return quiet ? *quiet : true;
}

void StationRuntime::set_remote(bool remote) noexcept
{
    mState->remote_station = remote;
}

bool StationRuntime::remote() const noexcept
{
    return mState->remote_station;
}

std::optional<RemoteStationView> StationRuntime::remote_view() const
{
    const auto& state = *mState;
    if (!state.module || state.closed)
    {
        return std::nullopt;
    }
    const auto link = state.registry.remote_status(*state.module, state.session);
    if (!link)
    {
        return std::nullopt;
    }
    RemoteStationView view{};
    view.link = *link;
    if (const auto info = state.registry.station_info(*state.module, state.session); info && info->binding != 0U)
    {
        view.have_info = true;
        view.info = *info;
    }
    view.have_snapshot = state.have_snap;
    if (state.have_snap)
    {
        view.snapshot = state.snap;
    }
    return view;
}

ModuleStatus StationRuntime::connect_remote(std::string_view port) noexcept
{
    auto& state = *mState;
    if (!state.present())
    {
        return ModuleStatus::unavailable;
    }
    return state.registry.connect_remote(*state.module, state.session, port);
}

void StationRuntime::disconnect_remote() noexcept
{
    // The disconnect is the provider's own detach: the connection ends with a Detach and
    // the modem keeps to its loss policy. It is asked through the owner step's link view.
    auto& state = *mState;
    if (state.present())
    {
        static_cast<void>(state.registry.disconnect_remote(*state.module, state.session));
    }
}

StationPanelSnapshot StationRuntime::snapshot() const
{
    const auto& state = *mState;
    StationPanelSnapshot out{};
    out.plan = state.plan;
    out.plan_persistence = state.persistence;
    if (!state.have_snap)
    {
        const char* unavailable = state.remote_station ? "Connect to the modem on the Modem tab." : module_unavailable;
        for (auto& action : out.actions)
        {
            action = {false, unavailable};
        }
        out.detail = unavailable;
        // The operator's permission is theirs to see and change with no station.
        out.transmit_armed = state.tx;
        return out;
    }
    const auto& snap = state.snap;
    out.command_scope = snap.scope.command_scope;
    if (snap.channel_index)
    {
        out.current_channel = static_cast<std::size_t>(*snap.channel_index);
    }
    out.confirmed_frequency_hz = snap.confirmed_hz;
    out.scan = panel_phase(snap.scan);
    out.link = panel_phase(snap.link);
    out.message = panel_phase(snap.message);
    out.transmit_armed = snap.tx_preference;
    out.transmit_cleanup_pending = snap.cleanup == station::CleanupPhase::pending;
    out.peer = std::string{snap.peer.view()};
    if (snap.peer_lqa)
    {
        out.peer_lqa = panel_lqa(*snap.peer_lqa);
    }
    // A note the PC set (a plan saved) shows until the station says something else.
    out.detail = !state.note.empty() && snap.diagnostic.view() == state.note_base ? state.note : std::string{snap.diagnostic.view()};
    const ReasonContext context{state.plan, state.host.radio_state(), state.host.live_input_ready(), snap.scan == station::ScanPhase::stopped, state.remote_station};
    fill_actions(out, snap, context);
    return out;
}

std::optional<AudioPlaybackProgress> StationRuntime::output() const noexcept
{
    return mState->host.output();
}

ModuleStatus StationRuntime::abort_output(AudioPlaybackToken token) noexcept
{
    const auto progress = output();
    return progress && progress->token == token ? stop(StationStopCause::operator_stop) : ModuleStatus::stale;
}

void StationRuntime::settle(std::chrono::milliseconds limit) noexcept
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!idle() && std::chrono::steady_clock::now() < deadline)
    {
        step();
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    step();
}

ModuleStatus StationRuntime::close() noexcept
{
    auto& state = *mState;
    if (!state.present())
    {
        return ModuleStatus::ok;
    }
    const auto closed = state.registry.close_station(*state.module, state.session);
    if (!closed)
    {
        return closed.error();
    }
    state.closed = true;
    return ModuleStatus::ok;
}

SyncSide StationRuntime::modem_settings() const
{
    const auto& state = *mState;
    SyncSide side{};
    side.generation = state.record_generation;
    if (state.have_active)
    {
        side.known = true;
        side.record = state.active;
    }
    else if (state.read_empty || (state.have_snap && state.snap.scope.config_revision == 0U))
    {
        // The modem holds no record: it says so by an empty read, or by having no revision.
        side.known = state.have_snap;
    }
    return side;
}

StationCommandResult StationRuntime::apply_settings_durable(const station::Settings& settings)
{
    auto& state = *mState;
    if (!state.present() || !state.have_snap)
    {
        return {ModuleStatus::unavailable, module_unavailable};
    }
    if (state.pc_apply_correlation)
    {
        return {ModuleStatus::busy, "The settings are already being sent to the modem."};
    }
    auto want = settings;
    state.pc_apply_result.reset();
    station::StationRequestView apply{};
    apply.operation = station::Operation::apply_settings;
    apply.apply_mode = station::ApplyMode::durable;
    apply.candidate = &want;
    const auto sent = state.submit(apply);
    if (!sent)
    {
        return {sent.error(), "The settings could not be sent to the modem."};
    }
    state.pc_apply_correlation = *sent;
    state.pump();
    return {ModuleStatus::ok, {}};
}

std::optional<SyncApplyResult> StationRuntime::take_settings_apply_result()
{
    return std::exchange(mState->pc_apply_result, std::nullopt);
}

void StationRuntime::reread_modem_settings() noexcept
{
    mState->active_seen = 0U;
}

ModemRadioView StationRuntime::modem_radio() const
{
    return mState->radio.view();
}

std::uint64_t StationRuntime::modem_radio_revision() const noexcept
{
    return mState->radio.view().revision;
}

void StationRuntime::refresh_modem_radio() noexcept
{
    auto& state = *mState;
    const auto before = state.radio.view().revision;
    state.radio.refresh();
    if (state.radio.view().revision != before)
    {
        ++state.generation;
    }
}

StationCommandResult StationRuntime::apply_modem_radio(const station::RadioSetup& setup, std::uint64_t edit_scope)
{
    auto& state = *mState;
    if (!state.present() || !state.remote_station)
    {
        return {ModuleStatus::unsupported, "This run uses the station on this PC. Its radio is set up on this page, not on a modem."};
    }
    auto refusal = state.radio.apply(setup, edit_scope);
    ++state.generation;
    if (!refusal.empty())
    {
        return {ModuleStatus::unavailable, std::move(refusal)};
    }
    return {ModuleStatus::ok, {}};
}

ModuleStatus StationRuntime::rebind(std::optional<ModuleId> module, std::filesystem::path plan_path, std::filesystem::path exchange_history_path, bool durable_store, bool remote)
{
    if (mState->present())
    {
        return ModuleStatus::busy;
    }
    auto& registry = mState->registry;
    const auto session = mState->session;
    auto& host = mState->host;
    // The old state goes first: its history writer lets go of the file the new one opens.
    mState.reset();
    mState = std::make_unique<State>(registry, module, session, host, std::move(plan_path), std::move(exchange_history_path), durable_store);
    set_remote(remote);
    return ModuleStatus::ok;
}

} // namespace modem_app::terminal
