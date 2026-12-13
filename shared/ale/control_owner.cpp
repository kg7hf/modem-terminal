/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/ale/control_owner.hpp"

#include "shared/ale/link_policy.hpp"

#include <algorithm>
#include <limits>
#include <system_error>
#include <utility>

namespace modem_app
{

[[nodiscard]] HostSessionError copy_ale_control_error(Status status) noexcept
{
    HostSessionError error{};
    error.code = status.code;
    const std::string_view message{status.message != nullptr ? status.message : "unspecified"};
    std::copy_n(message.begin(), std::min(message.size(), error.message.size() - 1U), error.message.begin());
    return error;
}

[[nodiscard]] HostSessionError consume_outcome(AleReceiveService& service, HostRequestToken token) noexcept
{
    auto outcome = copy_ale_control_error({StatusCode::internal_error, "ALE service did not report the request outcome"});

    for (;;)
    {
        const auto event = service.poll_control_event();

        if (!event)
        {
            return event.error().code == StatusCode::unavailable ? outcome : copy_ale_control_error(event.error());
        }

        if (matches_ale_control_outcome(token, event.value()))
        {
            outcome = event.value().event.error;

            if (event.value().event.kind == HostSessionEventKind::cancelled && outcome.code == StatusCode::ok)
            {
                outcome = copy_ale_control_error({StatusCode::unavailable, "ALE request was cancelled"});
            }
        }
    }
}

[[nodiscard]] HostSessionError drain_source(AleReceiveService& service, HostRequestId request) noexcept
{
    if (service.can_destroy())
    {
        return {};
    }

    const auto session = service.snapshot().session;

    if (session.stop_retry_required)
    {
        const auto retried = service.retry_stop(session.stop_request);
        return retried.is_ok() ? consume_outcome(service, session.stop_request) : copy_ale_control_error(retried);
    }

    const auto stop = service.stop({session.configured_session, request});
    return stop ? consume_outcome(service, stop.value()) : copy_ale_control_error(stop.error());
}

[[nodiscard]] AleReplayProgress replay_progress(const AleReplaySnapshot& replay, bool stopped, bool failed) noexcept
{
    AleReplayState state{};

    switch (replay.phase)
    {
    case AleReplayPhase::no_file:
        state = AleReplayState::no_input;
        break;
    case AleReplayPhase::ready:
        state = stopped ? AleReplayState::stopped : failed ? AleReplayState::failed : AleReplayState::ready;
        break;
    case AleReplayPhase::running:
        state = AleReplayState::playing;
        break;
    case AleReplayPhase::paused:
        state = AleReplayState::paused;
        break;
    case AleReplayPhase::eof:
        state = AleReplayState::eof;
        break;
    case AleReplayPhase::cancelled:
        state = AleReplayState::cancelled;
        break;
    case AleReplayPhase::faulted:
        state = AleReplayState::failed;
        break;
    }

    return {state, replay.processed_samples, replay.total_samples, replay.error};
}

namespace
{

struct ScanPlan
{
    std::array<AleScanChannel, AleScanCoordinator::maximum_channels> channels{};
    std::size_t count{};
    std::chrono::milliseconds dwell{200};
};

[[nodiscard]] Status add_scan_channel(ScanPlan& plan, const AleStationProfile& profile, std::string_view channel_id) noexcept
{
    const auto channel = std::ranges::find(profile.channels, channel_id, &AleChannelProfile::id);

    if (channel == profile.channels.end() || !channel->receive_permitted || channel->mode != AleChannelMode::usb)
    {
        return {StatusCode::invalid_configuration, "Choose receive-enabled USB channels in Settings"};
    }

    if (plan.count >= plan.channels.size() || channel->id.size() >= AleChannelIdentity{}.size())
    {
        return {StatusCode::invalid_configuration, "Scan plan exceeds its channel or identity limit"};
    }

    auto& entry = plan.channels[plan.count++];
    std::ranges::copy(channel->id, entry.identity.begin());
    entry.frequency_hz = channel->frequency_hz;
    return Status::success();
}

[[nodiscard]] Result<ScanPlan> scan_plan(const AleStationProfile& profile, bool fixed) noexcept
{
    ScanPlan plan;

    if (fixed)
    {
        const auto status = add_scan_channel(plan, profile, profile.selected_channel_id);
        return status.is_ok() ? Result<ScanPlan>{plan} : Result<ScanPlan>{status};
    }

    const auto list = std::ranges::find(profile.scan_lists, profile.selected_scan_list_id, &AleScanListProfile::id);

    if (list == profile.scan_lists.end())
    {
        return Status{StatusCode::invalid_configuration, "Choose a default scan list in Settings"};
    }

    plan.dwell = std::chrono::milliseconds{list->dwell_ms};

    for (const auto& id : list->channel_ids)
    {
        const auto status = add_scan_channel(plan, profile, id);

        if (!status.is_ok())
        {
            return status;
        }
    }

    return plan;
}

std::optional<AleLiveInput> make_live_input(AleCaptureDevice* capture, const AleReceiveClock& clock) noexcept
{
    if (capture == nullptr)
    {
        return std::nullopt;
    }
    return std::optional<AleLiveInput>{std::in_place, *capture, clock};
}

} // namespace

AleControlOwner::AleControlOwner(const AleReceiveClock& clock, std::filesystem::path profile_path, bool preview, AleCaptureDevice* capture, AleRadioFactory* radios) noexcept
    : mProfilePath{std::move(profile_path)}, mPreview{preview}, mClock{clock}, mRadios{radios},
      mLive(make_live_input(capture, clock)), mInputSelector{mInput, mLive ? &*mLive : nullptr}, mService{mInputSelector, mClock}
{
}

Status AleControlOwner::prepare_replay(const std::filesystem::path& path, const AleReceiveProfileDraft& draft, AleReplayPacing pacing) noexcept
{
    if (mLive || draft.source != AleSourceKind::replay)
    {
        return {StatusCode::invalid_argument, "This preparation is for a replay-only ALE owner"};
    }
    if (!can_destroy() || mService.snapshot().profile.generation != 0U)
    {
        return {StatusCode::busy, "Prepare replay before running the ALE owner"};
    }
    const auto& native_path = path.native();
    if (native_path.empty() || native_path.find(std::filesystem::path::value_type{}) != native_path.npos)
    {
        return {StatusCode::invalid_argument, "Invalid ALE replay path"};
    }
    const auto valid = validate_ale_receive_profile(draft);
    if (!valid.is_ok())
    {
        return valid;
    }
    const auto selected = mInput.set_file(path, pacing);
    if (!selected.is_ok())
    {
        return selected;
    }
    const auto applied = mService.apply_profile(draft);
    if (!applied)
    {
        return applied.error();
    }
    mDirectReplay = true;
    mInputIdentity = mService.snapshot().profile.input_identity;
    mSelectedSource = AleSourceKind::replay;
    return Status::success();
}

HostSessionError AleControlOwner::start() noexcept
{
    if (mPath.empty() && !mDirectReplay)
    {
        return copy_ale_control_error({StatusCode::invalid_configuration, "Open a WAV file before starting replay"});
    }

    const auto profile = mService.snapshot().profile;
    if (profile.generation == 0U)
    {
        return copy_ale_control_error({StatusCode::invalid_configuration, "Apply an own ALE address in Settings before starting replay"});
    }

    mSelectedSource = AleSourceKind::replay;
    mReceiveLevel.reset();

    if (profile.source != AleSourceKind::replay || std::string_view{profile.input_identity.data()} != mInputIdentity.data())
    {
        const auto applied = mService.apply_profile(replay_draft(mStationProfile));

        if (!applied)
        {
            return copy_ale_control_error(applied.error());
        }
    }

    const auto drops_before = mService.snapshot().dropped_observations;
    const auto request = mService.start(mNextRequest++);

    if (request)
    {
        const auto active = mService.snapshot();
        mReport.reset({request.value().session, active.profile.generation}, drops_before);
    }

    mStopped = false;
    const auto result = request ? consume_outcome(mService, request.value()) : copy_ale_control_error(request.error());
    mFailed = result.code != StatusCode::ok;
    return result;
}

HostSessionError AleControlOwner::listen() noexcept
{
    if (mPreview || !mLive)
    {
        return copy_ale_control_error({StatusCode::unavailable, "Preview mode uses WAV input only"});
    }

    if (!mService.can_destroy())
    {
        return copy_ale_control_error({StatusCode::busy, "Stop and drain the active input before listening live"});
    }

    if (mStationProfile.own_address.empty())
    {
        return copy_ale_control_error({StatusCode::invalid_configuration, "Apply an own ALE address in Settings before listening"});
    }

    const auto channel = std::ranges::find(mStationProfile.channels, mStationProfile.selected_channel_id, &AleChannelProfile::id);
    if (channel != mStationProfile.channels.end() && !channel->receive_permitted)
    {
        return copy_ale_control_error({StatusCode::unavailable, "The selected channel does not permit receive"});
    }

    auto draft = replay_draft(mStationProfile);
    draft.source = AleSourceKind::live;
    draft.input_identity = mStationProfile.input_identity.empty() ? std::string_view{"default"} : std::string_view{mStationProfile.input_identity};
    const auto applied = mService.apply_profile(draft);

    if (!applied)
    {
        return copy_ale_control_error(applied.error());
    }

    mSelectedSource = AleSourceKind::live;
    mReceiveLevel.reset();
    const auto request = mService.start(mNextRequest++);
    return request ? consume_outcome(mService, request.value()) : copy_ale_control_error(request.error());
}

HostSessionError AleControlOwner::launch_scan(bool fixed) noexcept
{
    if (mPreview || !mLive || mRadios == nullptr)
    {
        return copy_ale_control_error({StatusCode::unavailable, "Preview mode uses WAV input only"});
    }

    if (!mService.can_destroy() || mRadio)
    {
        return copy_ale_control_error({StatusCode::busy, "Stop the active input before changing radio operation"});
    }

    const auto plan = scan_plan(mStationProfile, fixed);

    if (!plan)
    {
        return copy_ale_control_error(plan.error());
    }

    auto ports = mRadios->create(*mLive, mStationProfile.radio_identity);
    if (!ports)
    {
        return copy_ale_control_error(ports.error());
    }
    if (!ports.value())
    {
        return copy_ale_control_error({StatusCode::internal_error, "ALE radio factory returned no adapters"});
    }
    mRadio.emplace(std::move(ports).value(), *mLive, mClock);

    // A fresh local controller cannot infer the radio's RX state. Confirm
    // receive on the device before the scanner is allowed to tune.
    const auto receiving = mRadio->ports->confirm_receive();

    if (!receiving.is_ok())
    {
        mStopRequired = true;
        mLastScan = {.phase = AleScanPhase::faulted, .error = receiving};
        return copy_ale_control_error(receiving);
    }

    const auto& scan = plan.value();
    const auto configured_scan = mRadio->scan.configure(mStationProfile.own_address, std::span{scan.channels}.first(scan.count), scan.dwell);

    if (!configured_scan.is_ok())
    {
        mRadio.reset();
        return copy_ale_control_error(configured_scan);
    }

    const auto configured_link = mRadio->link.configure(mStationProfile.own_address);
    if (!configured_link.is_ok())
    {
        const auto stopped = stop_input();
        return stopped.code == StatusCode::ok ? copy_ale_control_error(configured_link) : stopped;
    }

    const auto received = listen();

    if (received.code != StatusCode::ok)
    {
        const auto drained = stop_input();
        return drained.code == StatusCode::ok ? received : drained;
    }

    mRadio->protocol_drops = mLive->dropped_protocol_observations();
    const auto started = mRadio->scan.start(AleSourceKind::live);

    if (!started.is_ok())
    {
        mLastScan = mRadio->scan.snapshot();
        const auto stopped = stop_input();
        return stopped.code == StatusCode::ok ? copy_ale_control_error(started) : stopped;
    }

    mRadio->hold_on_settle = fixed;
    mLastScan = {};
    return {};
}

bool AleControlOwner::stop_required() const noexcept
{
    const auto state = mService.snapshot().session;
    return mStopRequired || state.stop_retry_required || (state.resources_retained && state.phase == HostSessionPhase::faulted);
}

HostSessionError AleControlOwner::stop_input() noexcept
{
    mStopRequired = true;
    if (mRadio)
    {
        mLastScan = scan();
        // Close admission first so playback cleanup can retire without reopening
        // a capture device that is about to be stopped.
        mLive->close_channel_admission();
        const auto link_stopped = inhibit_link();
        const auto receiving = mRadio->ports->unkey();
        const auto scan_stopped = mRadio->scan.stop();

        if (!link_stopped.is_ok() || !receiving.is_ok() || !scan_stopped.is_ok())
        {
            const auto error = !receiving.is_ok() ? receiving : !link_stopped.is_ok() ? link_stopped : scan_stopped;
            mLastScan = {.phase = AleScanPhase::faulted, .error = error};
            return copy_ale_control_error(error);
        }
    }

    const auto result = drain_source(mService, mNextRequest++);

    if (result.code == StatusCode::ok && mRadio)
    {
        mRadio.reset();
        if (mLastScan.error.is_ok())
        {
            mLastScan = {};
        }

        const auto cleared = mLive->configure_channels({});
        mStopRequired = !cleared.is_ok();
        return copy_ale_control_error(cleared);
    }

    mStopRequired = result.code != StatusCode::ok;
    return result;
}

[[nodiscard]] std::uint32_t link_milliseconds(const AleReceiveClock& clock) noexcept
{
    // The protocol clock uses elapsed comparisons across 32-bit rollover.
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(clock.now().monotonic.time_since_epoch()).count());
}

