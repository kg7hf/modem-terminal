/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include <filesystem>

namespace modem_app::terminal
{

// Automatic replies additionally require the remembered global TX permission
// and a currently confirmed, transmit-eligible Radio/Audio path. Changing this
// preference does not change global TX permission or an established exchange.
struct AnswerPolicyDraft
{
    bool auto_answer{true};
    friend constexpr bool operator==(const AnswerPolicyDraft&, const AnswerPolicyDraft&) noexcept = default;
};

// A missing or empty path answers the default (auto-answer ON); an
// inaccessible, malformed, truncated or oversized file answers the exact
// error, and a load never rewrites anything.
[[nodiscard]] ::modem::common::Result<AnswerPolicyDraft> load_answer_policy(const std::filesystem::path& path) noexcept;

// Creates a configured parent and replaces the file atomically, so any
// failure keeps the previous valid file. An empty path is a valid no-op.
[[nodiscard]] ::modem::common::Status save_answer_policy(const std::filesystem::path& path, const AnswerPolicyDraft& value) noexcept;

} // namespace modem_app::terminal
