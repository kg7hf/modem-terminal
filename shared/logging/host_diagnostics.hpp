/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include "modem/common/diagnostics.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace modem_app
{

using ::modem::common::DiagnosticCategory;
using ::modem::common::DiagnosticLevel;
using ::modem::common::DiagnosticRecord;
using ::modem::common::DiagnosticService;
using ::modem::common::Status;
using ::modem::common::StatusCode;

struct HostDiagnosticSnapshot
{
    DiagnosticLevel level{DiagnosticLevel::info};
    DiagnosticCategory category{DiagnosticCategory::all};
    std::uint64_t dropped{};
    std::uint64_t display_dropped{};
    std::uint64_t written{};
    bool file_enabled{};
    StatusCode file_error{StatusCode::ok};
    std::array<char, 256U> path{};
};

// Native control-context collector. No global singleton, payload capture or
// dependency in DSP code. The sink is serviced only by the host-control task.
class HostDiagnostics
{
public:
    HostDiagnostics() noexcept;
    ~HostDiagnostics() noexcept;
    HostDiagnostics(const HostDiagnostics&) = delete;
    HostDiagnostics& operator=(const HostDiagnostics&) = delete;
    [[nodiscard]] DiagnosticService service_interface() noexcept;
    [[nodiscard]] Status set_filter(DiagnosticLevel level, DiagnosticCategory category) noexcept;
    [[nodiscard]] Status open_file(const char* path) noexcept;
    [[nodiscard]] Status service_file() noexcept;
    [[nodiscard]] Status close_file() noexcept;
    [[nodiscard]] std::size_t drain(std::span<DiagnosticRecord> out) noexcept;
    [[nodiscard]] HostDiagnosticSnapshot snapshot() const noexcept;

private:
    struct Implementation;
    Implementation* mImplementation{};
};

} // namespace modem_app
