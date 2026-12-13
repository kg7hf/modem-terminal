/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "icom_radio_module.hpp"
#include "shared/radio/radio_status.hpp"

#include <chrono>
#include <cstdio>

namespace modem_modules
{
namespace
{

using ::modem::common::Status;
using ::modem::common::StatusCode;
using modem_app::terminal::ConfirmedTune;
using modem_app::terminal::ModuleDiagnostic;
using modem_app::terminal::ModuleResult;
using modem_app::terminal::ModuleStatus;
using modem_app::terminal::RadioAudioPath;
using modem_app::terminal::RadioCompletion;
using modem_app::terminal::RadioEndpoint;
using modem_app::terminal::RadioLinkState;
using modem_app::terminal::RadioModel;
using modem_app::terminal::RadioOperation;
using modem_app::terminal::RadioRequest;
using modem_app::terminal::RadioSnapshot;
using modem_app::terminal::RadioTicket;
using modem_app::terminal::RoleViews;
using radio_control::Ft817AudioPath;
using radio_control::Ft817Configuration;
using radio_control::IcomCivConfiguration;
using radio_control::RadioControlState;

// The HF and 6 m range this radio covers through the CI-V tuning path.
constexpr std::uint64_t minimum_tune_hz = 1'800'000U;
constexpr std::uint64_t maximum_tune_hz = 54'000'000U;
// How often a keyed radio's transmit time is checked against the limit.
constexpr auto transmit_watch_interval = std::chrono::milliseconds{250};
constexpr Status preparation_budget_exceeded{StatusCode::timeout, "Radio preparation exceeds caller turnaround budget"};

[[nodiscard]] ModuleStatus map_status(const Status& status) noexcept
{
    switch (status.code)
    {
    case StatusCode::busy:
        return ModuleStatus::busy;
    case StatusCode::invalid_argument:
    case StatusCode::invalid_configuration:
        return ModuleStatus::invalid;
    case StatusCode::unavailable:
        return ModuleStatus::unavailable;
    default:
        return ModuleStatus::failed;
    }
}

// The whole owned endpoint value is validated before any byte replaces the
// configuration: a nonempty NUL-terminated device name that fits 31 bytes
// with a zeroed tail, and only the baud options the radio interface takes.
[[nodiscard]] bool valid_endpoint(const RadioEndpoint& endpoint) noexcept
{
    // Each radio takes its own serial speeds.
    const bool icom = endpoint.model == RadioModel::icom_ic9100 && (endpoint.baud == 9600U || endpoint.baud == 19200U);
    const bool yaesu = endpoint.model == RadioModel::yaesu_ft817 && (endpoint.baud == 4800U || endpoint.baud == 9600U || endpoint.baud == 38400U);
    const bool audio = endpoint.audio_path == RadioAudioPath::data_jack || endpoint.audio_path == RadioAudioPath::microphone_jack;

    if (endpoint.device[0] == '\0' || !(icom || yaesu) || !audio)
    {
        return false;
    }

    std::size_t terminator = endpoint.device.size();

    for (std::size_t index = 0U; index < endpoint.device.size(); ++index)
    {
        if (endpoint.device[index] == '\0')
        {
            terminator = index;
            break;
        }
    }

    if (terminator == endpoint.device.size())
    {
        return false;
    }

    for (std::size_t index = terminator; index < endpoint.device.size(); ++index)
    {
        if (endpoint.device[index] != '\0')
        {
            return false;
        }
    }

    return true;
}

} // namespace

IcomRadioModule::IcomRadioModule(radio_control::SerialLink& link) noexcept : mLink{link}, mCiv{link, mClock}, mYaesu{link, mClock}
{
    mSnapshot.capabilities = {.split_scan = true};
}

IcomRadioModule::~IcomRadioModule() noexcept
{
    // Release deletes only a drained instance, whose worker has already been
    // joined. Any other path still stops the worker before the members go.
    if (mWorker.joinable())
    {
        {
            const std::lock_guard<std::mutex> lock{mMutex};
            mStopRequested = true;
            mExit = true;
        }
        mWake.notify_all();
        mWorker.join();
    }
}

RoleViews IcomRadioModule::roles() noexcept
{
    return {.audio = nullptr, .radio = this};
}

ModuleDiagnostic IcomRadioModule::diagnostic() const noexcept
{
    const std::lock_guard<std::mutex> lock{mMutex};
    return mDiagnostic;
}

void IcomRadioModule::note_diagnostic_locked(const Status& status) noexcept
{
    mDiagnostic = {};
    static_cast<void>(std::snprintf(mDiagnostic.text.data(), mDiagnostic.text.size(), "%s", status.message == nullptr ? "" : status.message));
    mSnapshot.fault = map_status(status);
}

void IcomRadioModule::complete_locked(const Transaction& transaction, ModuleStatus status, std::optional<ConfirmedTune> confirmed) noexcept
{
    // The terminal copy stays until the control owner polls it; until then
    // submit is busy, so nothing can overwrite it.
    mCompletion = RadioCompletion{.ticket = transaction.ticket, .operation = transaction.request.operation, .status = status, .confirmed = confirmed};
    mSnapshot.in_flight.reset();
    if (transaction.request.operation == RadioOperation::key)
    {
        mKeyTicket.reset();
        mCancelKey = false;
    }
    mExecuting = false;
}

ModuleStatus IcomRadioModule::configure(const RadioEndpoint& endpoint) noexcept
{
    const std::lock_guard<std::mutex> lock{mMutex};

    // Created phase only: the endpoint is bound once, before Start.
    if (mStarted || mStopRequested || mDrained)
    {
        return ModuleStatus::invalid;
    }

    if (!valid_endpoint(endpoint))
    {
        return ModuleStatus::invalid;
    }

    // No worker exists yet, and configure does no I/O: the protocol owner
    // only records the endpoint.
    radio_control::Status configured{};
    if (endpoint.model == RadioModel::yaesu_ft817)
    {
        Ft817Configuration configuration{};
        configuration.enabled = true;
        configuration.port = endpoint.device;
        configuration.baud = endpoint.baud;
        configuration.audio_path = endpoint.audio_path == RadioAudioPath::microphone_jack ? Ft817AudioPath::mic_usb : Ft817AudioPath::data_jack_dig;
        configured = mYaesu.configure(configuration);
        mRadio = &mYaesu;
    }
    else
    {
        IcomCivConfiguration configuration{};
        configuration.enabled = true;
        configuration.port = endpoint.device;
        configuration.baud = endpoint.baud;
        configured = mCiv.configure(configuration);
        mRadio = &mCiv;
    }

    if (const Status accepted = modem_app::to_modem(configured); !accepted.is_ok())
    {
        note_diagnostic_locked(accepted);
        return map_status(accepted);
    }

    // Parking the transmit VFO and scanning on the other needs split and a VFO select; a radio without
    // them scans simplex.
    const auto capabilities = mRadio->capabilities();
    mSnapshot.capabilities = {.split_scan = capabilities.split && capabilities.vfo_select};

    // The station steps run over the chosen protocol owner; the endpoint says whether the tuner is switched.
    mControl.emplace(*mRadio, radio_control::ChannelControlConfiguration{.use_tuner = endpoint.use_tuner});
    mConfigured = true;
    return ModuleStatus::ok;
}

ModuleStatus IcomRadioModule::start() noexcept
{
    const std::lock_guard<std::mutex> lock{mMutex};

    if (mStarted || mStopRequested || mDrained)
    {
        return ModuleStatus::invalid;
    }

    if (!mConfigured)
    {
        return ModuleStatus::unavailable;
    }

    // Start admits the open and returns; the worker opens the port and
    // proves receive, and the snapshot reports the outcome.
    mStarted = true;
    mSnapshot.state = RadioLinkState::connecting;
    mWorker = std::thread{[this] { run(); }};
    return ModuleStatus::ok;
}

ModuleResult<RadioTicket> IcomRadioModule::submit(const RadioRequest& request) noexcept
{
    const std::lock_guard<std::mutex> lock{mMutex};

    if (!mStarted || mStopRequested || mDrained)
    {
        return std::unexpected{ModuleStatus::invalid};
    }

    // One transaction at a time, and its terminal copy must be collected
    // before the next is admitted.
    if (mQueued || mExecuting || mCompletion)
    {
        return std::unexpected{ModuleStatus::busy};
    }
    if (request.preparation_budget_ms != 0U && request.operation != RadioOperation::key)
    {
        return std::unexpected{ModuleStatus::invalid};
    }
    Transaction transaction{.ticket = {}, .request = request};

    switch (request.operation)
    {
    case RadioOperation::tune_usb:
        // Never retune a keyed or unproven radio; locally invalid input is
        // refused with no serial traffic and leaves the confirmation intact.
        if (mSnapshot.state != RadioLinkState::receive_confirmed || request.frequency_hz < minimum_tune_hz || request.frequency_hz > maximum_tune_hz)
        {
            return std::unexpected{ModuleStatus::invalid};
        }
        // Admitted: the prior confirmation is cleared before any side effect.
        mSnapshot.confirmed.reset();
        break;
    case RadioOperation::key:
        // Key only on a radio proven in receive on the channel the station
        // means to transmit on.
        if (mSnapshot.state != RadioLinkState::receive_confirmed || !mSnapshot.confirmed || mSnapshot.confirmed->frequency_hz != request.frequency_hz)
        {
            return std::unexpected{ModuleStatus::invalid};
        }
        if (request.preparation_budget_ms != 0U)
        {
            const auto budget = std::chrono::milliseconds{request.preparation_budget_ms};
            if (budget < radio_control::Radio::normal_transmit_settle)
            {
                note_diagnostic_locked(preparation_budget_exceeded);
                return std::unexpected{mSnapshot.fault};
            }
            transaction.preparation_deadline = std::chrono::steady_clock::now() + budget;
        }
        mSnapshot.transmit_limit_expired = false;
        mSnapshot.state = RadioLinkState::preparing_transmit;
        break;
    case RadioOperation::unkey:
        if (request.frequency_hz != 0U ||
            (mSnapshot.state != RadioLinkState::receive_confirmed && mSnapshot.state != RadioLinkState::transmit_confirmed && mSnapshot.state != RadioLinkState::unknown))
        {
            return std::unexpected{ModuleStatus::invalid};
        }
        transaction.uncertain = mSnapshot.state == RadioLinkState::unknown;
        // From the moment an unkey is admitted the radio no longer counts as
        // keyed, so no playback gate can act on a stale transmit state.
        if (mSnapshot.state == RadioLinkState::transmit_confirmed)
        {
            mSnapshot.state = RadioLinkState::unknown;
        }
        break;
    case RadioOperation::prepare_ale_scan:
        if (mSnapshot.state != RadioLinkState::receive_confirmed ||
            (request.frequency_hz != 0U && (request.frequency_hz < minimum_tune_hz || request.frequency_hz > maximum_tune_hz)))
        {
            return std::unexpected{ModuleStatus::invalid};
        }
        mSnapshot.confirmed.reset();
        break;
    case RadioOperation::end_ale_scan:
        if (request.frequency_hz != 0U ||
            (mSnapshot.state != RadioLinkState::receive_confirmed && mSnapshot.state != RadioLinkState::unknown))
        {
            return std::unexpected{ModuleStatus::invalid};
        }
        transaction.uncertain = mSnapshot.state == RadioLinkState::unknown;
        mSnapshot.confirmed.reset();
        break;
    default:
        return std::unexpected{ModuleStatus::invalid};
    }

    transaction.ticket = RadioTicket{mNextTicket++};
    if (request.operation == RadioOperation::key)
    {
        mKeyTicket = transaction.ticket;
    }
    mQueued = transaction;
    mSnapshot.in_flight = transaction.ticket;
    mWake.notify_all();
    return transaction.ticket;
}

ModuleResult<std::optional<RadioCompletion>> IcomRadioModule::poll_operation() noexcept
{
    const std::lock_guard<std::mutex> lock{mMutex};
    std::optional<RadioCompletion> completion = mCompletion;
    mCompletion.reset();
    return completion;
}

RadioSnapshot IcomRadioModule::snapshot() const noexcept
{
    const std::lock_guard<std::mutex> lock{mMutex};
    return mSnapshot;
}

ModuleStatus IcomRadioModule::cancel_key(RadioTicket ticket) noexcept
{
    const std::lock_guard<std::mutex> lock{mMutex};
    if (mKeyTicket == ticket)
    {
        mCancelKey = true;
        mWake.notify_all();
        return ModuleStatus::ok;
    }
    // A duplicate cancel may race a failed or canceled terminal copy. Once key
    // succeeded, its owner must unkey rather than cancel the completed ticket.
    return mCompletion && mCompletion->operation == RadioOperation::key && mCompletion->ticket == ticket &&
           mCompletion->status != ModuleStatus::ok
        ? ModuleStatus::ok : ModuleStatus::stale;
}

ModuleStatus IcomRadioModule::request_stop() noexcept
{
    {
        const std::lock_guard<std::mutex> lock{mMutex};
        mStopRequested = true;

        // A transaction admitted but not started is superseded: it never
        // reaches the radio, and its terminal copy says so.
        if (mQueued)
        {
            complete_locked(*mQueued, ModuleStatus::unavailable, std::nullopt);
            mQueued.reset();
        }

        // Stop ends any claim to a keyed radio at once; the worker's checked
        // recovery proves receive again before the port closes.
        if (mSnapshot.state == RadioLinkState::transmit_confirmed || mSnapshot.state == RadioLinkState::preparing_transmit)
        {
            mSnapshot.state = RadioLinkState::unknown;
        }

        // Never started: no port was opened and no worker exists.
        if (!mStarted && mCleanup == Cleanup::not_started)
        {
            mCleanup = Cleanup::closed;
        }
    }
    mWake.notify_all();
    return ModuleStatus::ok;
}

ModuleStatus IcomRadioModule::drain() noexcept
{
    {
        const std::lock_guard<std::mutex> lock{mMutex};

        if (!mStopRequested)
        {
            return ModuleStatus::invalid;
        }

        if (mDrained)
        {
            return ModuleStatus::ok;
        }

        switch (mCleanup)
        {
        case Cleanup::not_started:
        case Cleanup::running:
        case Cleanup::retry_requested:
            // The worker still owns the port: an in-flight transaction or
            // the recovery itself is running.
            return ModuleStatus::busy;
        case Cleanup::failed:
            // The same instance, claim and port stay. The worker retries the
            // part that failed; the next drain reports how that went.
            mCleanup = Cleanup::retry_requested;
            mWake.notify_all();
            return ModuleStatus::failed;
        case Cleanup::closed:
            break;
        }
    }

    // The worker returns once the port is closed.
    if (mWorker.joinable())
    {
        mWorker.join();
    }

    const std::lock_guard<std::mutex> lock{mMutex};
    mDrained = true;
    mSnapshot.state = RadioLinkState::disconnected;
    mSnapshot.confirmed.reset();
    return ModuleStatus::ok;
}

ModuleStatus IcomRadioModule::Release() noexcept
{
    {
        const std::lock_guard<std::mutex> lock{mMutex};
        if (!mDrained)
        {
            return ModuleStatus::busy;
        }
    }

    delete this;
    return ModuleStatus::ok;
}

void IcomRadioModule::run() noexcept
{
    open_on_worker();

    for (;;)
    {
        std::optional<Transaction> work{};
        bool clean_up = false;
        {
            std::unique_lock<std::mutex> lock{mMutex};
            const auto ready = [this]
            {
                return mQueued.has_value() || mExit ||
                       (mStopRequested && (mCleanup == Cleanup::not_started || mCleanup == Cleanup::retry_requested));
            };

            if (mMayTransmit)
            {
                static_cast<void>(mWake.wait_for(lock, transmit_watch_interval, ready));
            }
            else
            {
                mWake.wait(lock, ready);
            }

            if (mQueued && !mStopRequested)
            {
                work = mQueued;
                mQueued.reset();
                mExecuting = true;
            }
            else if (mStopRequested && (mCleanup == Cleanup::not_started || mCleanup == Cleanup::retry_requested))
            {
                mCleanup = Cleanup::running;
                clean_up = true;
            }
            else if (mExit)
            {
                return;
            }
        }

        if (work)
        {
            execute_on_worker(*work);
            continue;
        }

        if (clean_up)
        {
            cleanup_on_worker();
            const std::lock_guard<std::mutex> lock{mMutex};
            if (mCleanup == Cleanup::closed || mExit)
            {
                return;
            }
            continue;
        }

        watch_transmit_on_worker();
    }
}

void IcomRadioModule::open_on_worker() noexcept
{
    // The first transaction opens the one endpoint and confirms receive by the
    // unconditional TX-OFF plus state read-back: it releases a radio a killed
    // run left keyed, and it proves the port before anything else.
    const Status confirmed = modem_app::to_modem(radio().force_unkey());
    const bool uncertain = radio().state() == RadioControlState::unknown;

    const std::lock_guard<std::mutex> lock{mMutex};

    if (confirmed.is_ok())
    {
        mSnapshot.state = RadioLinkState::receive_confirmed;
        mSnapshot.fault = ModuleStatus::ok;
        return;
    }

    note_diagnostic_locked(confirmed);

    if (uncertain)
    {
        // Protocol I/O happened and did not confirm RX: keep the uncertainty;
        // only an unkey or the cleanup's checked recovery resolves it.
        mSnapshot.state = RadioLinkState::unknown;
        return;
    }

    // The open itself failed before any usable protocol operation. Whatever
    // handle remains is retired by the cleanup's checked close alone, with no
    // serial writes.
    mOpenFailed = true;
    mSnapshot.state = RadioLinkState::disconnected;
}

void IcomRadioModule::key_on_worker(const Transaction& transaction) noexcept
{
    using Clock = std::chrono::steady_clock;
    constexpr auto settle = radio_control::Radio::normal_transmit_settle;
    const auto deadline = transaction.preparation_deadline.value_or(Clock::time_point::max());
    const auto can_settle = [&] { return Clock::now() + settle <= deadline; };
    {
        const std::lock_guard<std::mutex> lock{mMutex};
        if (mCancelKey || mStopRequested)
        {
            // No preparation command reached the radio.
            mSnapshot.state = RadioLinkState::receive_confirmed;
            complete_locked(transaction, ModuleStatus::unavailable, std::nullopt);
            return;
        }
        if (!can_settle())
        {
            mSnapshot.state = RadioLinkState::receive_confirmed;
            note_diagnostic_locked(preparation_budget_exceeded);
            complete_locked(transaction, mSnapshot.fault, std::nullopt);
            return;
        }
    }
    const auto prepared = modem_app::to_modem(mControl->prepare_key(transaction.request.frequency_hz));
    if (!prepared.is_ok())
    {
        const std::lock_guard<std::mutex> lock{mMutex};
        note_diagnostic_locked(prepared);
        mSnapshot.confirmed.reset();
        mSnapshot.state = !mControl->scanning() && !mControl->tuner_may_be_inline() && prepared.code == StatusCode::invalid_argument ? RadioLinkState::receive_confirmed : RadioLinkState::unknown;
        complete_locked(transaction, map_status(prepared), std::nullopt);
        return;
    }

    bool attempt_key{};
    {
        const std::lock_guard<std::mutex> lock{mMutex};
        attempt_key = !mCancelKey && !mStopRequested && can_settle();
    }
    const auto keyed = attempt_key ? modem_app::to_modem(radio().key(std::chrono::milliseconds{0})) : Status::success();
    bool closing{};
    bool budget_missed{};
    {
        std::unique_lock<std::mutex> lock{mMutex};
        mMayTransmit = attempt_key;
        if (!keyed.is_ok())
        {
            note_diagnostic_locked(keyed);
            mSnapshot.state = RadioLinkState::unknown;
            mSnapshot.confirmed.reset();
            complete_locked(transaction, map_status(keyed), std::nullopt);
            return;
        }
        const auto ready_at = Clock::now() + settle;
        const bool fits = attempt_key && ready_at <= deadline;
        if (fits && !mCancelKey && !mStopRequested)
        {
            // Keep the existing radio settle after checked PTT before
            // granting modem audio. This is independent of the tuner option.
            static_cast<void>(mWake.wait_until(lock, ready_at, [this] { return mCancelKey || mStopRequested; }));
        }
        if (!mCancelKey && !mStopRequested)
        {
            if (fits && Clock::now() <= deadline)
            {
                mSnapshot.state = RadioLinkState::transmit_confirmed;
                mSnapshot.fault = ModuleStatus::ok;
                complete_locked(transaction, ModuleStatus::ok, mSnapshot.confirmed);
                return;
            }
            budget_missed = true;
        }
        closing = mStopRequested;
        mSnapshot.state = RadioLinkState::unknown;
    }

    // A cancel only finishes after the same worker proves RX, bypasses the
    // tuner when needed, and restores or retires the parked scan policy.
    const auto recovered = modem_app::to_modem(mControl->recover_receive(false));
    const auto restored = !recovered.is_ok() ? recovered : closing ? modem_app::to_modem(mControl->end_scan(false)) : modem_app::to_modem(mControl->restore_scan_receive());
    const std::lock_guard<std::mutex> lock{mMutex};
    if (recovered.is_ok())
    {
        mMayTransmit = false;
    }
    if (!restored.is_ok())
    {
        note_diagnostic_locked(restored);
        mSnapshot.confirmed.reset();
        complete_locked(transaction, map_status(restored), std::nullopt);
        return;
    }
    mSnapshot.state = RadioLinkState::receive_confirmed;
    mSnapshot.fault = ModuleStatus::ok;
    if (budget_missed)
    {
        note_diagnostic_locked(preparation_budget_exceeded);
        complete_locked(transaction, mSnapshot.fault, std::nullopt);
        return;
    }
    complete_locked(transaction, ModuleStatus::unavailable, std::nullopt);
}

void IcomRadioModule::execute_on_worker(const Transaction& transaction) noexcept
{
    switch (transaction.request.operation)
    {
    case RadioOperation::tune_usb:
    {
        std::optional<ConfirmedTune> confirmed{};
        const Status tuned = modem_app::to_modem(mControl->tune(transaction.request.frequency_hz));
        if (tuned.is_ok())
        {
            confirmed = ConfirmedTune{transaction.request.frequency_hz};
        }
        const std::lock_guard<std::mutex> lock{mMutex};
        if (tuned.is_ok())
        {
            mSnapshot.state = RadioLinkState::receive_confirmed;
            mSnapshot.confirmed = confirmed;
            mSnapshot.fault = ModuleStatus::ok;
            complete_locked(transaction, ModuleStatus::ok, confirmed);
            return;
        }
        // A failed or uncertain transaction bars more tuning until the checked
        // receive recovery (unkey) confirms RX again.
        note_diagnostic_locked(tuned);
        mSnapshot.state = RadioLinkState::unknown;
        mSnapshot.confirmed.reset();
        complete_locked(transaction, ModuleStatus::failed, std::nullopt);
        return;
    }
    case RadioOperation::key:
        key_on_worker(transaction);
        return;
    case RadioOperation::unkey:
    {
        const auto recovered = modem_app::to_modem(mControl->recover_receive(transaction.uncertain));
        const auto restored = recovered.is_ok() ? modem_app::to_modem(mControl->restore_scan_receive()) : recovered;
        const std::lock_guard<std::mutex> lock{mMutex};
        if (recovered.is_ok())
        {
            mMayTransmit = false;
        }
        if (restored.is_ok())
        {
            mSnapshot.state = RadioLinkState::receive_confirmed;
            mSnapshot.fault = ModuleStatus::ok;
            complete_locked(transaction, ModuleStatus::ok, mSnapshot.confirmed);
            return;
        }
        note_diagnostic_locked(restored);
        mSnapshot.state = RadioLinkState::unknown;
        mSnapshot.confirmed.reset();
        complete_locked(transaction, map_status(restored), std::nullopt);
        return;
    }
    case RadioOperation::prepare_ale_scan:
    case RadioOperation::end_ale_scan:
    {
        const bool preparing = transaction.request.operation == RadioOperation::prepare_ale_scan;
        const auto changed = preparing ? modem_app::to_modem(mControl->prepare_scan(transaction.request.frequency_hz)) : modem_app::to_modem(mControl->end_scan(transaction.uncertain));
        const std::lock_guard<std::mutex> lock{mMutex};
        mSnapshot.confirmed.reset();
        if (changed.is_ok())
        {
            mMayTransmit = false;
            mSnapshot.state = RadioLinkState::receive_confirmed;
            mSnapshot.fault = ModuleStatus::ok;
            complete_locked(transaction, ModuleStatus::ok, std::nullopt);
            return;
        }
        note_diagnostic_locked(changed);
        mSnapshot.state = RadioLinkState::unknown;
        complete_locked(transaction, map_status(changed), std::nullopt);
        return;
    }

    }
}

void IcomRadioModule::watch_transmit_on_worker() noexcept
{
    // Any radio that may be keyed is watched: a confirmed transmit, and also a
    // key whose TX-ON went out but whose read-back or recovery was lost, which
    // leaves the protocol's keyed timer running behind an unknown state.
    bool uncertain = false;
    {
        const std::lock_guard<std::mutex> lock{mMutex};
        if (!mMayTransmit || mStopRequested)
        {
            return;
        }
        uncertain = mSnapshot.state != RadioLinkState::transmit_confirmed;
    }

    // The protocol's own transmit time limit; the worker enforces it even if
    // the station never asks for the unkey.
    if (!radio().transmit_expired())
    {
        return;
    }

    const auto recovered = modem_app::to_modem(mControl->recover_receive(uncertain));
    const auto restored = recovered.is_ok() ? modem_app::to_modem(mControl->restore_scan_receive()) : recovered;
    const std::lock_guard<std::mutex> lock{mMutex};
    mSnapshot.transmit_limit_expired = true;
    if (recovered.is_ok())
    {
        mMayTransmit = false;
    }
    if (restored.is_ok())
    {
        mSnapshot.state = RadioLinkState::receive_confirmed;
        return;
    }
    // Failed receive remains watched. A failed policy restore keeps the scan
    // stopped until the owner can retire it with checked cleanup.
    note_diagnostic_locked(restored);
    mSnapshot.state = RadioLinkState::unknown;
    mSnapshot.confirmed.reset();
}

void IcomRadioModule::cleanup_on_worker() noexcept
{
    bool uncertain = false;
    bool recovered = false;
    bool open_failed = false;
    {
        const std::lock_guard<std::mutex> lock{mMutex};
        uncertain = mSnapshot.state == RadioLinkState::unknown || mMayTransmit;
        recovered = mRxRecovered;
        open_failed = mOpenFailed;
    }

    // A failed open never started the protocol: the cleanup retries the raw
    // close alone, without sending commands.
    if (!open_failed && !recovered)
    {
        const Status restored = modem_app::to_modem(mControl->end_scan(uncertain));
        const std::lock_guard<std::mutex> lock{mMutex};
        if (!restored.is_ok())
        {
            // The same provider root, claim and live handle stay; the retry
            // repeats the receive recovery.
            note_diagnostic_locked(restored);
            mSnapshot.state = RadioLinkState::unknown;
            mSnapshot.confirmed.reset();
            mCleanup = Cleanup::failed;
            return;
        }
        // Receive cleanup and restoration are complete: a retried cleanup
        // after a failed close issues the close alone, with no more commands.
        mRxRecovered = true;
        mMayTransmit = false;
        mSnapshot.state = RadioLinkState::receive_confirmed;
    }

    const Status closed = modem_app::to_modem(mLink.close_checked());
    const std::lock_guard<std::mutex> lock{mMutex};
    if (!closed.is_ok())
    {
        note_diagnostic_locked(closed);
        mCleanup = Cleanup::failed;
        return;
    }

    mOpenFailed = false;
    mCleanup = Cleanup::closed;
    mSnapshot.state = RadioLinkState::disconnected;
    mSnapshot.confirmed.reset();
}

} // namespace modem_modules
