/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

namespace modem_app::terminal
{

// View-local input shapes for the ALE operator demo scaffolding (scan,
// TWAS/TIS sound, call/link, directed LQA, unlink). These are Qt-layer
// types only: they will be MAPPED from the frozen operator contract once
// Sol lands it and never replace or extend the central headers. Until a
// host feeds them, every widget they drive renders its honest empty state;
// nothing here fabricates operational data.

struct ChannelRowView
{
    QString name{};
    std::optional<std::uint64_t> frequency_hz{}; // absent = not declared
    bool in_scan_set{};
    bool is_current{}; // the channel the scan is on right now
};

struct LinkStateView
{
    enum class Phase : std::uint8_t
    {
        unknown, // the host has not reported a link state
        idle,
        scanning,
        sounding,
        calling,
        responding, // answering an inbound call / waiting for its ack
        linked,
        unlinking,
        faulted
    };
    Phase phase{Phase::unknown};
    QString station{}; // the peer for calling/linked/unlinking, else empty
    QString detail{};  // host-reported reason/progress text, verbatim
};

// One field of a peer's LQA report, exactly as reported: the view shows the
// fields and their availability and never condenses them into one invented
// score. The local vote metric is a different measurement and stays on its
// own line elsewhere.
struct PeerReportFieldView
{
    QString name{};
    QString value{};
    bool reported{};
};

struct PeerReportView
{
    QString station{};
    QString received{}; // when/where the report arrived, host wording
    std::vector<PeerReportFieldView> fields{};
};

} // namespace modem_app::terminal
