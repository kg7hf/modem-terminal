/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/station_host.hpp"

#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <thread>

namespace modem_app::terminal
{

struct PcStationSettingsPaths
{
    std::filesystem::path record;
    std::filesystem::path legacy_station;
    std::filesystem::path legacy_plan;
    std::filesystem::path legacy_answer;
    std::filesystem::path legacy_tx;
};

// 50K view: one complete station record, saved away from the station owner.
// The old separate files are migration inputs, never four independent writes
// pretending to be one commit. Audio, Radio and other PC preferences stay with
// their existing owners; this store never applies configuration or touches devices.
//
// Detailed view: the host creates one worker and one job/result slot. Admission
// copies a record and returns; poll takes its completed result and releases the
// slot. All three interface calls belong to one control owner. The worker
// alone probes/reads files and replaces the authoritative file
// using the existing checked FileIO helper. No job is coalesced or superseded.
// Success means checked write/close/replacement, not power-loss qualification.
// The worker co-owns all state, with no provider/DLL pointer or callback.
//
// Plain-language view: hand the filing clerk a complete settings card. Until
// its answer is collected, another card waits. Old files are read, never erased.
class PcStationSettingsStore final : public StationSettingsStore
{
public:
    // Takes owned copies of five paths and starts an idle host worker; does no
    // file I/O here. record is the new authoritative file. Legacy paths are
    // consulted only when it is absent. Empty legacy paths mean absent inputs.
    // record must be a separate destination, not an alias of a legacy file.
    // An empty record path permits reading legacy inputs but cannot commit.
    // Example: PcStationSettingsStore store{paths}; services.store = &store;
    // Construct outside callbacks, before the provider, and retain through its
    // checked retirement and collection of every outstanding store result.
    explicit PcStationSettingsStore(PcStationSettingsPaths paths);

    // Called outside the station control loop, after provider retirement.
    // Closes admission and lets any admitted job finish. Waits at most 250 ms
    // for the worker, then detaches it with shared-owned host state if disk I/O
    // remains blocked. This does not declare an unfinished commit successful.
    ~PcStationSettingsStore() noexcept;
    PcStationSettingsStore(const PcStationSettingsStore&) = delete;
    PcStationSettingsStore& operator=(const PcStationSettingsStore&) = delete;

    // Owner-context, nonblocking admission; no disk work. Returns ok if queued,
    // busy until the preceding job's result is collected, unavailable during
    // shutdown. Successful completion
    // returns an optional complete validated record: absent means first use.
    // A malformed/unreadable authoritative file is an error, never a reason to
    // fall back to legacy. Migration leaves every legacy file untouched and
    // preserves loss_policy=unconfigured; old PC settings made no remote choice.
    // Partial legacy data with no usable identity, including remembered TX-off,
    // is invalid rather than a fabricated station or an enabled default. The
    // caller must surface that state and preserve the user's permission policy.
    // Example: if (store.request_load() == ModuleStatus::ok) keep_polling();
    [[nodiscard]] ModuleStatus request_load() noexcept override;

    // Copies one complete record before returning ok. Invalid settings or zero
    // revision return invalid; no destination returns unavailable; occupied slot
    // returns busy. No refusal retains caller data. The worker validates again
    // and atomically replaces ONE record file; failure retains the prior file.
    // An explicit valid commit may repair an invalid record; load never repairs.
    // Caller storage can change immediately after admission. Example:
    // if (store.request_commit(record) == ModuleStatus::ok) await_saved_result();
    [[nodiscard]] ModuleStatus request_commit(const station::SettingsRecord& record) noexcept override;

    // Nonblocking owner-context read. An empty value means no completion yet.
    // A completed job keeps its kind,
    // status and owned record (for commit, the exact admitted record even on
    // failure). Consuming it frees the sole slot. The job status, not admission,
    // decides whether anything was saved. Example: if (auto done = store.poll();
    // done && *done) handle((*done)->status); Never run file I/O in that handler.
    [[nodiscard]] ModuleResult<std::optional<StationSettingsJob>> poll() noexcept override;

    // Owner-context classification of the most recently collected load. True
    // only when validated legacy TX/answer choices lack an identity and plan;
    // the invalid job status remains unchanged. No file is reread. Admission
    // of any new job clears it; corrupt input and collected commits leave it
    // false. Example: after poll(), preserve those choices while asking the
    // operator for an identity instead of treating the files as corrupt.
    [[nodiscard]] bool incomplete_legacy_preferences() const noexcept { return mIncompleteLegacyPreferences; }

private:
    struct State;
    static void run(const std::shared_ptr<State>& state);
    [[nodiscard]] ModuleStatus admit(StationSettingsJob::Kind kind, const station::SettingsRecord* record) noexcept;

    std::shared_ptr<State> mState;
    std::future<void> mFinished;
    std::thread mWorker;
    bool mIncompleteLegacyPreferences{}; // Only the control owner reads or writes this collected classification.
};

} // namespace modem_app::terminal
