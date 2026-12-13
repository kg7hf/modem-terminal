/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "operator_contract.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace modem_app::terminal
{

// The HFLINK Reporting view contract: ordinary owned values copied from the
// host. The views render and command through these seams only - no
// filesystem, no network, no posting, and nothing of the transport plugin's
// ABI ever appears here.

// The one reporting endpoint, shown READ-ONLY on the Settings page: there is
// no field to change it and no credential or invented identity anywhere.
inline constexpr std::string_view reporting_endpoint_url = "https://hflink.net/log/postit.php";

struct ReportingSettingsDraft
{
    std::string reporter{};
    std::string marker{};
    bool automatic_send{};
    friend bool operator==(const ReportingSettingsDraft&, const ReportingSettingsDraft&) = default;
};

// One decoded report as the host presents it. Every string is the host's own
// text, rendered verbatim; state wording stays the host's and a transport
// "HTTP 200" is only ever an ACCEPTED submission, never a published claim.
struct ReportRow
{
    std::uint64_t id{};
    std::string utc{};
    std::string source{};
    std::string origin{};
    std::string frequency{};
    std::string preview{};
    std::string state{};
    std::string detail{};
    bool live_eligible{};
};

struct ReportingPanelSnapshot
{
    std::uint64_t revision{};
    ReportingSettingsDraft settings{};
    std::vector<ReportRow> rows{}; // the host's bounded window
    std::uint64_t queued{};
    std::uint64_t sent_http{};
    std::uint64_t rejected{};
    std::uint64_t unknown{};
    std::uint64_t automatic_skipped{};
    bool transport_loaded{};
    bool can_send_one{};
    bool can_disable{};
    std::string status{};
    std::string error{};
    std::string send_reason{};
};

// The worker owns copied command data; admission is not completion. The
// operator may persist automatic sending for future eligible live soundings;
// enabling it never sends existing previews or restored/replay observations.
class ReportingPanelCommands
{
public:
    [[nodiscard]] virtual SettingsResult send_one(std::uint64_t id) = 0;
    [[nodiscard]] virtual SettingsResult disable() = 0;
    [[nodiscard]] virtual SettingsResult set_automatic_send(bool enabled) = 0;
    [[nodiscard]] virtual SettingsResult apply_settings(const ReportingSettingsDraft& draft) = 0;

protected:
    ~ReportingPanelCommands() = default;
};

} // namespace modem_app::terminal
