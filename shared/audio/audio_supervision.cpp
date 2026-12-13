/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "shared/audio/audio_supervision.hpp"

#include "framework/plugin_supervisor.hpp"

#include <algorithm>
#include <string_view>

namespace modem_app::terminal
{
namespace
{

[[nodiscard]] ActivityRegistration make_registration(std::string_view name, std::string_view unit, ActivityKind kind)
{
    ActivityRegistration registration;
    std::ranges::copy(name.substr(0, registration.name.size() - 1U), registration.name.begin());
    std::ranges::copy(unit.substr(0, registration.progress_unit.size() - 1U), registration.progress_unit.begin());
    registration.kind = kind;
    return registration;
}

} // namespace

ModuleStatus AudioSupervisionAdapter::attach(PluginSupervisor& supervisor, std::uint64_t module_id, SessionStamp session,
                                             std::uint64_t generation, std::int64_t now_monotonic_us)
{
    struct Slot
    {
        ActivityIdentity* identity;
        SupervisionPublication* publication;
        ActivityRegistration registration;
    };
    const Slot slots[] = {
        {&mCapture, &mCapturePublication, make_registration("audio capture", "buffers", ActivityKind::continuous)},
        {&mIngress, &mIngressPublication, make_registration("audio ingress", "blocks", ActivityKind::continuous)},
        {&mRender, &mRenderPublication, make_registration("audio render", "buffers", ActivityKind::request_driven)},
        {&mMonitor, &mMonitorPublication, make_registration("audio monitor", "buffers", ActivityKind::request_driven)},
    };
    std::size_t registered = 0U;
    for (const auto& slot : slots)
    {
        auto identity = supervisor.register_activity(module_id, session, generation, slot.registration, now_monotonic_us);
        if (!identity)
        {
            // Partial capacity failure rolls back THIS attempt's own slots:
            // nothing was published yet, so quiescence is a fact, and no
            // half-attached adapter leaks registrations.
            for (std::size_t undo = 0U; undo < registered; ++undo)
            {
                static_cast<void>(supervisor.retire(*slots[undo].identity, true, now_monotonic_us));
                *slots[undo].identity = {};
                *slots[undo].publication = {};
            }
            return identity.error();
        }
        *slot.identity = *identity;
        *slot.publication = supervisor.endpoint(*identity);
        ++registered;
    }
    return ModuleStatus::ok;
}

ModuleStatus AudioSupervisionAdapter::set_capture_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us)
{
    return supervisor.set_expected(mCapture, state, now_monotonic_us);
}

ModuleStatus AudioSupervisionAdapter::set_ingress_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us)
{
    return supervisor.set_expected(mIngress, state, now_monotonic_us);
}

ModuleStatus AudioSupervisionAdapter::set_render_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us,
                                                          std::uint32_t request_deadline_ms)
{
    return supervisor.set_expected(mRender, state, now_monotonic_us, request_deadline_ms);
}

ModuleStatus AudioSupervisionAdapter::set_monitor_expected(PluginSupervisor& supervisor, ExpectedActivityState state, std::int64_t now_monotonic_us,
                                                           std::uint32_t request_deadline_ms)
{
    return supervisor.set_expected(mMonitor, state, now_monotonic_us, request_deadline_ms);
}

bool AudioSupervisionAdapter::publish(const SupervisionPublication& handle, ActivityIdentity identity, const AudioActivityReport& report) noexcept
{
    ProgressUpdate update;
    update.identity = identity;
    update.position = report.position;
    update.completions = report.completions;
    update.acquired_monotonic_us = report.acquired_monotonic_us;
    update.time_valid = report.time_valid;
    update.fault = report.fault;
    update.queue_depth = report.queue_depth;
    update.dropped = report.dropped;
    return handle.publish(update);
}

bool AudioSupervisionAdapter::report_capture(const AudioActivityReport& report) noexcept
{
    return publish(mCapturePublication, mCapture, report);
}

bool AudioSupervisionAdapter::report_ingress(const AudioActivityReport& report) noexcept
{
    return publish(mIngressPublication, mIngress, report);
}

bool AudioSupervisionAdapter::report_render(const AudioActivityReport& report) noexcept
{
    return publish(mRenderPublication, mRender, report);
}

bool AudioSupervisionAdapter::report_monitor(const AudioActivityReport& report) noexcept
{
    return publish(mMonitorPublication, mMonitor, report);
}

} // namespace modem_app::terminal
