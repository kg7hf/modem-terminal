/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_collection.hpp"

#include "replay_session.hpp"

#include <algorithm>
#include <cstdio>
#include <locale>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>

namespace modem_app::terminal
{
namespace
{

using Clock = std::chrono::steady_clock;
constexpr auto tx_drain_wait = std::chrono::seconds{1};

std::uint64_t monotonic_ns() noexcept
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

std::uint64_t offset_us(std::uint64_t origin, std::uint64_t time) noexcept
{
    return time < origin ? 0U : (time - origin) / 1000U;
}

std::string_view outcome_text(AudioTxBurstOutcome outcome) noexcept
{
    switch (outcome)
    {
    case AudioTxBurstOutcome::played:
        return "audio_reported_played";
    case AudioTxBurstOutcome::aborted:
        return "aborted";
    case AudioTxBurstOutcome::faulted:
        return "faulted";
    case AudioTxBurstOutcome::pending:
        return "unsettled";
    }
    return "unknown";
}

void write_file_row(std::ostream& out, std::string_view direction, const AudioRecordingSnapshot& file)
{
    if (!file.path)
    {
        return;
    }
    out << "wav," << direction << ",\"";
    const auto path = file.path->generic_u8string();
    for (const char8_t character : path)
    {
        if (character == u8'"')
        {
            out << '"';
        }
        out << static_cast<char>(character);
    }
    out << "\",";
    if (file.format)
    {
        const auto& format = *file.format;
        out << format.sample_rate_hz << ',' << static_cast<unsigned>(format.channels) << ',' << static_cast<unsigned>(format.container_bits) << ',' << static_cast<unsigned>(format.valid_bits);
    }
    else
    {
        out << ",,,";
    }
    out << ',' << file.committed_frames << '\n';
}

bool write_timing(const std::filesystem::path& path, std::uint64_t started_ns, std::optional<std::uint64_t> rx_attached_ns, const AudioRecordingSnapshot& rx, const AudioRecordingSnapshot& tx,
                  const std::vector<AudioTxBurst>& bursts)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "modem-terminal recording timing v1\n"
        << "# Times are host monotonic offsets from Recording Start. They do not prove DAC or RF timing.\n"
        << "# TX WAV concatenates accepted modem output; silence between bursts is not inserted.\n"
        << "# wav,direction,path,rate_hz,channels,container_bits,valid_bits,committed_frames\n";
    write_file_row(out, "rx", rx);
    write_file_row(out, "tx", tx);
    if (rx_attached_ns)
    {
        out << "rx_attached_us," << offset_us(started_ns, *rx_attached_ns) << '\n';
    }

    out << "# tx_burst,stream,request,playback_first_frame,observation_first_frame,accepted_frames,wav_frames,"
           "first_accepted_us,last_accepted_us,begin_observed_us,declared_playback_end,finish_observed_us,"
           "observed_played_frames,observed_outcome,observed_outcome_us\n";
    for (const auto& burst : bursts)
    {
        const auto committed = burst.observation_first_frame < tx.committed_frames ? std::min(burst.accepted_frames, tx.committed_frames - burst.observation_first_frame) : 0U;
        out << "tx_burst," << burst.token.stream << ',' << burst.token.request << ',' << burst.playback_first_frame << ',' << burst.observation_first_frame << ',' << burst.accepted_frames << ','
            << committed << ',' << offset_us(started_ns, burst.first_accepted_monotonic_ns) << ',' << offset_us(started_ns, burst.last_accepted_monotonic_ns) << ',';
        const auto optional_time = [&](std::optional<std::uint64_t> time)
        {
            if (time)
            {
                out << offset_us(started_ns, *time);
            }
            out << ',';
        };
        optional_time(burst.begin_monotonic_ns);
        if (burst.declared_end_frame)
        {
            out << *burst.declared_end_frame;
        }
        out << ',';
        optional_time(burst.finish_monotonic_ns);
        if (burst.progress)
        {
            out << burst.progress->played_frames;
        }
        out << ',' << outcome_text(burst.outcome) << ',';
        if (burst.outcome_monotonic_ns != 0U)
        {
            out << offset_us(started_ns, burst.outcome_monotonic_ns);
        }
        out << '\n';
    }
    const auto bytes = out.str();
    std::FILE* file{};
#if defined(_WIN32)
    if (_wfopen_s(&file, path.c_str(), L"wbx") != 0)
    {
        return false;
    }
#else
    file = std::fopen(path.c_str(), "wbx");
#endif
    if (file == nullptr)
    {
        return false;
    }
    const bool written = std::fwrite(bytes.data(), 1U, bytes.size(), file) == bytes.size();
    const bool closed = std::fclose(file) == 0;
    return written && closed;
}

} // namespace

std::filesystem::path RecordingCollection::timing_path_for(const std::filesystem::path& tx_path)
{
    auto timing = tx_path;
    timing += ".timing.csv";
    return timing;
}