AleLinkChannelState AleControlOwner::link_channel() const noexcept
{
    if (!mRadio || !mLastScan.error.is_ok())
    {
        return {};
    }

    const auto tuned = mRadio->scan.snapshot();
    const auto active = mService.snapshot().session.active_session;
    AleLinkChannelState channel{.session = active, .channel_generation = tuned.capture_tag, .live = active != 0U && mSelectedSource == AleSourceKind::live};

    if (!tuned.error.is_ok() || !tuned.confirmed || tuned.capture_tag == 0U)
    {
        return channel;
    }

    const auto permission = std::ranges::find(mStationProfile.channels, std::string_view{tuned.confirmed->identity.data()}, &AleChannelProfile::id);
    channel.confirmed_frequency_hz = tuned.confirmed->frequency_hz;
    channel.channel_tx_permitted = permission != mStationProfile.channels.end() && permission->receive_permitted && permission->transmit_permitted && permission->mode == AleChannelMode::usb &&
                                   permission->frequency_hz == tuned.confirmed->frequency_hz;
    channel.radio_ready = mRadio->ports->scan_radio().available();
    channel.output_ready = mRadio->playback.ready();
    channel.tx_enabled = mRadio->arm_requested && link_channel_ready(channel) && channel.output_ready;
    return channel;
}

