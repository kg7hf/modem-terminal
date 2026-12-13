/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"
#include "radio_control/channel_control.hpp"
#include "radio_control/icom/icom_civ.hpp"
#include "radio_control/serial_link.hpp"
#include "radio_control/std_clock.hpp"
#include "radio_control/yaesu/yaesu_ft817.hpp"
#include "terminal/module.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

namespace modem_modules
{

// The Radio provider over the shared radio-control library, terminal role v10.
// It drives the Icom IC-9100 (CI-V) or the Yaesu FT-817 (CAT), the endpoint's
// model choosing which protocol owner runs; the rest is the same. (The class and
// the library keep the name they had when Icom was the only radio.)
//
// The control owner (the terminal's operator worker, through the registry)
// makes every lifecycle and role call, and none of them waits on the serial
// port. Start launches this provider's own serial worker, which then owns the
// one IcomCiv: it opens the port, proves receive, runs each admitted
// transaction (tune, key or unkey, each bounded by the protocol's reply
// timeouts), watches the transmit time limit, and runs the checked receive
// recovery and port close at Stop. The control owner sees only copies: the
// snapshot and at most one terminal completion, kept until it is polled.
//
// The concrete library supplies the serial link - the native OS port or the
// scripted fake endpoint - and must keep it alive past this object (the
// compositions put the link in a base constructed first), because IcomCiv's
// destructor still issues its best-effort unkey through it.
class IcomRadioModule : public modem_app::terminal::Module, public modem_app::terminal::Radio
{
public:
    explicit IcomRadioModule(radio_control::SerialLink& link) noexcept;
    IcomRadioModule(const IcomRadioModule&) = delete;
    IcomRadioModule& operator=(const IcomRadioModule&) = delete;
    // Release() deletes through the base while the concrete composition also
    // owns the serial link, so destruction must dispatch to the full object.
    virtual ~IcomRadioModule() noexcept;

    [[nodiscard]] modem_app::terminal::RoleViews roles() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleDiagnostic diagnostic() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus start() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus request_stop() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus drain() noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus Release() noexcept override;

    [[nodiscard]] modem_app::terminal::ModuleStatus configure(const modem_app::terminal::RadioEndpoint& endpoint) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<modem_app::terminal::RadioTicket> submit(const modem_app::terminal::RadioRequest& request) noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleResult<std::optional<modem_app::terminal::RadioCompletion>> poll_operation() noexcept override;
    [[nodiscard]] modem_app::terminal::RadioSnapshot snapshot() const noexcept override;
    [[nodiscard]] modem_app::terminal::ModuleStatus cancel_key(modem_app::terminal::RadioTicket ticket) noexcept override;

private:
    // Where the checked cleanup stands; only the worker moves it forward.
    enum class Cleanup : std::uint8_t
    {
        not_started,
        running,
        failed,
        retry_requested,
        closed
    };

    struct Transaction
    {
        modem_app::terminal::RadioTicket ticket{};
        modem_app::terminal::RadioRequest request{};
        // An unkey admitted while the radio state was unproven: it forces
        // TX-OFF with read-back before the owned restoration.
        bool uncertain{};
        std::optional<std::chrono::steady_clock::time_point> preparation_deadline{};
    };

    // The chosen protocol owner. Serial worker only, after Start.
    [[nodiscard]] radio_control::Radio& radio() noexcept { return *mRadio; }
    // Serial worker. Only it touches the protocol owner, mLink and mControl after Start.
    void run() noexcept;
    void open_on_worker() noexcept;
    void execute_on_worker(const Transaction& transaction) noexcept;
    void key_on_worker(const Transaction& transaction) noexcept;
    void watch_transmit_on_worker() noexcept;
    void cleanup_on_worker() noexcept;

    // Called with mMutex held.
    void note_diagnostic_locked(const ::modem::common::Status& status) noexcept;
    void complete_locked(const Transaction& transaction, modem_app::terminal::ModuleStatus status,
                         std::optional<modem_app::terminal::ConfirmedTune> confirmed) noexcept;

    radio_control::SerialLink& mLink;
    // This provider is hosted, so its protocol owner reads the standard clock. Declared first:
    // IcomCiv's destructor still reads it.
    radio_control::StdClock mClock{};
    radio_control::IcomCiv mCiv;
    radio_control::YaesuFt817 mYaesu;
    // The protocol owner the endpoint chose, fixed in configure before the worker exists.
    radio_control::Radio* mRadio{&mCiv};
    // The station's scan and key steps over the chosen radio (radio-control-full). Built in configure, before the
    // worker exists; the worker alone uses it afterwards, and it keeps the scan policy until checked cleanup.
    std::optional<radio_control::ChannelControl> mControl{};

    mutable std::mutex mMutex;
    std::condition_variable mWake;
    std::thread mWorker{};

    // Guarded by mMutex.
    modem_app::terminal::ModuleDiagnostic mDiagnostic{};
    modem_app::terminal::RadioSnapshot mSnapshot{};
    std::optional<Transaction> mQueued{};
    std::optional<modem_app::terminal::RadioCompletion> mCompletion{};
    std::optional<modem_app::terminal::RadioTicket> mKeyTicket{};
    bool mCancelKey{};
    std::uint64_t mNextTicket{1U};
    Cleanup mCleanup{Cleanup::not_started};
    bool mConfigured{};
    bool mStarted{};
    bool mOpened{};
    bool mOpenFailed{};
    bool mStopRequested{};
    bool mDrained{};
    bool mExecuting{};
    // The radio may be keyed: the worker watches the transmit time limit.
    bool mMayTransmit{};
    // Receive recovery has completed: a retried cleanup closes only.
    bool mRxRecovered{};
    // The destructor is stopping the worker: it returns after one cleanup attempt.
    bool mExit{};
};

} // namespace modem_modules
