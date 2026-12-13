/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "modem/common/status.hpp"

#include "shared/host/modem_catalog.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

namespace modem_app
{

using ::modem::common::Result;
using ::modem::common::Status;
using ::modem::common::StatusCode;

using HostSessionId = std::uint64_t;
using HostRequestId = std::uint64_t;

struct HostRequestToken
{
    HostSessionId session{};
    HostRequestId request{};
    friend constexpr bool operator==(HostRequestToken, HostRequestToken) noexcept = default;
};

enum class HostSessionPhase : std::uint8_t
{
    unconfigured,
    configured,
    starting,
    active,
    stopping,
    stopped,
    faulted
};

enum class HostSessionOperation : std::uint8_t
{
    none,
    start,
    set_mode,
    command,
    stop
};

enum class HostSessionEventKind : std::uint8_t
{
    admitted,
    progress,
    committed,
    completed,
    cancelled,
    failed,
    faulted,
    retry_required,
    retrying,
    state_changed
};

struct HostSessionError
{
    StatusCode code{StatusCode::ok};
    std::array<char, 96U> message{};
};

// These are source-level C++ records, not the future module ABI. Identifier
// views refer only to the process-lifetime host catalog. Error text is copied.
struct HostSessionWork
{
    HostRequestToken token{};
    HostSessionOperation operation{};
    std::string_view family_id{};
    std::string_view mode_id{};
};

struct HostSessionEvent
{
    HostRequestToken token{};
    HostSessionOperation operation{};
    HostSessionEventKind kind{};
    HostSessionError error{};
    std::uint64_t completed_units{};
    std::uint64_t total_units{};
};

struct HostSessionSnapshot
{
    HostSessionPhase phase{HostSessionPhase::unconfigured};
    HostSessionId configured_session{};
    HostSessionId active_session{};
    std::string_view selected_family{};
    std::string_view configured_family{};
    std::string_view configured_mode{};
    std::string_view active_family{};
    std::string_view active_mode{};
    HostRequestToken executing{};
    HostRequestToken stop_request{};
    HostSessionError last_error{};
    std::size_t outstanding_commands{};
    std::size_t queued_events{};
    bool cancellation_requested{};
    bool committed{};
    bool resources_retained{};
    bool stop_retry_required{};
};

// Single control-owner, fixed-storage state machine. No OS, audio, socket,
// timer, worker, allocation, lock, or callback dependency. Other threads must
// serialize every access through one control authority; it is not a concurrent queue.
//
// take_work() lends exactly one operation to the backend. The backend must
// return it with complete(), even after cancellation/fault. Report successful
// stop only after all backend resources have drained. Do not destroy or replace
// the model/backend until can_destroy() is true and required events are consumed.
//
class HostSessionModel
{
public:
    static constexpr std::size_t command_capacity = 8U;
    static constexpr std::size_t event_capacity = 32U;

    HostSessionModel() noexcept = default;
    // Adapter-specific bindings supply immutable process-lifetime descriptors,
    // including their text and mode storage. The default is the terminal catalog.
    explicit HostSessionModel(std::span<const HostModuleDescriptor> catalog) noexcept : mCatalog{catalog} {}
    HostSessionModel(const HostSessionModel&) = delete;
    HostSessionModel& operator=(const HostSessionModel&) = delete;
    HostSessionModel(HostSessionModel&&) = delete;
    HostSessionModel& operator=(HostSessionModel&&) = delete;

