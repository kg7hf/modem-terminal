/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_fanout.hpp"
#include "module_registry.hpp"
#include "session_host.hpp"

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace modem_app::terminal
{

struct ReplayPaths
{
    std::filesystem::path audio_module;
    std::filesystem::path ale_module;
    std::filesystem::path wav;
};

[[nodiscard]] ModuleResult<std::string> replay_path_utf8(const std::filesystem::path& path) noexcept;

enum class ReplayStep : std::uint8_t
{
    block,
    eof
};

// One owner drives both modules. A rejected downstream block remains in the
// fixed host buffer until its retry or checked cancellation.
class ReplaySession final
{
public:
    explicit ReplaySession(ModuleRegistry& registry) noexcept : mRegistry{registry} {}

    [[nodiscard]] ModuleResult<SessionStamp> start(const ReplayPaths& paths, const std::optional<AleRxProfile>& profile) noexcept;
    [[nodiscard]] ModuleStatus pause(SessionStamp session, bool paused) noexcept;
    [[nodiscard]] ModuleResult<ReplayStep> step(SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<std::optional<AleRxObservation>> poll(SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<AleRxProgress> progress(SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus stop() noexcept;
    // An enabled route starts with the next unread source frame. Retiring
    // this subscriber leaves the file and all other subscriptions running.
    [[nodiscard]] ModuleStatus route_ale(SessionStamp session, const std::filesystem::path& path, const std::optional<AleRxProfile>& profile) noexcept;

    [[nodiscard]] ModuleResult<AudioFanout*> audio_subscriptions(SessionStamp session) noexcept;
    [[nodiscard]] ModuleResult<SubscriptionId> attach_audio_observer(SessionStamp session) noexcept;
    [[nodiscard]] ModuleStatus detach_audio_observer(SessionStamp session, SubscriptionId subscription) noexcept;
    [[nodiscard]] ModuleResult<AudioCaptureResult> take_audio_observer(SessionStamp session, SubscriptionId subscription, std::span<std::byte> output) noexcept;
    [[nodiscard]] ModuleResult<AudioSubscriptionStats> audio_observer_stats(SessionStamp session, SubscriptionId subscription) const noexcept;
    [[nodiscard]] ModuleResult<AudioInputSnapshot> input_snapshot(SessionStamp session) noexcept;
    [[nodiscard]] SubscriptionId ale_audio_subscription() const noexcept { return mAleInput; }
    [[nodiscard]] bool ale_cleanup_pending() const noexcept { return mAle.value != 0U && mAleInput.value == 0U; }
    [[nodiscard]] ModuleResult<std::optional<std::uint64_t>> total_file_frames(SessionStamp session) noexcept;

    [[nodiscard]] std::string_view stage() const noexcept { return mStage; }
    [[nodiscard]] ModuleDiagnostics diagnostics() const noexcept { return mRegistry.diagnostics(); }

private:
    [[nodiscard]] ModuleStatus open(SessionStamp session, const ReplayPaths& paths, const std::optional<AleRxProfile>& profile) noexcept;
    [[nodiscard]] ModuleStatus load_ale(SessionStamp session, const std::filesystem::path& path, const AleRxProfile& profile) noexcept;
    [[nodiscard]] ModuleStatus retire_ale() noexcept;
    [[nodiscard]] ModuleStatus active(SessionStamp session) const noexcept;
    [[nodiscard]] bool matched_completion(RequestToken token, ModuleStatus status) noexcept;

    ModuleRegistry& mRegistry;
    AudioFanout mAudioFanout{};
    AudioSourceStamp mAudioSource{};
    SubscriptionId mAleInput{};
    SessionHost mHost{};
    ModuleId mAudio{};
    ModuleId mAle{};
    RequestToken mStop{};
    std::array<std::byte, 2U * (file_audio_rate_hz / 100U)> mPcmBytes{};
    std::optional<AudioBlockInfo> mPending{};
    std::optional<AudioMeter> mFileMeter{};
    std::uint64_t mFilePosition{};
    std::uint64_t mAleOrigin{};
    std::uint64_t mAleSequenceBase{};
    std::uint64_t mProcessed{};
    std::uint64_t mLastSequence{};
    bool mPaused{};
    bool mFileEof{};
    bool mFinished{};
    std::string_view mStage{"idle"};
};

} // namespace modem_app::terminal