bool RecordingCollection::active() const noexcept
{
    return can_stop() || mTimingWrite.valid();
}

bool RecordingCollection::can_stop() const noexcept
{
    return mRx.recorder.active() || mTx.recorder.active() || mTxObserving;
}

bool RecordingCollection::rx_pending() const noexcept
{
    return mRx.recorder.active() && (!mRx.recorder.finalizing() || mRx.latest == ModuleStatus::busy);
}

bool RecordingCollection::retrying() const noexcept
{
    return (mRx.recorder.finalizing() && mRx.latest == ModuleStatus::busy) || (mTx.recorder.finalizing() && mTx.latest == ModuleStatus::busy) ||
           (mTxDrainDeadline && mTx.recorder.active() && !mTx.recorder.finalizing()) || mTimingWrite.valid();
}

void RecordingCollection::publish(Track& track, ModuleStatus status)
{
    track.latest = status;
    const auto progress = track.recorder.progress();
    const auto end = track.recorder.end_reason();
    track.view.committed_frames = progress.committed_frames;
    if (track.recorder.finalizing() && status == ModuleStatus::busy)
    {
        track.view.state = AudioRecordingState::finalizing;
        track.view.detail = "Finalizing the WAV file.";
    }
    else if (end == RecordingEnd::failed || progress.fault != ModuleStatus::ok || (status != ModuleStatus::ok && status != ModuleStatus::busy))
    {
        track.view.state = AudioRecordingState::faulted;
        track.view.detail = track.recorder.finalizing() ? "Retry Stop recording to finish cleanup." : "Check the destination, file access and supported audio format.";
    }
    else if (end == RecordingEnd::discontinuity || (track.partial && !track.recorder.active()))
    {
        track.view.state = AudioRecordingState::partial;
        track.view.detail = "The WAV contains the recorded prefix.";
    }
    else if (end == RecordingEnd::stopped)
    {
        track.view.state = AudioRecordingState::complete;
        track.view.detail.clear();
    }
    else if (track.recorder.active())
    {
        track.view.state = AudioRecordingState::recording;
        track.view.detail.clear();
    }
}

void RecordingCollection::start_track(Track& track, AudioFanout& fanout, const AudioInputSnapshot& input, const std::filesystem::path& path)
{
    if (!mRecordingsDirectory.empty() && path.parent_path().lexically_normal() == mRecordingsDirectory.lexically_normal())
    {
        std::error_code error;
        std::filesystem::create_directory(mRecordingsDirectory, error);
        if (error)
        {
            track.latest = ModuleStatus::failed;
            track.view.state = AudioRecordingState::faulted;
            track.view.detail = "Cannot create the Recordings folder beside the application.";
            return;
        }
    }
    const auto destination = replay_path_utf8(path);
    const auto status = destination ? track.recorder.start(fanout, mLibrary, *destination, input) : destination.error();
    publish(track, status);
}

void RecordingCollection::start(const RecordingStartRequest& request, AudioFanout* rx, const AudioInputSnapshot& rx_input, const std::optional<AudioFormat>& tx_format)
{
    mRx.view = {};
    mTx.view = {};
    mRx.partial = false;
    mTx.partial = false;
    mRx.latest = ModuleStatus::ok;
    mTx.latest = ModuleStatus::ok;
    mTxDrainDeadline.reset();
    mStartedNs = monotonic_ns();
    mRxAttachedNs.reset();
    mBursts.clear();
    mPendingTimingPath.reset();
    mWrittenTimingPath.reset();
    mTimingDetail.clear();
    if (records_rx(request.direction))
    {
        mRx.view = {.state = AudioRecordingState::starting, .path = request.rx_path, .format = rx_input.actual_format};
        if (rx != nullptr)
        {
            start_track(mRx, *rx, rx_input, request.rx_path);
            if (mRx.view.state == AudioRecordingState::recording)
            {
                mRxAttachedNs = monotonic_ns();
            }
        }
        else
        {
            mRx.view.state = AudioRecordingState::faulted;
            mRx.view.detail = "The Audio input changed before Recording started.";
        }
    }
    if (records_tx(request.direction))
    {
        mTx.view = {.state = AudioRecordingState::starting, .path = request.tx_path, .format = tx_format};
        const auto& endpoints = mAudio.endpoints();
        if (request.tx_stream != endpoints.playback_stream || !endpoints.actual_playback || tx_format != endpoints.actual_playback->format || endpoints.cleanup_pending)
        {
            mTx.view.state = AudioRecordingState::faulted;
            mTx.view.detail = "The modem output changed before Recording started.";
            return;
        }
        const auto tx_input = mAudio.begin_tx_observation();
        if (!tx_input)
        {
            mTx.view.state = AudioRecordingState::faulted;
            mTx.view.detail = "Modem output is unavailable for Recording.";
            return;
        }
        mTxObserving = true;
        mTx.view.format = tx_input->actual_format;
        start_track(mTx, mAudio.tx_subscriptions(), *tx_input, request.tx_path);
        if (mTx.view.state == AudioRecordingState::recording)
        {
            mPendingTimingPath = timing_path_for(request.tx_path);
        }
        else
        {
            mAudio.end_tx_observation();
            retire_tx_observation();
        }
    }
}

