/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "modem_radio_session.hpp"

#include <atomic>
#include <utility>

namespace modem_app::terminal
{

namespace
{

// Edit scopes are numbered across every session object of the process, so a
// setup drawn up before the station moved or the runtime was rebuilt can never
// carry the number of a later scope.
[[nodiscard]] std::uint64_t next_edit_scope() noexcept
{
    static std::atomic<std::uint64_t> last{0U};
    return ++last;
}

// After a setup the modem saved, the binding is read this many more times,
// 1, 2, 4 and 8 seconds apart. No read ends them early: the modem's radio
// service acts on the setup after the answer, publishes nothing when it has,
// and reports a binding that names no setup.
constexpr unsigned follow_up_reads = 4U;
constexpr std::uint64_t first_follow_up_ms = 1'000U;
// A request the provider would not take is not offered again before this.
constexpr std::uint64_t retry_ms = 1'000U;

[[nodiscard]] std::string said(const station::Outcome& outcome, std::string_view lead, std::string_view otherwise)
{
    if (outcome.diagnostic.empty())
    {
        return std::string{otherwise};
    }
    std::string text{lead};
    text += outcome.diagnostic.view();
    if (!text.ends_with('.'))
    {
        text += '.'; // The modem's own words come without a full stop; the provider's with one.
    }
    return text;
}

// Why the modem does not admit a radio change now, from its own typed reason.
[[nodiscard]] std::string inhibit_text(station::Inhibit inhibit)
{
    switch (inhibit)
    {
    case station::Inhibit::busy:
        return "The modem is receiving, scanning or transmitting. Stop ALE receive, the scan and any transmission, then apply the radio setup.";
    case station::Inhibit::runtime_fault:
        return "This board has nowhere to save a radio setup.";
    default:
        break;
    }
    return "The modem does not admit a radio change now (reason " + std::to_string(std::to_underlying(inhibit)) + ").";
}

} // namespace

std::string_view modem_radio_not_offered_text() noexcept
{
    return "This modem does not offer its radio setup over the connection: its firmware is from before that (ALE1 1.1), or the board has no radio to choose. "
           "Nothing here can be changed, and the radio controls of this PC do not stand in for the modem's.";
}

ModemRadioSession::ModemRadioSession()
{
    mView.apply_blocked = blocked();
}

ModemRadioStep ModemRadioSession::observe(const ModemRadioLink& link, std::uint64_t now_ms)
{
    // A request returned last turn and never answered was not sent: what it was
    // for is still due.
    mAsked = ModemRadioStep::Kind::none;
    if (!link.connected)
    {
        if (mBound)
        {
            leave();
        }
        return {};
    }
    if (!mBound || link.binding != mLink.binding || link.station_epoch != mLink.station_epoch)
    {
        if (mBound)
        {
            leave();
        }
        enter(link);
    }
    if (!mLink.can_read)
    {
        return {};
    }
    settle_follow_ups(now_ms);
    if (mReadCorrelation || mApplyCorrelation || now_ms < mNotBefore)
    {
        return {}; // One request at a time, and none again right after a refusal.
    }
    if (mPendingApply)
    {
        mAsked = ModemRadioStep::Kind::apply;
        return {ModemRadioStep::Kind::apply, *mPendingApply};
    }
    if (mDirty)
    {
        mAsked = ModemRadioStep::Kind::read;
        return {ModemRadioStep::Kind::read, {}};
    }
    return {};
}

void ModemRadioSession::sent(ModemRadioStep::Kind kind, std::uint64_t correlation)
{
    if (kind != mAsked || kind == ModemRadioStep::Kind::none)
    {
        return;
    }
    mAsked = ModemRadioStep::Kind::none;
    if (kind == ModemRadioStep::Kind::read)
    {
        mReadCorrelation = correlation;
        mDirty = false; // Anything that asks from here on makes one more read.
    }
    else
    {
        mApplyCorrelation = correlation;
        mPendingApply.reset();
    }
    touch();
}

void ModemRadioSession::not_sent(ModemRadioStep::Kind kind, std::string_view reason, std::uint64_t now_ms)
{
    if (kind != mAsked || kind == ModemRadioStep::Kind::none)
    {
        return;
    }
    mAsked = ModemRadioStep::Kind::none;
    if (kind == ModemRadioStep::Kind::read)
    {
        mNotBefore = now_ms + retry_ms; // Still due; asked again after a pause.
        return;
    }
    // A setup that could not be sent is the operator's to send again, not this
    // class's to repeat.
    mPendingApply.reset();
    refuse(reason.empty() ? std::string{"The setup could not be sent to the modem. Nothing was changed."} : std::string{reason});
}

void ModemRadioSession::result(const station::StationCommandResult& result, std::uint64_t now_ms)
{
    if (!mBound || result.binding != mLink.binding)
    {
        return; // An answer from another session says nothing of this one.
    }
    if (mReadCorrelation && *mReadCorrelation == result.correlation)
    {
        if (station::is_terminal(result.outcome.phase))
        {
            mReadCorrelation.reset();
            take_read(result);
        }
    }
    else if (mApplyCorrelation && *mApplyCorrelation == result.correlation)
    {
        take_apply(result, now_ms);
    }
}

void ModemRadioSession::config_changed() noexcept
{
    if (mBound && mLink.can_read && !mDirty)
    {
        mDirty = true;
        touch();
    }
}

void ModemRadioSession::refresh() noexcept
{
    config_changed(); // The same one read, whoever asked for it.
}

std::string ModemRadioSession::apply(const station::RadioSetup& setup, std::uint64_t edit_scope)
{
    if (!mBound)
    {
        refuse("Connect to the modem to set up its radio.");
        return mView.apply_message;
    }
    if (!mLink.can_apply)
    {
        refuse(std::string{modem_radio_not_offered_text()});
        return mView.apply_message;
    }
    if (mPendingApply || mApplyCorrelation)
    {
        // The setup on its way keeps its own account; this one is only turned away.
        return "A radio setup is already on its way to the modem.";
    }
    if (edit_scope != mView.edit_scope)
    {
        refuse("The modem's session has changed since this setup was drawn up. Look at what the modem offers now and apply again.");
        return mView.apply_message;
    }
    if (!mView.have_info)
    {
        refuse("The modem's radio information has not been read yet.");
        return mView.apply_message;
    }
    if (!mView.info.apply_available)
    {
        // The reason is as old as the last read, so the records are read again
        // and the next press is judged on what the modem says then.
        mDirty = true;
        refuse(inhibit_text(mView.info.apply_inhibit) + " The modem's state is being read again.");
        return mView.apply_message;
    }
    const auto errors = station::check_radio_setup(setup, mView.info.catalog.values());
    if (!errors.empty())
    {
        refuse("The setup does not fit the modem's catalog. Nothing was sent.");
        mView.apply_errors = errors;
        return mView.apply_message;
    }
    mPendingApply = setup;
    mView.apply_phase = ModemRadioApplyPhase::sending;
    mView.apply_message = "Sending the setup to the modem.";
    mView.apply_errors = {};
    touch();
    return {};
}

void ModemRadioSession::enter(const ModemRadioLink& link)
{
    mBound = true;
    mLink = link;
    mView.edit_scope = next_edit_scope();
    mView.have_info = false;
    mView.info = {};
    mView.read_fault.clear();
    mView.availability = link.can_read ? ModemRadioAvailability::reading : ModemRadioAvailability::not_offered;
    mDirty = link.can_read; // The one read a new session begins with.
    mNotBefore = 0U;
    mFollowUps = 0U;
    mReadCorrelation.reset();
    mApplyCorrelation.reset();
    mPendingApply.reset();
    // An unknown outcome of the session before stays on the page until the
    // operator sends another setup: the records read now are what settles it.
    if (mView.apply_phase != ModemRadioApplyPhase::unknown)
    {
        mView.apply_phase = ModemRadioApplyPhase::none;
        mView.apply_message.clear();
        mView.apply_errors = {};
    }
    touch();
}

void ModemRadioSession::leave()
{
    const bool in_flight = mApplyCorrelation.has_value();
    const bool queued = mPendingApply.has_value();
    mBound = false;
    mLink = {};
    mView.edit_scope = next_edit_scope(); // What was drawn up on the old records is not sent to a later session.
    mView.have_info = false;
    mView.info = {};
    mView.read_fault.clear();
    mView.availability = ModemRadioAvailability::not_connected;
    mDirty = false;
    mNotBefore = 0U;
    mFollowUps = 0U;
    mReadCorrelation.reset();
    mApplyCorrelation.reset();
    mPendingApply.reset();
    mView.apply_errors = {};
    if (in_flight)
    {
        mView.apply_phase = ModemRadioApplyPhase::unknown;
        mView.apply_message = "The modem's session ended before it answered. The setup may or may not be saved: what the modem holds is read when it is connected again.";
    }
    else if (queued)
    {
        mView.apply_phase = ModemRadioApplyPhase::refused;
        mView.apply_message = "The modem's session ended before the setup was sent. Nothing was changed.";
    }
    else if (mView.apply_phase != ModemRadioApplyPhase::unknown)
    {
        mView.apply_phase = ModemRadioApplyPhase::none;
        mView.apply_message.clear();
    }
    touch();
}

void ModemRadioSession::touch()
{
    mView.reading = mBound && mLink.can_read && (mDirty || mReadCorrelation.has_value());
    mView.apply_blocked = blocked();
    mView.can_apply = mView.apply_blocked.empty();
    ++mView.revision;
}

void ModemRadioSession::refuse(std::string reason)
{
    mView.apply_phase = ModemRadioApplyPhase::refused;
    mView.apply_message = std::move(reason);
    mView.apply_errors = {};
    touch();
}

void ModemRadioSession::take_read(const station::StationCommandResult& result)
{
    if (result.outcome.phase == station::Phase::completed && result.radio)
    {
        mView.info = *result.radio;
        mView.have_info = true;
        ++mView.info_serial;
        mView.read_fault.clear();
        mView.availability = ModemRadioAvailability::known;
    }
    else
    {
        // Records read before stay on the page, marked by this fault. Nothing
        // reads again by itself: the operator's Refresh does.
        mView.read_fault = result.outcome.phase == station::Phase::unknown
                               ? std::string{"The modem did not answer the request for its radio information."}
                               : said(result.outcome, "The modem's radio information could not be read: ", "The modem's radio information could not be read.");
        if (!mView.have_info)
        {
            mView.availability = ModemRadioAvailability::unreadable;
        }
    }
    touch();
}

void ModemRadioSession::take_apply(const station::StationCommandResult& result, std::uint64_t now_ms)
{
    const auto& outcome = result.outcome;
    mView.apply_errors = {};
    switch (outcome.phase)
    {
    case station::Phase::accepted:
        mView.apply_phase = ModemRadioApplyPhase::accepted;
        mView.apply_message = "The modem accepted the setup and is saving it.";
        touch();
        return; // Not an ending: the modem has yet to say whether it was saved.
    case station::Phase::completed:
        mView.apply_phase = ModemRadioApplyPhase::completed;
        mView.apply_message = "The modem saved the setup and gave it to its radio service. Whether a radio answered is shown under the radio in use: it is read again over the next 15 seconds, and "
                              "after that with Read from the modem.";
        mFollowUps = follow_up_reads;
        mFollowUpDelay = first_follow_up_ms;
        mFollowUpDue = now_ms + mFollowUpDelay;
        break;
    case station::Phase::rejected:
    case station::Phase::cancelled:
        mView.apply_phase = ModemRadioApplyPhase::refused;
        mView.apply_message = outcome.status == station::Status::stale
                                  ? std::string{"The modem's station changed since the setup was drawn up. Nothing was changed: look at what the modem offers now and apply again."}
                                  : said(outcome, "The modem refused the setup: ", "The modem refused the setup. Nothing was changed.");
        mView.apply_errors = outcome.errors;
        break;
    case station::Phase::failed:
        mView.apply_phase = ModemRadioApplyPhase::failed;
        mView.apply_message = said(outcome, "The modem accepted the setup and could not save it: ", "The modem accepted the setup and could not save it. The saved setup is unchanged.");
        break;
    default:
        mView.apply_phase = ModemRadioApplyPhase::unknown;
        mView.apply_message = "The modem did not answer. The setup may or may not be saved: what the modem holds is being read again.";
        break;
    }
    // Every ending is followed by one read, so the page shows what the modem
    // holds and never what was hoped for.
    mApplyCorrelation.reset();
    mDirty = true;
    touch();
}

void ModemRadioSession::settle_follow_ups(std::uint64_t now_ms)
{
    if (mFollowUps == 0U || now_ms < mFollowUpDue)
    {
        return;
    }
    --mFollowUps;
    mFollowUpDelay *= 2U;
    mFollowUpDue = now_ms + mFollowUpDelay;
    if (!mDirty)
    {
        mDirty = true;
        touch();
    }
}

std::string ModemRadioSession::blocked() const
{
    if (!mBound)
    {
        return "Connect to the modem to set up its radio.";
    }
    if (!mLink.can_apply)
    {
        return std::string{modem_radio_not_offered_text()};
    }
    if (mPendingApply || mApplyCorrelation)
    {
        return "A radio setup is on its way to the modem.";
    }
    if (!mView.have_info)
    {
        return mView.read_fault.empty() ? std::string{"The modem's radio information has not been read yet."} : mView.read_fault;
    }
    if (!mView.info.apply_available)
    {
        return inhibit_text(mView.info.apply_inhibit);
    }
    return {};
}

} // namespace modem_app::terminal