Status AleControlOwner::sync_link() noexcept
{
    auto& station = *mRadio;
    const auto previous = station.link.snapshot();
    if (exchange_owns_channel(previous))
    {
        return Status::success();
    }

    const auto channel = link_channel();
    const auto bound = station.playback.bind_channel(channel);
    if (!bound.is_ok())
    {
        return bound;
    }

    const auto applied = station.link.set_channel(channel);
    if (!applied.is_ok())
    {
        return applied;
    }

    if (channel.session != previous.channel.session || channel.channel_generation != previous.channel.channel_generation)
    {
        station.directed_request = false;
    }

    // The requested policy survives settling and receive-only channels. Core
    // answer permission is recomputed only for a confirmed eligible channel.
    return synchronize_link_answer(station.link, station.answer_requested);
}

void AleControlOwner::observe_link_result(Status status, bool was_tx_enabled) noexcept
{
    auto& station = *mRadio;
    const auto link = station.link.snapshot();
    if (!status.is_ok() && ((was_tx_enabled && !link.channel.tx_enabled) || !link.cleanup.is_ok()))
    {
        station.arm_requested = false;
        station.answer_requested = false;
        mLive->set_protocol_observations(false);
    }
}

Status AleControlOwner::inhibit_link() noexcept
{
    auto& station = *mRadio;
    station.arm_requested = false;
    station.answer_requested = false;
    station.directed_request = false;
    mLive->set_protocol_observations(false);
    return station.link.stop();
}

