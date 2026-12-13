/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "module_registry.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace modem_app::terminal
{

// Where the one radio link stands, as the session can prove it.
enum class RadioSessionPhase : std::uint8_t
{
    // The package ships no radio provider.
    no_provider,
    // No provider instance holds the radio.
    disconnected,
    // Start was admitted; the provider's worker is opening the port and
    // proving receive.
    connecting,
    // The radio's read-back says receive; tuning and keying are admitted.
    receive_confirmed,
    // Key preparation is underway; PTT may already be asserted.
    preparing_transmit,
    // The provider confirmed TX and completed its readiness interval.
    transmit_confirmed,
    // A serial or acknowledgment fault left the radio state unproven. Only
    // an unkey is admitted until a read-back confirms receive again.
    unknown,
    // Disconnect was admitted and the provider is still finishing a
    // transaction or its receive recovery. Call disconnect() again later.
    stopping,
    // A cleanup step failed. The same instance, its radio claim and its port
    // stay held; only another disconnect() can retire them.
    cleanup_pending
};

struct RadioSessionState
{
    RadioSessionPhase phase{RadioSessionPhase::no_provider};
    // The endpoint the next connect uses, or the one the live link holds.
    std::optional<RadioEndpoint> endpoint{};
    // The frequency last submitted for tuning, kept apart from the confirmed one.
    std::optional<std::uint64_t> requested_hz{};
    // Only the radio's own read-back sets this; any fault clears it.
    std::optional<std::uint64_t> confirmed_hz{};
    // The admitted transaction the provider has not finished.
    std::optional<RadioTicket> in_flight{};
    // The provider's watchdog unkeyed at the transmit time limit.
    bool transmit_limit_expired{};
    // The provider's last nonfatal fault, ok when the last transaction succeeded.
    ModuleStatus fault{ModuleStatus::ok};
    // The registry's last provider diagnostic, recorded on any failure.
    ModuleDiagnostic diagnostic{};
    RadioCapabilities capabilities{};
};

// The sole radio authority in the terminal. The operator worker that owns the
// registry owns this session and makes every call; nothing else calls the
// registry's radio operations, so one owner drives the port. No call waits on
// the serial port: the provider's own worker runs each transaction, and this
// session copies its snapshot and its one terminal completion.
//
// Station use: submit({key, confirmed_hz}), poll() each step until the
// completion arrives, play only while phase() is transmit_confirmed, then
// submit({unkey, 0}) and poll() again. A scan step submits
// {tune_usb, hz} and dwells only on confirmed_hz.
class RadioSession final
{
public:
    // Borrows the operator registry; an empty provider path means no radio.
    RadioSession(ModuleRegistry& registry, std::filesystem::path provider) noexcept;
    // Best-effort disconnect; the registry's checked shutdown owns any remainder.
    ~RadioSession() noexcept;
    RadioSession(const RadioSession&) = delete;
    RadioSession& operator=(const RadioSession&) = delete;

    // Records the endpoint for the next connect; sends nothing. Busy while a
    // link is held, because the provider never replaces an open endpoint.
    [[nodiscard]] ModuleStatus set_endpoint(std::string_view device, std::uint32_t baud, bool use_tuner = false, RadioModel model = RadioModel::icom_ic9100,
                                            RadioAudioPath audio_path = RadioAudioPath::data_jack) noexcept;
    // Loads the provider, claims the radio, binds the endpoint and admits
    // Start. Ok means connecting: step() reports receive_confirmed, unknown,
    // or a failed open. Busy when another owner holds the radio.
    [[nodiscard]] ModuleStatus connect() noexcept;
    // Copies the provider snapshot into state(). Call on every worker turn.
    void step() noexcept;
    // Admits one transaction; the provider refuses with busy until the last
    // completion is polled.
    [[nodiscard]] ModuleResult<RadioTicket> submit(const RadioRequest& request) noexcept;
    // Returns the finished transaction's terminal copy once, then empty.
    [[nodiscard]] ModuleResult<std::optional<RadioCompletion>> poll() noexcept;
    [[nodiscard]] ModuleStatus cancel_key(RadioTicket ticket) noexcept;
    // Stop, drain (receive recovery, then the port close) and release.
    // Ok: disconnected. Busy: stopping, call again later. Other: the cleanup
    // failed and is retried by the next call. Ok when nothing is held.
    [[nodiscard]] ModuleStatus disconnect() noexcept;

    [[nodiscard]] const RadioSessionState& state() const noexcept { return mState; }
    [[nodiscard]] bool holds_link() const noexcept { return mModule.value != 0U; }

private:
    void note_diagnostic() noexcept;

    ModuleRegistry& mRegistry;
    std::filesystem::path mProvider;
    ModuleId mModule{};
    SessionStamp mSession{};
    RadioSessionState mState{};
};

} // namespace modem_app::terminal