    [[nodiscard]] Status select_family(std::string_view family_id) noexcept;
    // Configuration is synchronous, stopped-only, and creates a fresh epoch.
    // It validates family/mode identity only, not future module configuration.
    [[nodiscard]] Result<HostSessionId> configure(std::string_view family_id, std::string_view mode_id) noexcept;
    [[nodiscard]] Result<HostRequestToken> request_start(HostSessionId session, HostRequestId request) noexcept;
    [[nodiscard]] Result<HostRequestToken> request_mode(HostSessionId session, HostRequestId request, std::string_view family_id, std::string_view mode_id) noexcept;
    [[nodiscard]] Result<HostRequestToken> request_command(HostSessionId session, HostRequestId request) noexcept;
    // Stop failures are nonterminal: ownership and the original correlation ID
    // remain outstanding until an explicit retry drains the backend.
    [[nodiscard]] Status report_stop_failure(HostRequestToken token, Status failure) noexcept;
    [[nodiscard]] Status retry_stop(HostRequestToken token) noexcept;
    [[nodiscard]] bool request_pending(HostRequestToken token) const noexcept;
    [[nodiscard]] bool can_cancel(HostRequestToken token) const noexcept;
    [[nodiscard]] Status observe_mode(HostSessionId session, std::string_view mode_id) noexcept;
    [[nodiscard]] Result<HostRequestToken> request_stop(HostSessionId session, HostRequestId request) noexcept;

    // Acceptance is not completion. Queued cancellation retires on take_work();
    // executing cancellation waits for complete(). Stop is never cancellable.
    [[nodiscard]] Status request_cancel(HostRequestToken token) noexcept;
    [[nodiscard]] bool cancellation_requested(HostRequestToken token) const noexcept;
    [[nodiscard]] Result<HostSessionWork> take_work() noexcept;
    [[nodiscard]] Status report_progress(HostRequestToken token, std::uint64_t completed, std::uint64_t total) noexcept;
    // Call and check before irreversible effects. A committed operation cannot
    // be cancelled. Event backpressure can reject this transition with busy.
    [[nodiscard]] Status mark_committed(HostRequestToken token) noexcept;
    [[nodiscard]] Status complete(HostRequestToken token, HostSessionEventKind outcome, Status status = Status::success(), bool retained_after_failed_start = false) noexcept;
    [[nodiscard]] Status report_fault(HostSessionId session, Status failure) noexcept;
    [[nodiscard]] Result<HostSessionEvent> poll_event() noexcept;
    [[nodiscard]] HostSessionSnapshot snapshot() const noexcept;
    [[nodiscard]] bool can_destroy() const noexcept;

private:
    static constexpr std::size_t no_slot = command_capacity;

    struct Pending
    {
        HostRequestToken token{};
        HostSessionOperation operation{};
        std::size_t mode{};
        std::uint64_t completed{};
        std::uint64_t total{};
        bool occupied{};
        bool dispatched{};
        bool cancel_requested{};
        bool committed{};
        bool retry_required{};
    };

    [[nodiscard]] Result<HostRequestToken> admit(HostSessionId session, HostRequestId request, HostSessionOperation operation, std::size_t mode) noexcept;
    [[nodiscard]] std::size_t find_pending(HostRequestToken token) const noexcept;
    [[nodiscard]] bool event_space(std::size_t required, std::size_t limit) const noexcept;
    void push_event(const HostSessionEvent& event) noexcept;
    void finish(std::size_t slot, HostSessionEventKind outcome, Status status, bool retained_after_failed_start = false) noexcept;
    void cancel_uncommitted() noexcept;

    std::span<const HostModuleDescriptor> mCatalog{host_module_catalog};
    std::array<Pending, command_capacity> mPending{};
    std::array<HostSessionEvent, event_capacity> mEvents{};
    std::size_t mEventHead{};
    std::size_t mEventCount{};
    std::size_t mReservations{};
    std::size_t mOutstanding{};
    std::size_t mExecuting{no_slot};
    std::size_t mSelectedFamily{};
    std::size_t mConfiguredFamily{mCatalog.size()};
    std::size_t mConfiguredMode{};
    std::size_t mActiveFamily{mCatalog.size()};
    std::size_t mActiveMode{};
    HostSessionId mSession{};
    HostRequestId mLastRequest{};
    HostSessionPhase mPhase{HostSessionPhase::unconfigured};
    HostSessionError mLastError{};
    bool mResourcesRetained{};
    bool mStopRequested{};
    bool mFaultLatched{};
};

static_assert(std::is_trivially_copyable_v<HostSessionWork>);
static_assert(std::is_trivially_copyable_v<HostSessionEvent>);
static_assert(std::is_trivially_copyable_v<HostSessionSnapshot>);
static_assert(sizeof(HostSessionModel) <= 8192U);

} // namespace modem_app