void RecordingCollection::step_track(Track& track)
{
    if (!track.recorder.active() || (track.recorder.finalizing() && track.latest != ModuleStatus::busy))
    {
        return;
    }
    auto status = track.recorder.step();
    if (status != ModuleStatus::ok && status != ModuleStatus::busy && track.recorder.finalizing())
    {
        status = track.recorder.stop();
    }
    publish(track, status);
}

void RecordingCollection::step_rx()
{
    step_track(mRx);
}

void RecordingCollection::step_tx()
{
    if (mTxDrainDeadline && mTx.recorder.active() && !mTx.recorder.finalizing() && Clock::now() >= *mTxDrainDeadline)
    {
        // A persistently busy writer must not hold Stop indefinitely. Retain
        // and disclose the recorded prefix, then check the writer's close.
        publish(mTx, mTx.recorder.stop(true));
    }
    else
    {
        step_track(mTx);
    }
    if (mTxObserving && mTx.recorder.finalizing())
    {
        mAudio.end_tx_observation(mTx.recorder.end_reason() != RecordingEnd::stopped);
    }
    retire_tx_observation();
    update_timing();
    if (mTxDrainDeadline && mTx.recorder.active() && !mTx.recorder.finalizing())
    {
        mTx.view.state = AudioRecordingState::finalizing;
        mTx.view.detail = "Draining accepted modem output.";
    }
}

void RecordingCollection::retire_tx_observation()
{
    if (!mTxObserving || mTx.recorder.active())
    {
        return;
    }
    const bool incomplete = mTx.recorder.end_reason() == RecordingEnd::discontinuity;
    mAudio.end_tx_observation(incomplete);
    if (mAudio.tx_observation_partial() && mTx.view.state == AudioRecordingState::complete)
    {
        mTx.view.state = AudioRecordingState::partial;
        mTx.view.detail = "The WAV contains the recorded prefix.";
    }
    const auto timeline = mAudio.tx_observation_timeline();
    mBursts.assign(timeline.begin(), timeline.end());
    if (const auto status = mAudio.release_tx_observation(); status != ModuleStatus::ok)
    {
        mTx.latest = status;
        mTx.view.state = AudioRecordingState::faulted;
        mTx.view.detail = "Retry Stop recording to release the modem output observation.";
        return;
    }
    mTxObserving = false;
    mTxDrainDeadline.reset();
}

void RecordingCollection::update_timing()
{
    if (mTimingWrite.valid())
    {
        if (mTimingWrite.wait_for(std::chrono::seconds{0}) == std::future_status::ready)
        {
            const auto path = std::exchange(mPendingTimingPath, std::nullopt);
            if (mTimingWrite.get())
            {
                mWrittenTimingPath = path;
                mTimingDetail.clear();
            }
            else
            {
                mTimingDetail = "Could not write the timing file. The WAV results are unchanged.";
            }
        }
    }
    else if (mPendingTimingPath && !can_stop())
    {
        mTimingDetail = "Writing the TX timing file.";
        // The file job owns its receipt. Checked stop can wait for the result,
        // while an explicit retained exit can release the host without joining
        // a thread stalled on its destination filesystem.
        std::packaged_task<bool()> write{[path = *mPendingTimingPath, started = mStartedNs, rx_attached = mRxAttachedNs, rx = mRx.view, tx = mTx.view, bursts = std::move(mBursts)]
                                         { return write_timing(path, started, rx_attached, rx, tx, bursts); }};
        mTimingWrite = write.get_future();
        std::thread{std::move(write)}.detach();
    }
}

ModuleStatus RecordingCollection::stop(bool interrupted)
{
    if (mRx.recorder.active())
    {
        publish(mRx, mRx.recorder.stop(interrupted));
    }
    if (mTx.recorder.active())
    {
        const auto now = Clock::now();
        if (!mTxDrainDeadline)
        {
            mAudio.end_tx_observation(interrupted);
            mTxDrainDeadline = now + tx_drain_wait;
        }
        mTx.partial = mTx.partial || interrupted;
        if (mTx.recorder.finalizing())
        {
            publish(mTx, mTx.recorder.stop(interrupted));
        }
    }
    step_tx();
    for (const auto* track : {&mRx, &mTx})
    {
        if ((track->recorder.active() || (track == &mTx && mTxObserving)) && track->latest != ModuleStatus::ok && track->latest != ModuleStatus::busy)
        {
            return track->latest;
        }
    }
    return active() ? ModuleStatus::busy : ModuleStatus::ok;
}

} // namespace modem_app::terminal
