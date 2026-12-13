/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The one validator of a station settings record.
//
// 50K view: every way a station can be configured, whether from the local
// operator screen, from a saved file or from a remote controller, ends in one
// station::Settings record. This is the single place where it is decided whether such
// a record is acceptable. The station engine asks it before it activates a
// record and a presenter asks it before it saves one, so nobody can hold a
// record the station would not accept.
//
// Detailed view: the rules are those the standalone terminal already enforced
// on its channel plan and the ALE1 wire reference adds for a record that may
// come from another controller (section 5). They run in a fixed order and the
// first failure is the one reported, with the wire's field number, the channel
// or group it concerns and a plain sentence for the operator. The text of each
// sentence is the one the earlier profile and plan validators used, so the
// operator sees the same words. Nothing here allocates, locks or reads a file.
// The record is bounded by its type, so size limits need no check here.
//
// 5th-grade view: this is the person at the door with the checklist. A guest
// is let in only when every box on the list is ticked, and the person tells
// the guest which box was not.

#include "shared/station/ale_contract.hpp"

#include <cstddef>
#include <string_view>

namespace modem_app::station
{

// The result of checking one record. The reason is a sentence with static
// storage, empty when the record is accepted. A refusal fills exactly one
// field error. Status is invalid for a record that breaks a rule.
struct SettingsCheck
{
    Status status{Status::ok};
    const char* reason{""};
    BoundedList<FieldError, max_field_errors> errors{};

    [[nodiscard]] constexpr bool ok() const noexcept { return status == Status::ok; }
};

// The text rules of the wire reference (section 1), for every place that
// writes or reads one of these fields.
//
// A name is 1..limit bytes of well-formed UTF-8 with no U+0000..U+001F and no
// U+007F, and is not made only of ASCII spaces. Bytes are counted, nothing is
// normalized or cut. An ID is 1..63 ASCII characters from [A-Za-z0-9_.-].
// The earlier standalone profile check looked only at bytes of 0x20 or more,
// so it accepted an all-space name and malformed UTF-8; a record that carries
// either is refused now.
[[nodiscard]] bool is_valid_name(std::string_view text, std::size_t limit) noexcept;
[[nodiscard]] bool is_valid_id(std::string_view text) noexcept;

// Checks a record without any effect. Applies the common rules and then the
// rules of the standalone station: unique frequencies from 1.8 to 54 MHz and
// distinct group names.
[[nodiscard]] SettingsCheck validate_settings(const Settings& settings) noexcept;

} // namespace modem_app::station
