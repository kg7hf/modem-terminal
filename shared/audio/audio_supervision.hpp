/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/supervision.hpp"

#include <cstdint>

namespace modem_app::terminal
{

class PluginSupervisor;

// What the Audio role adapter reports for ONE activity: a copied value from
// the real producing seam, never a meter timestamp read at poll time.
// - capture.position = the BACKEND's completed-buffer count (the WHDR_DONE
//   completion seam), producer proof taken BEFORE any ring lock or callback.
// - ingress.position = accepted AudioBlockInfo publications after fanout,
//   a SEPARATE activity so a stalled producer and blocked host ingress are
//   distinct findings.
// - render/monitor.position = physically returned output buffers; write
//   acceptance is never claimed as completion, and an idle output is not
//   reported at all (the host sets its expected state to idle).
struct AudioActivityReport
{
    std::uint64_t position{};
    std::uint64_t completions{};
    std::int64_t acquired_monotonic_us{};
    bool time_valid{};
    ModuleStatus fault{ModuleStatus::ok};
    // Only when the host actually measured it; absent stays absent.
    std::uint32_t queue_depth{};
    std::uint64_t dropped{};
};

// The Audio role adapter: registers the four fixed Audio activities and
// forwards copied reports through the same borrowed publication handles the
// real backend receives. Pure mapping - no device call, no decoder work, no
// recovery action, and the expected states stay HOST-owned (silence during
// expected capture is healthy progress of silent frames, never an excuse to
// suspend the deadline from the plugin side).
class AudioSupervisionAdapter
{
public:
    // Registers capture/ingress (continuous) and render/monitor
    // (request-driven) under the module's identity. Capture and ingress
    // start disabled; the host drives every expected state afterwards.
    [[nodiscard]] ModuleStatus attach(PluginSupervisor& supervisor, std::uint64_t module_id, SessionStamp session, std::uint64_t generation,
                                      std::int64_t now_monotonic_us);

    [[nodiscard]] ModuleStatus set_capture_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us);
    [[nodiscard]] ModuleStatus set_ingress_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us);
    [[nodiscard]] ModuleStatus set_render_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us,
                                                   std::uint32_t request_deadline_ms = 0U);
    [[nodiscard]] ModuleStatus set_monitor_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us,
                                                    std::uint32_t request_deadline_ms = 0U);

    [[nodiscard]] bool report_capture(const AudioActivityReport& report) noexcept;
    [[nodiscard]] bool report_ingress(const AudioActivityReport& report) noexcept;
    [[nodiscard]] bool report_render(const AudioActivityReport& report) noexcept;
    [[nodiscard]] bool report_monitor(const AudioActivityReport& report) noexcept;

    [[nodiscard]] ActivityIdentity capture_identity() const noexcept { return mCapture; }
    [[nodiscard]] ActivityIdentity ingress_identity() const noexcept { return mIngress; }
    [[nodiscard]] ActivityIdentity render_identity() const noexcept { return mRender; }
    [[nodiscard]] ActivityIdentity monitor_identity() const noexcept { return mMonitor; }

private:
    [[nodiscard]] bool publish(const SupervisionPublication& handle, ActivityIdentity identity, const AudioActivityReport& report) noexcept;

    ActivityIdentity mCapture{};
    ActivityIdentity mIngress{};
    ActivityIdentity mRender{};
    ActivityIdentity mMonitor{};
    SupervisionPublication mCapturePublication{};
    SupervisionPublication mIngressPublication{};
    SupervisionPublication mRenderPublication{};
    SupervisionPublication mMonitorPublication{};
};

} // namespace modem_app::terminal
