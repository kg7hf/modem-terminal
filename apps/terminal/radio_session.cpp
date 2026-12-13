/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "radio_session.hpp"

#include "identity.hpp"

#include <algorithm>
#include <utility>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] RadioSessionPhase phase_of(RadioLinkState state) noexcept
{
    switch (state)
    {
    case RadioLinkState::disconnected:
        return RadioSessionPhase::disconnected;
    case RadioLinkState::connecting:
        return RadioSessionPhase::connecting;
    case RadioLinkState::receive_confirmed:
        return RadioSessionPhase::receive_confirmed;
    case RadioLinkState::transmit_confirmed:
        return RadioSessionPhase::transmit_confirmed;
    case RadioLinkState::unknown:
        return RadioSessionPhase::unknown;
    case RadioLinkState::preparing_transmit:
        return RadioSessionPhase::preparing_transmit;
    }
    return RadioSessionPhase::unknown;
}

} // namespace

RadioSession::RadioSession(ModuleRegistry& registry, std::filesystem::path provider) noexcept
    : mRegistry{registry}, mProvider{std::move(provider)}
{
    mState.phase = mProvider.empty() ? RadioSessionPhase::no_provider : RadioSessionPhase::disconnected;
}

RadioSession::~RadioSession() noexcept
{
    // Best effort: a held link still gets its receive recovery and close. A
    // provider that is still busy, or a failure here, leaves the entry to the
    // registry's own checked shutdown.
    static_cast<void>(disconnect());
}

ModuleStatus RadioSession::set_endpoint(std::string_view device, std::uint32_t baud, bool use_tuner, RadioModel model, RadioAudioPath audio_path) noexcept
{
    if (mProvider.empty())
    {
        return ModuleStatus::unavailable;
    }
    if (holds_link())
    {
        return ModuleStatus::busy;
    }
    RadioEndpoint endpoint{};
    // The device name must leave room for its terminator; the provider
    // checks the rest of the endpoint before it binds anything.
    if (device.empty() || device.size() >= endpoint.device.size())
    {
        return ModuleStatus::invalid;
    }
    std::ranges::copy(device, endpoint.device.begin());
    endpoint.baud = baud;
    endpoint.use_tuner = use_tuner;
    endpoint.model = model;
    endpoint.audio_path = audio_path;
    mState.endpoint = endpoint;
    return ModuleStatus::ok;
}

ModuleStatus RadioSession::connect() noexcept
{
    if (mProvider.empty())
    {
        return ModuleStatus::unavailable;
    }
    if (holds_link())
    {
        return mState.phase == RadioSessionPhase::stopping || mState.phase == RadioSessionPhase::cleanup_pending ? ModuleStatus::busy : ModuleStatus::ok;
    }
    if (!mState.endpoint)
    {
        return ModuleStatus::invalid;
    }
    const SessionStamp session{detail::issue_identity(), 1U};
    if (session.session == 0U)
    {
        return ModuleStatus::unavailable;
    }
    const auto loaded = mRegistry.load(mProvider);
    if (!loaded)
    {
        return loaded.error();
    }
    mModule = *loaded;
    mSession = session;
    mState.requested_hz.reset();
    mState.confirmed_hz.reset();
    mState.in_flight.reset();
    mState.transmit_limit_expired = false;
    mState.fault = ModuleStatus::ok;
    mState.diagnostic = {};

    // Create claims the radio; another holder makes it busy. Configure binds
    // the endpoint with no I/O, and Start admits the provider's open.
    auto status = mRegistry.create(mModule, mSession, ModuleRole::radio);
    if (status == ModuleStatus::ok)
    {
        status = mRegistry.configure_radio(mModule, mSession, *mState.endpoint);
    }
    if (status == ModuleStatus::ok)
    {
        status = mRegistry.start(mModule);
    }
    if (status == ModuleStatus::ok)
    {
        mState.phase = RadioSessionPhase::connecting;
        step();
        return ModuleStatus::ok;
    }
    note_diagnostic();
    // Whatever the failed step left is retired by the checked close alone.
    // A provider that cannot close yet leaves stopping or cleanup_pending.
    static_cast<void>(disconnect());
    return status;
}

