/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "audio_fanout.hpp"
#include "module_registry.hpp"

namespace modem_app::terminal
{

enum class RecordingEnd : std::uint8_t
{
    none,
    stopped,
    discontinuity,
    failed
};

// Source-owner counterpart to the provider's file worker. The borrowed
// fan-out must outlive the route and remain on the same control thread.
class RecordingSession final
{
public:
    explicit RecordingSession(ModuleRegistry& registry) noexcept : mRegistry{registry} {}
    RecordingSession(const RecordingSession&) = delete;
    RecordingSession& operator=(const RecordingSession&) = delete;

    [[nodiscard]] ModuleStatus start(AudioFanout& fanout, const std::filesystem::path& library, std::string_view destination,
                                     const AudioInputSnapshot& input) noexcept;
    [[nodiscard]] ModuleStatus step() noexcept;
    [[nodiscard]] ModuleStatus stop(bool source_fault = false) noexcept;
    [[nodiscard]] bool active() const noexcept { return mModule.value != 0U; }
    [[nodiscard]] bool finalizing() const noexcept { return active() && mFanout == nullptr; }
    [[nodiscard]] RecordingProgress progress() const noexcept { return mProgress; }
    [[nodiscard]] RecordingEnd end_reason() const noexcept { return mEnd; }

private:
    void end(RecordingEnd reason) noexcept;
    [[nodiscard]] ModuleStatus feed() noexcept;

    ModuleRegistry& mRegistry;
    ModuleId mModule{};
    AudioFanout* mFanout{};
    AudioSourceStamp mSource{};
    SubscriptionId mSubscription{};
    std::optional<AudioBlockInfo> mPending{};
    std::array<std::byte, audio_block_max_bytes> mBytes{};
    std::uint64_t mAccepted{};
    RecordingProgress mProgress{};
    RecordingEnd mEnd{RecordingEnd::none};
};

} // namespace modem_app::terminal