void AleControlOwner::latch_link_input_fault(Status fault) noexcept
{
    // No link traffic can bypass a lost control observation or receiver. Close
    // the gate first and retain the shared owner if either cleanup step fails.
    mLive->close_channel_admission();
    const auto stopped = inhibit_link();
    const auto retired = stopped.is_ok() ? mRadio->scan.stop() : stopped;
    mLastScan = {.phase = AleScanPhase::faulted, .error = retired.is_ok() ? fault : retired};
}

void AleControlOwner::hold_link_channel() noexcept
{
    auto& station = *mRadio;
    const auto phase = station.scan.snapshot().phase;
    if (phase == AleScanPhase::scanning || phase == AleScanPhase::signal_hold)
    {
        const auto held = station.scan.hold();
        if (!held.is_ok())
        {
            latch_link_input_fault(held);
            return;
        }

        station.resume_after_link = true;
    }
}

Status AleControlOwner::resume_after_link() noexcept
{
    auto& station = *mRadio;
    if (!station.resume_after_link || exchange_owns_channel(station.link.snapshot()) || link_cleanup_retained(station.link.snapshot()))
    {
        return Status::success();
    }

    const auto resumed = station.scan.resume();
    if (resumed.is_ok())
    {
        station.resume_after_link = false;
    }
    return resumed;
}