void RadioSession::step() noexcept
{
    if (!holds_link() || mState.phase == RadioSessionPhase::stopping || mState.phase == RadioSessionPhase::cleanup_pending)
    {
        return;
    }
    const auto snapshot = mRegistry.radio_snapshot(mModule, mSession);
    if (!snapshot)
    {
        mState.phase = RadioSessionPhase::unknown;
        mState.confirmed_hz.reset();
        return;
    }
    // A new asynchronous fault (a failed open, a watchdog recovery that
    // failed) brings the radio's own diagnostic with it.
    if (snapshot->fault != ModuleStatus::ok && snapshot->fault != mState.fault)
    {
        note_diagnostic();
    }
    else if (snapshot->fault == ModuleStatus::ok && mState.fault != ModuleStatus::ok && (snapshot->state == RadioLinkState::receive_confirmed || snapshot->state == RadioLinkState::transmit_confirmed))
    {
        // A proven recovery supersedes the fault, even before its completion
        // is polled. Admission alone never clears a retained diagnostic.
        mState.diagnostic = {};
    }
    mState.phase = phase_of(snapshot->state);
    mState.confirmed_hz = snapshot->confirmed ? std::optional<std::uint64_t>{snapshot->confirmed->frequency_hz} : std::nullopt;
    mState.in_flight = snapshot->in_flight;
    mState.transmit_limit_expired = snapshot->transmit_limit_expired;
    mState.capabilities = snapshot->capabilities;
    mState.fault = snapshot->fault;
}

ModuleResult<RadioTicket> RadioSession::submit(const RadioRequest& request) noexcept
{
    if (!holds_link() || mState.phase == RadioSessionPhase::stopping || mState.phase == RadioSessionPhase::cleanup_pending)
    {
        return std::unexpected{ModuleStatus::invalid};
    }
    const auto ticket = mRegistry.submit_radio(mModule, mSession, request);
    if (!ticket)
    {
        note_diagnostic();
        return ticket;
    }
    if (request.operation == RadioOperation::tune_usb)
    {
        mState.requested_hz = request.frequency_hz;
    }
    // Admission itself can change what the radio may be trusted with (an
    // unkey ends a transmit claim at once), so copy the snapshot now.
    step();
    return ticket;
}

ModuleResult<std::optional<RadioCompletion>> RadioSession::poll() noexcept
{
    if (!holds_link() || mState.phase == RadioSessionPhase::cleanup_pending)
    {
        return std::unexpected{ModuleStatus::invalid};
    }
    const auto completion = mRegistry.poll_radio_operation(mModule, mSession);
    if (!completion)
    {
        note_diagnostic();
        return completion;
    }
    if (completion->has_value())
    {
        if ((*completion)->status != ModuleStatus::ok)
        {
            note_diagnostic();
        }
        step();
        if ((*completion)->status == ModuleStatus::ok && mState.fault == ModuleStatus::ok &&
            (mState.phase == RadioSessionPhase::receive_confirmed || mState.phase == RadioSessionPhase::transmit_confirmed))
        {
            // A successful current operation also supersedes a prior rejected
            // request. Keep an active fault or checked-cleanup error visible.
            mState.diagnostic = {};
        }
    }
    return completion;
}

ModuleStatus RadioSession::cancel_key(RadioTicket ticket) noexcept
{
    if (!holds_link() || mState.phase == RadioSessionPhase::stopping || mState.phase == RadioSessionPhase::cleanup_pending)
    {
        return ModuleStatus::invalid;
    }
    return mRegistry.cancel_radio_key(mModule, mSession, ticket);
}

ModuleStatus RadioSession::disconnect() noexcept
{
    if (!holds_link())
    {
        return ModuleStatus::ok;
    }
    const auto status = mRegistry.close(mModule);
    if (status == ModuleStatus::ok || status == ModuleStatus::stale)
    {
        mModule = {};
        mSession = {};
        mState.phase = RadioSessionPhase::disconnected;
        mState.capabilities = {};
        mState.requested_hz.reset();
        mState.confirmed_hz.reset();
        mState.in_flight.reset();
        return ModuleStatus::ok;
    }
    // From here on nothing about the radio is trusted until it closes.
    mState.confirmed_hz.reset();
    if (status == ModuleStatus::busy)
    {
        mState.phase = RadioSessionPhase::stopping;
        return status;
    }
    // The same instance keeps the claim and the port; only this owner's
    // next disconnect can retire them.
    note_diagnostic();
    mState.phase = RadioSessionPhase::cleanup_pending;
    return status;
}

void RadioSession::note_diagnostic() noexcept
{
    mState.diagnostic = mRegistry.diagnostics().last;
}

} // namespace modem_app::terminal
