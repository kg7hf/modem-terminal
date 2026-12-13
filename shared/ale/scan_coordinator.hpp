/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/station_types.hpp"

#include "modem/m141/scan/scan_engine.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace modem_app
{

struct AleScanChannel
{
    AleChannelIdentity identity{};
    std::uint64_t frequency_hz{};
};

struct AleConfirmedTune
{
    std::uint64_t frequency_hz{};
    bool upper_sideband{};
};

class AleScanRadio
{
public:
    AleScanRadio(const AleScanRadio&) = delete;
    AleScanRadio& operator=(const AleScanRadio&) = delete;
    AleScanRadio(AleScanRadio&&) = delete;
    AleScanRadio& operator=(AleScanRadio&&) = delete;

    [[nodiscard]] virtual bool available() const noexcept = 0;
    [[nodiscard]] virtual Result<AleConfirmedTune> tune_usb(std::uint64_t frequency_hz) noexcept = 0;
    // True while the same accepted tune is awaiting a copied completion.
    [[nodiscard]] virtual bool tune_in_flight() const noexcept { return false; }

protected:
    AleScanRadio() noexcept = default;
    ~AleScanRadio() = default;
};

struct AleScanActivity
{
    std::uint64_t capture_tag{};
    std::uint64_t sample_index{};
    bool signal_present{};
};

class AleScanCapture
{
public:
    AleScanCapture(const AleScanCapture&) = delete;
    AleScanCapture& operator=(const AleScanCapture&) = delete;
    AleScanCapture(AleScanCapture&&) = delete;
    AleScanCapture& operator=(AleScanCapture&&) = delete;

    [[nodiscard]] virtual Status configure_channels(std::span<const AleScanChannel> channels) noexcept = 0;
    // Stop accepting samples through the old RF context before retune.
    [[nodiscard]] virtual Status suspend_samples() noexcept = 0;
    [[nodiscard]] virtual Result<std::uint64_t> admit_channel(std::size_t channel) noexcept = 0;
    [[nodiscard]] virtual bool admission_pending() const noexcept { return false; }
    [[nodiscard]] virtual std::optional<AleScanActivity> activity() const noexcept = 0;
    [[nodiscard]] virtual Status capture_health() noexcept = 0;

protected:
    AleScanCapture() noexcept = default;
    ~AleScanCapture() = default;
};

enum class AleScanPhase : std::uint8_t
{
    stopped,
    tuning,
    settling,
    scanning,
    signal_hold,
    manual_hold,
    faulted
};

struct AleScanSnapshot
{
    AleScanPhase phase{};
    std::optional<AleScanChannel> requested{};
    std::optional<AleScanChannel> confirmed{};
    std::uint64_t capture_tag{};
    Status error{};
};

// One control owner drives the core scan policy and the confirmed device state.
// Radio operations and the settle window never run on the sample worker.
class AleScanCoordinator
{
public:
    static constexpr auto maximum_channels = ::modem::m141::ale_lqa_max_channels;
    static constexpr std::chrono::milliseconds default_settle{80};
    static constexpr std::chrono::milliseconds maximum_settle{2000};
    static constexpr std::chrono::seconds maximum_dwell{60};
    static constexpr std::chrono::seconds missing_verdict_timeout{2};

    AleScanCoordinator(AleScanRadio& radio, AleScanCapture& capture, const AleReceiveClock& clock) noexcept;
    AleScanCoordinator(const AleScanCoordinator&) = delete;
    AleScanCoordinator& operator=(const AleScanCoordinator&) = delete;
    AleScanCoordinator(AleScanCoordinator&&) = delete;
    AleScanCoordinator& operator=(AleScanCoordinator&&) = delete;
    ~AleScanCoordinator() = default;

    [[nodiscard]] Status configure(std::string_view own_address, std::span<const AleScanChannel> channels, std::chrono::milliseconds dwell, std::chrono::milliseconds settle = default_settle) noexcept;
    [[nodiscard]] Status start(AleSourceKind source) noexcept;
    [[nodiscard]] Status tick() noexcept;
    [[nodiscard]] Status recover_capture() noexcept;
    [[nodiscard]] bool recovering_capture() const noexcept { return mRecoveryDeadline.has_value(); }
    [[nodiscard]] Status hold() noexcept;
    [[nodiscard]] Status resume() noexcept;
    void observe(const AleReceiveObservation& observation) noexcept;
    [[nodiscard]] Status stop() noexcept;
    [[nodiscard]] AleScanSnapshot snapshot() const noexcept { return mState; }

private:
    using TimePoint = std::chrono::steady_clock::time_point;

    [[nodiscard]] Status step(std::size_t channel) noexcept;
    [[nodiscard]] Status finish_tune() noexcept;
    [[nodiscard]] Status fail(Status error) noexcept;
    [[nodiscard]] Status suspend_and_fail(Status error) noexcept;
    void resume_dwell(TimePoint now) noexcept;
    void check_activity(TimePoint now) noexcept;

    AleScanRadio& mRadio;
    AleScanCapture& mCapture;
    const AleReceiveClock& mClock;
    ::modem::m141::Ale2GScanEngine mEngine{};
    std::array<AleScanChannel, maximum_channels> mChannels{};
    std::size_t mChannelCount{};
    std::size_t mActiveChannel{};
    std::chrono::milliseconds mSettle{};
    TimePoint mDeadline{};
    TimePoint mAdmittedAt{};
    std::optional<TimePoint> mRecoveryDeadline{};
    std::uint64_t mLastActivitySample{};
    bool mHaveVerdict{};
    AleScanSnapshot mState{};
};

} // namespace modem_app