// 50K view: Drive protocol and confirmed receive on their shared radio owner.
// Detailed view: Retire output before feeding RX and freeze scan ownership
// through each exchange. The portable controller owns the protocol state.
// 5th-grade view: Finish sending before listening, and stay on this channel.
void AleControlOwner::update_radio() noexcept
{
    if (!mRadio || !mLastScan.error.is_ok())
    {
        return;
    }

    auto& station = *mRadio;
    const auto now = link_milliseconds(mClock);
    if (const auto completion = station.playback.poll_completion())
    {
        const bool was_tx_enabled = station.link.snapshot().channel.tx_enabled;
        observe_link_result(station.link.on_transmit_complete(completion->token, completion->outcome, now), was_tx_enabled);
    }

    if (mLive->dropped_protocol_observations() != station.protocol_drops)
    {
        latch_link_input_fault({StatusCode::io_error, "ALE link observations were dropped; Stop and restart live receive"});
        return;
    }

    auto link = station.link.snapshot();
    if (link.pending_transmission || !link.cleanup.is_ok())
    {
        return;
    }

    if (link.channel.tx_enabled || exchange_owns_channel(link))
    {
        const auto capture = mLive->capture_health();
        if (!capture.is_ok() || !station.ports->scan_radio().available() || !station.playback.ready())
        {
            latch_link_input_fault(capture.is_ok() ? Status{StatusCode::io_error, "ALE link lost the radio or output path"} : capture);
            return;
        }
    }

    for (std::size_t i = 0U; i < AleReceiveService::observation_capacity; ++i)
    {
        const auto next = mLive->poll_protocol_observation();
        if (mLive->dropped_protocol_observations() != station.protocol_drops)
        {
            latch_link_input_fault({StatusCode::io_error, "ALE link observations were dropped; Stop and restart live receive"});
            return;
        }
        if (!next)
        {
            break;
        }

        const auto& event = next.value();
        const auto profile = mService.snapshot().profile;
        if (event.epoch.generation != profile.generation || event.epoch.session != link.channel.session || event.channel_generation != link.channel.channel_generation)
        {
            continue;
        }

        const bool was_idle = !exchange_owns_channel(link);
        observe_link_result(station.link.on_frame(event.frame, event.epoch.session, event.channel_generation, now, protocol_receive_report(event.local_quality)), link.channel.tx_enabled);
        link = station.link.snapshot();
        if (was_idle && exchange_owns_channel(link))
        {
            station.directed_request = false;
        }
        if (link.pending_transmission || !link.cleanup.is_ok())
        {
            break;
        }
    }

    observe_link_result(station.link.tick(now), link.channel.tx_enabled);
    link = station.link.snapshot();
    if (exchange_owns_channel(link))
    {
        hold_link_channel();
        return;
    }

    const auto resumed = resume_after_link();
    if (!resumed.is_ok())
    {
        latch_link_input_fault(resumed);
        return;
    }

    update_scan();
    const auto scan_state = scan();
    if (!scan_state.error.is_ok())
    {
        const auto inhibited = inhibit_link();
        mLastScan = scan_state;
        if (!inhibited.is_ok())
        {
            mLastScan.error = inhibited;
        }
        return;
    }

    const auto synced = sync_link();
    if (!synced.is_ok())
    {
        latch_link_input_fault(synced);
    }
}

