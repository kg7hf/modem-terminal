/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include <chrono>
#include <cstdint>

#if defined(M110_OS_CMSIS_RTOS2)
#include "cmsis_os2.h"
#elif defined(M110_OS_FREERTOS)
extern "C"
{
#include "FreeRTOS.h"
#include "task.h"
}
#endif

namespace modem_app
{

// Millisecond timestamps intentionally wrap at 32 bits. Callers compare
// elapsed intervals with unsigned subtraction, which remains correct for
// intervals shorter than half the range (about 24.8 days).
[[nodiscard]] inline std::uint32_t monotonic_milliseconds() noexcept
{
    #if defined(M110_OS_CMSIS_RTOS2)
    // M110-PORT-006 fixes the CMSIS-RTOS2 tick at 1 kHz, so no multiply or
    // division belongs on this common path.
    return osKernelGetTickCount();
    #elif defined(M110_OS_FREERTOS)
    static_assert(configTICK_RATE_HZ == 1000U);
    return static_cast<std::uint32_t>(xTaskGetTickCount());
    #else
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
    #endif
}

} // namespace modem_app
