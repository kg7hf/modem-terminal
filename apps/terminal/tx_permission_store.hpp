/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"
#include <filesystem>

namespace modem_app::terminal
{
// The user's global permission, independent of current channel/device readiness.
// First use defaults ON; a stored selection is restored before runtime activity.
struct TxPermissionDraft
{
    bool enabled{true};
    friend constexpr bool operator==(const TxPermissionDraft&, const TxPermissionDraft&) noexcept = default;
};
[[nodiscard]] ::modem::common::Result<TxPermissionDraft> load_tx_permission(const std::filesystem::path& path) noexcept;
[[nodiscard]] ::modem::common::Status save_tx_permission(const std::filesystem::path& path, const TxPermissionDraft& value) noexcept;
} // namespace modem_app::terminal