HostSessionError AleControlOwner::execute_link(const AleControlCommand& command) noexcept
{
    if (mPreview || !mRadio)
    {
        return copy_ale_control_error({StatusCode::unavailable, "ALE linking requires a live scanner or Tune / Hold"});
    }

    auto& station = *mRadio;
    switch (command.action)
    {
    case AleControlAction::inhibit_link:
    case AleControlAction::cancel_link:
    {
        const auto released = inhibit_link();
        return copy_ale_control_error(released.is_ok() && mLastScan.error.is_ok() ? resume_after_link() : released);
    }
    default:
        break;
    }

    if (!mLastScan.error.is_ok())
    {
        return copy_ale_control_error(mLastScan.error);
    }

    if (mLive->dropped_protocol_observations() != station.protocol_drops)
    {
        latch_link_input_fault({StatusCode::io_error, "ALE link observations were dropped; Stop and restart live receive"});
        return copy_ale_control_error(mLastScan.error);
    }

    auto status = Status::success();
    const auto link = station.link.snapshot();

    switch (command.action)
    {
    case AleControlAction::arm_link:
    {
        if (!link_channel_ready(link_channel()) || exchange_owns_channel(link) || station.arm_requested || command.output_device[0] == '\0')
        {
            return copy_ale_control_error({StatusCode::unavailable, "TX enable needs a permitted confirmed channel and a named Settings playback device"});
        }

        status = station.playback.configure_device(command.output_device.data());
        if (status.is_ok() && !station.playback.ready())
        {
            status = {StatusCode::unavailable, "ALE playback is unavailable in this audio configuration"};
        }
        if (status.is_ok())
        {
            station.arm_requested = true;
            status = sync_link();
            if (status.is_ok() && !link_transmit_permitted(station.link.snapshot()))
            {
                status = {StatusCode::unavailable, "TX permission could not be confirmed"};
            }
            if (!status.is_ok())
            {
                station.arm_requested = false;
                const auto reconciled = sync_link();
                if (!reconciled.is_ok())
                {
                    latch_link_input_fault(reconciled);
                }
            }
            else
            {
                mLive->set_protocol_observations(true);
            }
        }
        break;
    }

    case AleControlAction::toggle_answer:
        status = station.link.set_answer_enabled(!station.answer_requested);
        if (status.is_ok())
        {
            station.answer_requested = !station.answer_requested;
        }
        break;

    case AleControlAction::call_link:
    case AleControlAction::call_lqa:
        if (station.scan.snapshot().phase != AleScanPhase::manual_hold)
        {
            return copy_ale_control_error({StatusCode::unavailable, "Hold a confirmed channel before calling"});
        }
        status = station.link.call(command.peer.data(), command.action == AleControlAction::call_lqa, link_milliseconds(mClock));
        if (status.is_ok())
        {
            station.directed_request = command.action == AleControlAction::call_lqa;
        }
        break;

    case AleControlAction::terminate_link:
        status = station.link.terminate();
        break;

    default:
        return copy_ale_control_error({StatusCode::invalid_argument, "Unknown ALE link command"});
    }

    observe_link_result(status, link.channel.tx_enabled);
    return copy_ale_control_error(status);
}

void AleControlOwner::update_scan() noexcept
{
    if (!mRadio || !mLastScan.error.is_ok())
    {
        return;
    }

    const auto ticked = mRadio->scan.tick();

    if (!ticked.is_ok())
    {
        // The coordinator snapshot exposes the fault and invalidates tuning.
        return;
    }

    if (mRadio->hold_on_settle && mRadio->scan.snapshot().phase == AleScanPhase::scanning)
    {
        const auto held = mRadio->scan.hold();

        if (held.is_ok())
        {
            mRadio->hold_on_settle = false;
        }
        else
        {
            mLastScan = {.phase = AleScanPhase::faulted, .error = held};
        }
    }
}

