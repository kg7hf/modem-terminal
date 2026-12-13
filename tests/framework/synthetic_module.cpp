/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "synthetic_station.hpp"
#include "terminal/module.hpp"

#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <new>
#include <string_view>
#include <thread>

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;

enum class Cleanup
{
    normal,
    retry,
    blocked
};

class LifecycleFixture final : public Module
{
public:
    explicit LifecycleFixture(Cleanup cleanup) noexcept : mCleanup{cleanup} {}

    RoleViews roles() noexcept override { return {}; }
    ModuleDiagnostic diagnostic() const noexcept override { return {}; }

    ModuleStatus start() noexcept override
    {
        if (mCleanup != Cleanup::normal)
        {
            mWorker = std::thread(
                [this]
                {
                    std::unique_lock lock{mMutex};
                    mWake.wait(lock, [this] { return mStopRequested; });
                });
        }
        // Model a start that acquires a worker and then fails.
        return mCleanup == Cleanup::retry ? ModuleStatus::failed : ModuleStatus::ok;
    }

    ModuleStatus request_stop() noexcept override
    {
        if (mCleanup == Cleanup::blocked || (mCleanup == Cleanup::retry && !mStopRetried))
        {
            mStopRetried = true;
            return ModuleStatus::busy;
        }
        {
            const std::lock_guard lock{mMutex};
            mStopRequested = true;
        }
        mWake.notify_one();
        return ModuleStatus::ok;
    }

    ModuleStatus drain() noexcept override
    {
        if (!mStopRequested)
        {
            return ModuleStatus::failed;
        }
        if (mCleanup == Cleanup::retry && !mDrainRetried)
        {
            mDrainRetried = true;
            return ModuleStatus::busy;
        }
        if (mWorker.joinable())
        {
            mWorker.join();
        }
        mDrained = true;
        return ModuleStatus::ok;
    }

    ModuleStatus Release() noexcept override
    {
        if (!mDrained)
        {
            return ModuleStatus::failed;
        }
        if (mCleanup == Cleanup::retry && !mReleaseRetried)
        {
            mReleaseRetried = true;
            return ModuleStatus::busy;
        }
        delete this;
        return ModuleStatus::ok;
    }

private:
    Cleanup mCleanup;
    std::mutex mMutex{};
    std::condition_variable mWake{};
    std::thread mWorker{};
    bool mStopRequested{};
    bool mDrained{};
    bool mStopRetried{};
    bool mDrainRetried{};
    bool mReleaseRetried{};
};
} // namespace
} // namespace modem_test

extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& session = context.session;
    if (session.session == 0U || session.generation == 0U)
    {
        return nullptr;
    }
    // A station provider is offered only when a test asks for one.
    if (const auto* station = std::getenv("TERMINAL_ST01_STATION"); station != nullptr && *station != '\0')
    {
        return modem_test::make_station_fixture(station, context.local_station);
    }
    const auto* option = std::getenv("TERMINAL_ST01_CLEANUP");
    const auto behavior = option == nullptr ? std::string_view{} : std::string_view{option};
    using namespace modem_test;
    const auto cleanup = behavior == "retry" ? Cleanup::retry : behavior == "blocked" ? Cleanup::blocked : Cleanup::normal;
    return new (std::nothrow) LifecycleFixture{cleanup};
}
