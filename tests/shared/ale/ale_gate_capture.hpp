/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "shared/ale/live_input.hpp"

#include <chrono>
#include <cstdint>
#include <span>
#include <string_view>

namespace modem_test
{

using ::modem_app::AleCaptureDevice;
using ::modem_app::AleCaptureSink;
using ::modem_app::AleObservationTime;
using ::modem_app::AleReceiveClock;
using ::modem_app::AleReceiveEpoch;
using ::modem_app::reported_capture_gap;
using ::modem_app::Result;
using ::modem_app::Status;

class GateClock final : public AleReceiveClock
{
public:
    [[nodiscard]] AleObservationTime now() const noexcept override { return {std::chrono::steady_clock::now(), {}}; }
};

class GateCapture final : public AleCaptureDevice
{
public:
    [[nodiscard]] Status open(std::string_view, AleReceiveEpoch epoch, AleCaptureSink& sink) noexcept override
    {
        receiver = &sink;
        capture_epoch = epoch;
        level = 100U;
        return Status::success();
    }
    [[nodiscard]] Status start() noexcept override { return Status::success(); }
    [[nodiscard]] Status stop() noexcept override { return Status::success(); }
    [[nodiscard]] Status close() noexcept override
    {
        receiver = nullptr;
        return Status::success();
    }
    [[nodiscard]] bool is_open() const noexcept override { return receiver != nullptr; }
    [[nodiscard]] std::uint32_t stream_errors() const noexcept override { return errors; }
    [[nodiscard]] Result<std::uint8_t> set_level(std::uint8_t percent) noexcept override
    {
        if (level_fails)
        {
            return Status{::modem_app::StatusCode::io_error, "Mock level apply failed"};
        }
        level = percent;
        return level;
    }

    void samples(std::span<const float> samples) const noexcept { receiver->on_capture_samples(capture_epoch, samples); }
    void gap(std::uint64_t count) const noexcept { receiver->on_capture_gap(capture_epoch, reported_capture_gap(count)); }

    AleCaptureSink* receiver{};
    AleReceiveEpoch capture_epoch{};
    std::uint8_t level{};
    bool level_fails{};
    std::uint32_t errors{};
};

} // namespace modem_test