AleReceiveProfileDraft AleControlOwner::replay_draft(const AleStationProfile& configuration) const noexcept
{
    const auto channel = std::ranges::find(configuration.channels, configuration.selected_channel_id, &AleChannelProfile::id);
    const std::string_view identity = !mPath.empty() ? std::string_view{mInputIdentity.data()} : std::string_view{configuration.input_identity};
    const bool has_channel = channel != configuration.channels.end();
    return {configuration.own_address,
            AleSourceKind::replay,
            identity.empty() ? std::string_view{"No recording selected"} : identity,
            has_channel ? std::string_view{channel->id} : std::string_view{"Unspecified"},
            has_channel ? std::optional{channel->frequency_hz} : std::nullopt,
            {}};
}

HostSessionError AleControlOwner::restore() noexcept
{
    if (mProfilePath.empty())
    {
        return {};
    }

    std::error_code error;
    const bool exists = std::filesystem::exists(mProfilePath, error);

    if (error)
    {
        return copy_ale_control_error({StatusCode::io_error, "Could not access the saved ALE profile"});
    }

    if (!exists)
    {
        return {};
    }

    const auto profile = load_ale_station_profile(mProfilePath);
    return profile ? apply(profile.value(), false) : copy_ale_control_error(profile.error());
}

// 50K view: Validate one stopped draft, save it, then publish it as active.
// Detailed view: Only the worker can configure a drained service. Check both
// profile validators and the control epoch before the atomic disk replacement,
// so no known apply error can advance the disk copy independently of the view.
// 5th-grade view: Keep the old settings if checking or writing the new ones fails.
HostSessionError AleControlOwner::apply(const AleStationProfile& candidate, bool persist) noexcept
{
    const auto session = mService.snapshot();

    if (!mService.can_destroy() || mRadio || session.session.queued_events != 0U)
    {
        return copy_ale_control_error({StatusCode::busy, "Stop and drain input before applying a station profile"});
    }

    if (session.profile.generation == std::numeric_limits<AleConfigurationGeneration>::max() || session.session.configured_session == std::numeric_limits<HostSessionId>::max())
    {
        return copy_ale_control_error({StatusCode::unavailable, "ALE configuration epochs exhausted"});
    }

    const auto valid = validate_ale_station_profile(candidate);

    if (!valid.is_ok())
    {
        return copy_ale_control_error(valid);
    }

    if (candidate.radio_policy || std::ranges::any_of(candidate.scan_lists, [](const auto& list) { return list.group_policy.has_value(); }))
    {
        return copy_ale_control_error({StatusCode::unavailable, "Open profiles with scan group or radio operating policies in standalone Modem Terminal"});
    }

    const auto draft = replay_draft(candidate);
    const auto receive_valid = validate_ale_receive_profile(draft);

    if (!receive_valid.is_ok())
    {
        return copy_ale_control_error(receive_valid);
    }

    if (persist && !mProfilePath.empty())
    {
        const auto directory = mProfilePath.parent_path();

        if (!directory.empty())
        {
            std::error_code error;
            std::filesystem::create_directories(directory, error);

            if (error)
            {
                return copy_ale_control_error({StatusCode::io_error, "Could not create the ALE profile directory"});
            }
        }

        const auto saved = save_ale_station_profile(mProfilePath, candidate);

        if (!saved.is_ok())
        {
            return copy_ale_control_error(saved);
        }
    }
    else if (persist && !mPreview)
    {
        return copy_ale_control_error({StatusCode::unavailable, "The ALE profile location is unavailable"});
    }

    const auto applied = mService.apply_profile(draft);

    if (!applied)
    {
        return copy_ale_control_error(applied.error());
    }

    mStationProfile = candidate;
    return {};
}

// 50K view: The owner executes one control action at a time.
// Detailed view: Physical paths stay on the replay adapter side; the receiver
// profile records only a display identity. Every start/stop reports its outcome
// before the next request or source replacement.
// 5th-grade view: The player does the work and returns the result.
HostSessionError AleControlOwner::execute(const AleControlCommand& command) noexcept
{
    switch (command.action)
    {
    case AleControlAction::restore:
        return restore();

    case AleControlAction::apply:
        return apply(command.profile, true);

    case AleControlAction::open:
    {
        if (!mService.can_destroy() || mRadio)
        {
            return copy_ale_control_error({StatusCode::busy, "Stop and drain replay before changing its recording"});
        }

        const auto selected = mInput.set_file(command.path);
        if (selected.is_ok())
        {
            mSelectedSource = AleSourceKind::replay;
            mLastScan = {};
            mReport = {};
            mReceiveLevel.reset();
            mInputIdentity = command.recording_name;
            mPath = command.path;
            mStopped = false;
            mFailed = false;
        }

        return copy_ale_control_error(selected);
    }

    case AleControlAction::listen:
        if (mRadio)
        {
            return copy_ale_control_error({StatusCode::busy, "Stop radio operation before starting untagged live receive"});
        }

        return listen();

    case AleControlAction::start_scan:
    case AleControlAction::tune_hold:
        return launch_scan(command.action == AleControlAction::tune_hold);

    case AleControlAction::hold_scan:
    case AleControlAction::resume_scan:
        if (mPreview || !mRadio || !mLastScan.error.is_ok() || exchange_owns_channel(mRadio->link.snapshot()))
        {
            return copy_ale_control_error({StatusCode::unavailable, "Hold or resume requires a healthy live radio scan"});
        }

        return copy_ale_control_error(command.action == AleControlAction::hold_scan ? mRadio->scan.hold() : mRadio->scan.resume());

    case AleControlAction::arm_link:
    case AleControlAction::inhibit_link:
    case AleControlAction::toggle_answer:
    case AleControlAction::call_link:
    case AleControlAction::call_lqa:
    case AleControlAction::terminate_link:
    case AleControlAction::cancel_link:
        return execute_link(command);

    case AleControlAction::compare_replay:
    {
        if (mSelectedSource != AleSourceKind::replay)
        {
            return copy_ale_control_error({StatusCode::unavailable, "Select WAV replay before comparing a call"});
        }

        const auto result = mReport.compare({command.expected.origin.data(), command.expected.destination.data()});

        if (!result)
        {
            return copy_ale_control_error(result.error());
        }

        return result.value() ? HostSessionError{} : copy_ale_control_error({StatusCode::invalid_configuration, "Replay call did not match expected addresses"});
    }

    case AleControlAction::export_replay:
    {
        const auto summary = replay_summary();

        if (mRadio || mSelectedSource != AleSourceKind::replay || summary.epoch.session == 0U || summary.phase == AleReplayPhase::running || summary.phase == AleReplayPhase::paused)
        {
            return copy_ale_control_error({StatusCode::unavailable, "Finish or stop replay before exporting its result"});
        }

        return copy_ale_control_error(write_ale_replay_report(command.path, summary));
    }

    case AleControlAction::set_level:
    {
        if (mPreview || !mLive || mSelectedSource != AleSourceKind::live || mService.can_destroy())
        {
            return copy_ale_control_error({StatusCode::unavailable, "Start live receive before adjusting RX gain"});
        }

        const auto level = mLive->set_receive_level(command.receive_level);

        if (!level)
        {
            return copy_ale_control_error(level.error());
        }

        mReceiveLevel = level.value();
        return {};
    }

    case AleControlAction::start:
        if (mRadio)
        {
            return copy_ale_control_error({StatusCode::busy, "Stop radio operation before starting replay"});
        }

        return start();

    case AleControlAction::pause:
    case AleControlAction::resume:
        return copy_ale_control_error(mInput.set_paused(command.action == AleControlAction::pause));

    case AleControlAction::stop:
    case AleControlAction::restart:
    {
        const auto stopped = stop_input();

        if (stopped.code != StatusCode::ok)
        {
            return stopped;
        }

        mStopped = true;
        mFailed = false;
        return command.action == AleControlAction::restart ? start() : stopped;
    }
    }

    return copy_ale_control_error({StatusCode::internal_error, "Unknown ALE control command"});
}

} // namespace modem_app
