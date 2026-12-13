/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The shared ALE receiver runs inline for finite replay and on a bounded
// processing worker for live capture. The host remains the sole source owner.
#include "terminal/module.hpp"

#include "shared/ale/baseline_cache.hpp"
#include "shared/ale/protocol_observation.hpp"
#include "shared/ale/receive_decoder.hpp"
#include "shared/audio/pcm16.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <thread>

namespace modem_ale_provider
{
namespace
{

using ::modem::common::Status;
using ::modem::common::StatusCode;
using namespace modem_app;
namespace mt = modem_app::terminal;

constexpr HostRequestId start_request_id = 1U;
constexpr HostRequestId stop_request_id = 2U;

static_assert(mt::replay_block_max_frames == AleReceiveDecoder::maximum_input_samples);
static_assert(std::tuple_size_v<AleAddressText> == std::tuple_size_v<decltype(mt::AleRxObservation{}.own_address)>);
static_assert(ale_input_identity_capacity == std::tuple_size_v<decltype(mt::AleRxObservation{}.input_identity)>);
static_assert(ale_channel_identity_capacity == std::tuple_size_v<decltype(mt::AleRxObservation{}.channel_identity)>);
static_assert(ale_channel_identity_capacity == std::tuple_size_v<decltype(mt::AleStationRxContext{}.channel_identity)>);

[[nodiscard]] mt::ModuleStatus to_module(Status status) noexcept
{
    switch (status.code)
    {
    case StatusCode::ok:
        return mt::ModuleStatus::ok;
    case StatusCode::invalid_argument:
    case StatusCode::invalid_configuration:
    case StatusCode::buffer_too_small:
        return mt::ModuleStatus::invalid;
    case StatusCode::unavailable:
        return mt::ModuleStatus::unavailable;
    case StatusCode::busy:
        return mt::ModuleStatus::busy;
    case StatusCode::io_error:
    case StatusCode::timeout:
    case StatusCode::internal_error:
        return mt::ModuleStatus::failed;
    }
    return mt::ModuleStatus::failed;
}

class PassiveClock final : public AleReceiveClock
{
public:
    // Configured before service Start and worker creation; immutable while receiving.
    void set_live(bool live) noexcept { mLive = live; }

    [[nodiscard]] AleObservationTime now() const noexcept override
    {
        AleObservationTime time{std::chrono::steady_clock::now(), std::nullopt};
        if (mLive)
        {
            time.utc = std::chrono::system_clock::now();
        }
        return time;
    }

private:
    bool mLive{};
};

// The host pushes bounded sample blocks through consume; this input only
// binds and retires the decoder. Discarding without finish never flushes.
class PassiveInput final : public AleReceiveInput
{
public:
    [[nodiscard]] Status decoder_status() const noexcept override { return Status::success(); }

    void set_protocol_sink(AleProtocolFrameSink* protocol) noexcept { mProtocol = protocol; }

    [[nodiscard]] Status start(const AleReceiveProfile& profile, AleReceiveEpoch epoch, AleObservationSink& sink) noexcept override
    {
        if (mDecoder.has_value())
        {
            return {StatusCode::busy, "ALE decoder is already bound"};
        }
        mDecoder.emplace();
        // The protocol FIFO is a live-only station surface; replay keeps its
        // exact pre-v5 observation flow.
        const auto opened = mDecoder->open(epoch, sink, 1U, profile.source == AleSourceKind::live ? mProtocol : nullptr);
        if (!opened.is_ok())
        {
            mDecoder.reset();
            return opened;
        }
        return Status::success();
    }

    [[nodiscard]] Status stop_and_drain() noexcept override
    {
        mDecoder.reset();
        return Status::success();
    }

    [[nodiscard]] AleReceiveDecoder* decoder() noexcept { return mDecoder.has_value() ? &*mDecoder : nullptr; }

private:
    std::optional<AleReceiveDecoder> mDecoder{};
    AleProtocolFrameSink* mProtocol{};
};

class AleProviderModule final : public mt::Module, public mt::AleReceive, private AleProtocolFrameSink
{
public:
    explicit AleProviderModule(mt::SessionStamp stamp) noexcept : mStamp{stamp} { mInput.set_protocol_sink(this); }
    AleProviderModule(const AleProviderModule&) = delete;
    AleProviderModule& operator=(const AleProviderModule&) = delete;
    AleProviderModule(AleProviderModule&&) = delete;
    AleProviderModule& operator=(AleProviderModule&&) = delete;
    ~AleProviderModule() = default;

    // Module ------------------------------------------------------------
    [[nodiscard]] mt::RoleViews roles() noexcept override { return {nullptr, this}; }

    [[nodiscard]] mt::ModuleDiagnostic diagnostic() const noexcept override
    {
        mt::ModuleDiagnostic copy{};
        copy.text = mDiagnosticText;
        if (mLiveFault.load(std::memory_order_acquire))
        {
            std::snprintf(copy.text.data(), copy.text.size(), "%s", "The live ALE decoder could not process its input.");
        }
        if (mDrained && mCancelledCopies != 0U)
        {
            copy.discarded_observations = mCancelledCopies;
        }
        return copy;
    }

    [[nodiscard]] mt::ModuleStatus start() noexcept override
    {
        if (!mApplied)
        {
            return mt::ModuleStatus::unavailable;
        }
        // Each root binds one decoder for one source attachment.
        if (mStartAttempted || mStopRequested)
        {
            return mt::ModuleStatus::invalid;
        }
        mStartAttempted = true;
        mClock.set_live(mSourceKind == mt::AudioSourceKind::device);
        const auto admitted = mService.start(start_request_id);
        if (!admitted)
        {
            return to_module(admitted.error());
        }
        mStartToken = admitted.value();
        const auto outcome = drain_control_outcome(mStartToken);
        if (outcome != mt::ModuleStatus::ok)
        {
            return outcome;
        }
        mStarted = true;
        mPhase = mt::AleRxPhase::streaming;
        mExpected = 0U;
        if (mSourceKind == mt::AudioSourceKind::device)
        {
            mLiveWorker = std::thread([this] { process_live(); });
        }
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] mt::ModuleStatus request_stop() noexcept override
    {
        mStopRequested = true;
        if (!mStarted || mStopCompleted)
        {
            return mt::ModuleStatus::ok;
        }
        if (mLiveWorker.joinable())
        {
            {
                const std::lock_guard lock{mLiveMutex};
                mLiveStop = true;
            }
            mLiveWake.notify_one();
            mLiveWorker.join();
        }
        if (mService.snapshot().session.stop_retry_required)
        {
            // Hold the original failed Stop and retry its exact correlation.
            const auto retried = mService.retry_stop(mStopToken);
            if (!retried.is_ok())
            {
                return to_module(retried);
            }
        }
        else
        {
            mStopToken = {mStartToken.session, stop_request_id};
            const auto admitted = mService.stop(mStopToken);
            if (!admitted)
            {
                return to_module(admitted.error());
            }
        }
        const auto outcome = drain_control_outcome(mStopToken);
        if (outcome != mt::ModuleStatus::ok)
        {
            return mService.snapshot().session.stop_retry_required ? mt::ModuleStatus::busy : outcome;
        }
        mStopCompleted = true;
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] mt::ModuleStatus drain() noexcept override
    {
        if (!mStopRequested)
        {
            return mt::ModuleStatus::invalid;
        }
        if (mStarted && !mStopCompleted)
        {
            return mt::ModuleStatus::busy;
        }
        // Retire unread copies without waiting for a consumer; the count is
        // diagnostic only and never gates cleanup.
        while (mService.poll_observation())
        {
            ++mCancelledCopies;
        }
        while (mService.poll_control_event())
        {
        }
        {
            // Unread protocol copies, bounded-queue drops and fence-retired
            // copies all count the same way: a diagnostic that never gates
            // cleanup.
            const std::lock_guard lock{mProtocolMutex};
            mCancelledCopies += mProtocolCount + mProtocolDropped.load(std::memory_order_relaxed) + mProtocolRetired;
            mProtocolCount = 0U;
        }
        if (!mService.can_destroy())
        {
            return mt::ModuleStatus::busy;
        }
        mDrained = true;
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] mt::ModuleStatus Release() noexcept override
    {
        if (!mDrained)
        {
            return mt::ModuleStatus::busy;
        }
        delete this;
        return mt::ModuleStatus::ok;
    }

    // AleReceive ----------------------------------------------------------
    [[nodiscard]] mt::ModuleStatus apply_profile(const mt::AleRxProfile& profile) noexcept override
    {
        if (mStartAttempted || mStopRequested)
        {
            return mt::ModuleStatus::invalid;
        }
        AleReceiveProfileDraft draft{};
        draft.own_address = profile.own_address;
        const bool live = profile.source_kind == mt::AudioSourceKind::device;
        if ((!live && profile.source_kind != mt::AudioSourceKind::file) || profile.source.session != mStamp ||
            profile.source.source == 0U || profile.source.epoch == 0U || (live && profile.declared_frequency_hz))
        {
            mApplied = false;
            return mt::ModuleStatus::invalid;
        }
        draft.source = live ? AleSourceKind::live : AleSourceKind::replay;
        draft.input_identity = profile.input_identity;
        draft.channel_identity = profile.channel_identity;
        draft.declared_frequency_hz = profile.declared_frequency_hz;
        draft.policy = AleReceivePolicy{true, false, false};
        const auto applied = mService.apply_profile(draft);
        mApplied = applied.has_value();
        mSourceKind = profile.source_kind;
        mSource = profile.source;
        return applied ? mt::ModuleStatus::ok : to_module(applied.error());
    }

    [[nodiscard]] mt::ModuleStatus consume_file(const mt::AudioBlockInfo& block, std::span<const std::byte> pcm) noexcept
    {
        if (block.first_frame != mExpected)
        {
            return mt::ModuleStatus::stale;
        }
        if (mService.has_pending_observations())
        {
            return mt::ModuleStatus::busy;
        }
        auto* decoder = mInput.decoder();
        if (decoder == nullptr)
        {
            return latch_fault("ALE replay decoder is not bound");
        }
        const auto processed = process_pcm(*decoder, pcm, mFileScratch);
        if (!processed.is_ok())
        {
            return latch_fault(processed.message);
        }
        mExpected += block.frames;
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] mt::ModuleStatus finish(std::uint64_t end_frame) noexcept override
    {
        if (mFinishDone)
        {
            // A duplicate exact successful finish has no further effects.
            return end_frame == mFinishedEnd ? mt::ModuleStatus::ok : mt::ModuleStatus::stale;
        }
        if (mPhase == mt::AleRxPhase::faulted)
        {
            return mFault;
        }
        if (!mStarted || mStopRequested || mSourceKind != mt::AudioSourceKind::file)
        {
            return mt::ModuleStatus::invalid;
        }
        if (end_frame == 0U)
        {
            return mt::ModuleStatus::invalid;
        }
        if (end_frame != mExpected)
        {
            return mt::ModuleStatus::stale;
        }
        if (mService.has_pending_observations())
        {
            return mt::ModuleStatus::busy;
        }
        auto* decoder = mInput.decoder();
        if (decoder == nullptr)
        {
            return latch_fault("ALE replay decoder is not bound");
        }
        const auto flushed = decoder->finish();
        if (!flushed.is_ok())
        {
            return latch_fault(flushed.message);
        }
        mFinishDone = true;
        mFinishedEnd = end_frame;
        mPhase = mt::AleRxPhase::eof;
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] mt::ModuleStatus submit(const mt::AudioBlockInfo& block, std::span<const std::byte> pcm,
                                          std::uint32_t input_level) noexcept override
    {
        if (mPhase == mt::AleRxPhase::faulted)
        {
            return mFault;
        }
        if (!mStarted || mStopRequested || mFinishDone || block.format != mt::replay_pcm16_format || block.frames == 0U ||
            block.frames > mt::replay_block_max_frames || pcm.size() != block.frames * 2U || input_level > mt::ale_unadjusted_input_level ||
            block.first_frame > std::numeric_limits<std::uint64_t>::max() - block.frames)
        {
            return mt::ModuleStatus::invalid;
        }
        if (block.source != mSource)
        {
            return mt::ModuleStatus::stale;
        }
        if (mSourceKind == mt::AudioSourceKind::file)
        {
            return input_level == mt::ale_unadjusted_input_level ? consume_file(block, pcm) : mt::ModuleStatus::invalid;
        }
        if (mLiveExpected && block.first_frame != *mLiveExpected)
        {
            return mt::ModuleStatus::stale;
        }
        const auto status = queue_live(block.first_frame, pcm, {}, input_level);
        if (status == mt::ModuleStatus::ok)
        {
            mLiveExpected = block.first_frame + block.frames;
        }
        return status;
    }

    [[nodiscard]] mt::ModuleStatus gap(const mt::AudioDiscontinuity& gap) noexcept override
    {
        if (mSourceKind != mt::AudioSourceKind::device || !mStarted || mStopRequested)
        {
            return mt::ModuleStatus::invalid;
        }
        if (gap.source.session != mStamp || gap.source.source != mSource.source || gap.source.epoch < mSource.epoch ||
            (gap.source.epoch == mSource.epoch && mLiveExpected && gap.next_frame < *mLiveExpected))
        {
            return mt::ModuleStatus::stale;
        }
        const auto status = queue_live(gap.next_frame, {});
        if (status == mt::ModuleStatus::ok)
        {
            mSource = gap.source;
            mLiveExpected = gap.next_frame;
        }
        return status;
    }

    [[nodiscard]] mt::ModuleResult<std::optional<mt::AleRxObservation>> poll() noexcept override
    {
        if (!mStarted || mDrained)
        {
            return std::unexpected{mt::ModuleStatus::invalid};
        }
        const auto polled = mService.poll_observation();
        if (!polled)
        {
            return std::optional<mt::AleRxObservation>{};
        }
        const auto& observation = polled.value();
        const auto source = mSourceKind == mt::AudioSourceKind::device ? AleSourceKind::live : AleSourceKind::replay;
        if (observation.origin != AleObservationOrigin::decoded || observation.source != source)
        {
            return std::unexpected{latch_fault("The ALE observation did not match the decoder's source")};
        }
        mt::AleRxObservation record{};
        record.session = mStamp;
        record.kind = map_kind(observation.kind);
        record.source_kind = mSourceKind;
        record.sequence = observation.sequence;
        record.segment = observation.position.segment;
        record.sample_index = observation.position.sample_index;
        record.own_address = observation.own_address;
        record.origin_address = observation.origin_address;
        record.destination_address = observation.destination_address;
        record.input_identity = observation.input_identity;
        record.channel_identity = observation.channel_identity;
        record.declared_frequency_hz = observation.declared_frequency_hz;
        record.confirmed_frequency_hz = observation.confirmed_frequency_hz;
        record.capture_tag = observation.capture_tag;
        if (observation.time.utc)
        {
            record.observed_utc_unix_milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(observation.time.utc->time_since_epoch()).count();
        }
        record.frame = observation.frame;
        return std::optional<mt::AleRxObservation>{record};
    }

    [[nodiscard]] mt::AleRxProgress progress() const noexcept override
    {
        if (mSourceKind == mt::AudioSourceKind::device)
        {
            const bool faulted = mLiveFault.load(std::memory_order_acquire);
            return {faulted ? mt::AleRxPhase::faulted : mPhase, faulted ? mt::ModuleStatus::failed : mFault,
                    mLiveProcessed.load(std::memory_order_relaxed), mService.snapshot().dropped_observations};
        }
        return {mPhase, mFault, mExpected, mService.snapshot().dropped_observations};
    }

    // AleReceive v5 (live-only) ---------------------------------------------
    [[nodiscard]] mt::ModuleStatus fence_channel(const mt::AleStationRxContext& context) noexcept override
    {
        if (mSourceKind != mt::AudioSourceKind::device || !mStarted || mStopRequested)
        {
            return mt::ModuleStatus::invalid;
        }
        if (context.generation == 0U || context.generation <= mLastFenceGeneration || context.channel_identity.front() == '\0')
        {
            return mt::ModuleStatus::invalid;
        }
        // The marker rides the same bounded queue, so it is ordered ahead of
        // every block of new-context audio the host admits after it.
        const auto queued = queue_live(context.next_frame, {}, context);
        if (queued != mt::ModuleStatus::ok)
        {
            return queued;
        }
        mLastFenceGeneration = context.generation;
        mLiveExpected = context.next_frame;
        {
            // The admission retires the previous scope: queued copies and a
            // pending loss belong to generations the host already rejects, so
            // a passive backlog can never fault a fresh scan. The counts stay
            // for the drain diagnostic.
            const std::lock_guard lock{mProtocolMutex};
            mAdmittedGeneration = context.generation;
            std::size_t kept = 0U;
            for (std::size_t index = 0U; index < mProtocolCount; ++index)
            {
                const auto& copy = mProtocolQueue[(mProtocolHead + index) % mProtocolQueue.size()];
                if (copy.channel_generation >= context.generation)
                {
                    mProtocolQueue[(mProtocolHead + kept) % mProtocolQueue.size()] = copy;
                    ++kept;
                }
                else
                {
                    ++mProtocolRetired;
                }
            }
            mProtocolCount = kept;
            mProtocolLost = false;
        }
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] mt::ModuleStatus poll_protocol(AleProtocolObservation& observation) noexcept override
    {
        if (mSourceKind != mt::AudioSourceKind::device || !mStarted || mDrained)
        {
            return mt::ModuleStatus::invalid;
        }
        const std::lock_guard lock{mProtocolMutex};
        if (mProtocolLost)
        {
            // An overflowed FIFO lost a complete frame: the consumer sees the
            // loss before any later event; nothing is accepted silently.
            mProtocolLost = false;
            return mt::ModuleStatus::failed;
        }
        if (mProtocolCount == 0U)
        {
            return mt::ModuleStatus::empty;
        }
        observation = mProtocolQueue[mProtocolHead];
        mProtocolHead = (mProtocolHead + 1U) % mProtocolQueue.size();
        --mProtocolCount;
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] mt::ModuleResult<mt::AleStationRxActivity> station_activity() const noexcept override
    {
        if (mSourceKind != mt::AudioSourceKind::device || !mStarted || mDrained)
        {
            return std::unexpected{mt::ModuleStatus::invalid};
        }
        // One coherent copy: a reader never pairs one fence's generation with
        // another fence's word evidence.
        const std::lock_guard lock{mProtocolMutex};
        return mActivity;
    }

private:
    struct LiveBlock
    {
        std::array<std::byte, mt::replay_block_max_frames * 2U> pcm{};
        std::uint64_t first_frame{};
        std::size_t bytes{}; // zero without a fence marks a discontinuity
        std::optional<mt::AleStationRxContext> fence{};
        std::uint32_t input_level{mt::ale_unadjusted_input_level};
    };

    [[nodiscard]] mt::ModuleStatus queue_live(std::uint64_t first_frame, std::span<const std::byte> pcm,
                                              const std::optional<mt::AleStationRxContext>& fence = {},
                                              std::uint32_t input_level = mt::ale_unadjusted_input_level) noexcept
    {
        {
            const std::lock_guard lock{mLiveMutex};
            if (mLiveFault.load(std::memory_order_acquire))
            {
                return mt::ModuleStatus::failed;
            }
            if (mLiveCount == mLiveQueue.size())
            {
                return mt::ModuleStatus::busy;
            }
            auto& block = mLiveQueue[(mLiveHead + mLiveCount) % mLiveQueue.size()];
            block.first_frame = first_frame;
            block.bytes = pcm.size();
            block.fence = fence;
            block.input_level = input_level;
            std::ranges::copy(pcm, block.pcm.begin());
            ++mLiveCount;
        }
        mLiveWake.notify_one();
        return mt::ModuleStatus::ok;
    }

    [[nodiscard]] static Status process_pcm(AleReceiveDecoder& decoder, std::span<const std::byte> pcm, std::span<float> scratch) noexcept
    {
        const auto frames = pcm.size() / 2U;
        for (std::size_t i = 0U; i < frames; ++i)
        {
            scratch[i] = static_cast<float>(mt::pcm16_sample(pcm[2U * i], pcm[2U * i + 1U])) / 32768.0F;
        }
        return decoder.process_audio(scratch.first(frames));
    }

    // The worker is the only writer: it publishes whole snapshots, carrying its
    // own generation, and trusts a decoder word only from its CURRENT segment,
    // so a word accepted before a fence or gap can never reappear afterward.
    void publish_activity(const AleReceiveDecoder& decoder, std::uint64_t generation, std::uint64_t segment, std::uint64_t position) noexcept
    {
        mt::AleStationRxActivity activity{};
        activity.generation = generation;
        activity.through_frame = position;
        if (const auto last_word = decoder.last_accepted_word(); last_word.has_value() && last_word->segment == segment)
        {
            activity.last_word_end = last_word->sample_index;
        }
        const std::lock_guard lock{mProtocolMutex};
        mActivity = activity;
    }

    // Per-channel noise baselines for this live session only (never
    // persisted): learned on quiet visits, seeded on arrival so a sounding
    // already in progress can still be measured against trusted quiet.
    // A visit's baseline is committed only at its departure, once the whole
    // visit has been processed: a weak burst whose quiet-looking blocks the
    // core later disowns (at its first accepted word) never reaches the cache.
    // Trade-off: a visit that ends inside a burst keeps the older entry, and a
    // visit that ends before any decode cannot prove its quiet. The figure is
    // measured against presumed quiet, not proof against interference the
    // receiver cannot decode.
    struct BaselineVisit
    {
        AleBaselineCache cache{};
        std::optional<AleBaselineKey> key{}; // this visit's confirmed channel, if any
        std::optional<std::chrono::steady_clock::time_point> seed_expires{};
        std::optional<std::chrono::steady_clock::time_point> last_pcm_at{};
    };

    static AleBaselineKey baseline_key(std::uint64_t frequency_hz, std::optional<std::uint32_t> input_level) noexcept
    {
        return {frequency_hz, input_level.value_or(mt::ale_unadjusted_input_level)};
    }

    // Before each block's PCM: an imported seed past its cap is retired before
    // it can be chosen (after a pause especially). A burst that already latched
    // it keeps its reference under the core's own rules.
    static void retire_expired_seed(AleReceiveDecoder& decoder, BaselineVisit& visit) noexcept
    {
        if (visit.seed_expires && std::chrono::steady_clock::now() >= *visit.seed_expires)
        {
            decoder.clear_snr_baseline_seed();
            visit.seed_expires.reset();
        }
    }

    // At departure only: stores the fully processed visit's newest trusted
    // quiet. The core refuses while a burst holds the learner, while its
    // snapshots are suspect after a burst, before this visit proved its own
    // quiet, and while only an imported seed is present; a refusal keeps the
    // older entry and its original age.
    static void learn_at_departure(AleReceiveDecoder& decoder, BaselineVisit& visit) noexcept
    {
        ::modem::m141::Ale2GToneSnrBaselineSeed seed{};
        if (!visit.key || !visit.last_pcm_at || !decoder.export_snr_baseline(seed))
        {
            return;
        }
        const auto age = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>{static_cast<double>(seed.age_samples) / static_cast<double>(AleReceiveDecoder::sample_rate_hz)});
        // Departure can follow a long suspension. Staged PCM drained by the
        // export still arrived in the last processed block of this visit.
        visit.cache.store(*visit.key, {seed.mean_block_power, seed.quiet_blocks}, *visit.last_pcm_at - age);
    }

    // On arrival, after the fence and before the first PCM of the visit.
    static void arrive(AleReceiveDecoder& decoder, BaselineVisit& visit, std::uint64_t frequency_hz, std::optional<std::uint32_t> input_level) noexcept
    {
        visit.key = frequency_hz == 0U ? std::optional<AleBaselineKey>{} : std::optional{baseline_key(frequency_hz, input_level)};
        visit.seed_expires.reset();
        visit.last_pcm_at.reset();
        if (!visit.key)
        {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        const auto cached = visit.cache.lookup(*visit.key, now);
        if (!cached)
        {
            return;
        }
        const auto age_samples = static_cast<std::uint64_t>(std::chrono::duration<double>{cached->age}.count() * static_cast<double>(AleReceiveDecoder::sample_rate_hz));
        const ::modem::m141::Ale2GToneSnrBaselineSeed seed{cached->measurement.mean_block_power, cached->measurement.quiet_blocks, 0U, age_samples};
        if (decoder.import_snr_baseline(seed))
        {
            visit.seed_expires = now + (AleBaselineCache::maximum_age - cached->age);
        }
    }

    void process_live() noexcept
    {
        auto& decoder = *mInput.decoder();
        std::uint64_t generation{};
        std::uint64_t segment = 1U;
        std::uint64_t position{};
        std::optional<std::uint32_t> last_input_level;
        std::array<float, mt::replay_block_max_frames> samples{};
        BaselineVisit baselines{};
        for (;;)
        {
            LiveBlock block{};
            {
                std::unique_lock lock{mLiveMutex};
                mLiveWake.wait(lock, [this] { return mLiveStop || mLiveCount != 0U; });
                if (mLiveStop)
                {
                    return;
                }
                block = mLiveQueue[mLiveHead];
                mLiveHead = (mLiveHead + 1U) % mLiveQueue.size();
                --mLiveCount;
            }
            if (block.fence.has_value())
            {
                // The gap flushes a partial frame while it is still tagged with
                // the OLD context (the framer keeps borrowing the previous
                // slot's text); only then does the new identity take effect.
                const auto next_slot = mWorkerIdentitySlot ^ 1U;
                mWorkerIdentitySlots[next_slot] = block.fence->channel_identity;
                learn_at_departure(decoder, baselines); // the old channel's fully processed visit
                if (!decoder.notify_gap({++segment, block.first_frame}).is_ok())
                {
                    mLiveFault.store(true, std::memory_order_release);
                    return;
                }
                position = block.first_frame;
                mWorkerIdentitySlot = next_slot;
                const auto frequency = block.fence->confirmed_frequency_hz;
                decoder.set_capture_channel(std::string_view{mWorkerIdentitySlots[next_slot].data()}, frequency == 0U ? std::optional<std::uint64_t>{} : std::optional{frequency},
                                            block.fence->generation);
                arrive(decoder, baselines, frequency, last_input_level);
                generation = block.fence->generation;
                publish_activity(decoder, generation, segment, position);
                continue;
            }
            // A late attachment begins at its first captured frame. A gap
            // changes segment even when the capture offset restarts at zero.
            if (block.bytes == 0U || position != block.first_frame)
            {
                if (!decoder.notify_gap({++segment, block.first_frame}).is_ok())
                {
                    mLiveFault.store(true, std::memory_order_release);
                    return;
                }
                position = block.first_frame;
                // An unexplained capture gap may be a device or path change:
                // no learned baseline stays comparable (a retune fence is not this).
                baselines.cache.clear();
                baselines.key.reset(); // the old visit is gone: nothing to commit at the next fence
                baselines.seed_expires.reset();
                baselines.last_pcm_at.reset();
            }
            const auto frames = block.bytes / 2U;
            if (frames != 0U)
            {
                if (last_input_level && *last_input_level != block.input_level)
                {
                    decoder.invalidate_snr_baseline();
                    // Every baseline was learned at the old level: none applies now.
                    decoder.clear_snr_baseline_seed();
                    baselines.cache.clear();
                    baselines.seed_expires.reset();
                }
                last_input_level = block.input_level;
                retire_expired_seed(decoder, baselines);
                // The visit is keyed by the level its PCM actually carries: the
                // first block of a session binds it, a real change re-keys it.
                if (baselines.key && baselines.key->input_level != block.input_level)
                {
                    baselines.key = baseline_key(baselines.key->frequency_hz, block.input_level);
                }
                const auto pcm_observed_at = std::chrono::steady_clock::now();
                if (!process_pcm(decoder, std::span{block.pcm}.first(block.bytes), samples).is_ok())
                {
                    mLiveFault.store(true, std::memory_order_release);
                    return;
                }
                baselines.last_pcm_at = pcm_observed_at;
            }
            position += frames;
            mLiveProcessed.fetch_add(frames, std::memory_order_relaxed);
            publish_activity(decoder, generation, segment, position);
        }
    }

    // The loaded live station root opts in to recovered leading-repeat
    // replies; the sink is only ever wired for a live source, so replay can
    // never reach this answer.
    [[nodiscard]] bool accept_recovered_leading_repeat() const noexcept override { return true; }

    // Called by the framer on the live worker during process_pcm. The copy is
    // bounded; a full queue counts a drop and never blocks the worker.
    void on_protocol_frame(const ::modem::m141::Ale2GReceivedFrame& frame, AleReceiveEpoch epoch, AleSamplePosition end, std::uint64_t channel_generation,
                           std::optional<AleLocalQuality> quality) noexcept override
    {
        const std::lock_guard lock{mProtocolMutex};
        if (channel_generation < mAdmittedGeneration)
        {
            // An in-flight frame from a retired scope: the host rejects its
            // generation anyway, so it neither queues nor latches a loss.
            ++mProtocolRetired;
            return;
        }
        if (mProtocolCount == mProtocolQueue.size())
        {
            mProtocolDropped.fetch_add(1U, std::memory_order_relaxed);
            mProtocolLost = true;
            return;
        }
        auto& copy = mProtocolQueue[(mProtocolHead + mProtocolCount) % mProtocolQueue.size()];
        copy.frame = frame;
        copy.epoch = epoch;
        copy.reception_end = end;
        copy.channel_generation = channel_generation;
        copy.local_quality = quality;
        copy.observed_at = std::chrono::steady_clock::now();
        ++mProtocolCount;
    }

    [[nodiscard]] static mt::AleRxObservationKind map_kind(AleObservationKind kind) noexcept
    {
        switch (kind)
        {
        case AleObservationKind::sounding:
            return mt::AleRxObservationKind::sounding;
        case AleObservationKind::call:
            return mt::AleRxObservationKind::call;
        case AleObservationKind::partial_frame:
            return mt::AleRxObservationKind::partial_frame;
        case AleObservationKind::discontinuity:
            return mt::AleRxObservationKind::discontinuity;
        }
        return mt::AleRxObservationKind::discontinuity;
    }

    [[nodiscard]] mt::ModuleStatus latch_fault(const char* text) noexcept
    {
        mPhase = mt::AleRxPhase::faulted;
        mFault = mt::ModuleStatus::failed;
        std::snprintf(mDiagnosticText.data(), mDiagnosticText.size(), "%s", text);
        return mFault;
    }

    // Drain every control outcome the service queued and report the terminal
    // outcome for the given token. The bounded event queue must stay empty.
    [[nodiscard]] mt::ModuleStatus drain_control_outcome(HostRequestToken token) noexcept
    {
        std::optional<AleControlEvent> outcome{};
        while (true)
        {
            auto event = mService.poll_control_event();
            if (!event)
            {
                break;
            }
            if (matches_ale_control_outcome(token, event.value()))
            {
                outcome = event.value();
            }
        }
        if (!outcome.has_value())
        {
            return mt::ModuleStatus::failed;
        }
        if (outcome->event.kind == HostSessionEventKind::completed)
        {
            return mt::ModuleStatus::ok;
        }
        const auto code = outcome->event.error.code;
        return code == StatusCode::ok ? mt::ModuleStatus::failed : to_module({code, ""});
    }

    mt::SessionStamp mStamp{};
    PassiveInput mInput{};
    PassiveClock mClock{};
    AleReceiveService mService{mInput, mClock};
    HostRequestToken mStartToken{};
    HostRequestToken mStopToken{};
    std::uint64_t mExpected{};
    std::uint64_t mFinishedEnd{};
    std::uint64_t mCancelledCopies{};
    std::array<char, 96U> mDiagnosticText{};
    mt::AudioSourceKind mSourceKind{mt::AudioSourceKind::file};
    mt::AudioSourceStamp mSource{};
    std::array<float, mt::replay_block_max_frames> mFileScratch{};
    static constexpr std::size_t protocol_queue_capacity = 8U;

    std::optional<std::uint64_t> mLiveExpected{};
    std::array<LiveBlock, 4U> mLiveQueue{};
    std::array<AleProtocolObservation, protocol_queue_capacity> mProtocolQueue{};
    mutable std::mutex mProtocolMutex{};
    std::size_t mProtocolHead{};
    std::size_t mProtocolCount{};
    bool mProtocolLost{};
    std::atomic<std::uint64_t> mProtocolDropped{};
    std::uint64_t mProtocolRetired{};
    std::uint64_t mAdmittedGeneration{};
    mt::AleStationRxActivity mActivity{};
    std::array<std::array<char, ale_channel_identity_capacity>, 2U> mWorkerIdentitySlots{};
    std::size_t mWorkerIdentitySlot{};
    std::uint64_t mLastFenceGeneration{};
    std::mutex mLiveMutex{};
    std::condition_variable mLiveWake{};
    std::thread mLiveWorker{};
    std::atomic<std::uint64_t> mLiveProcessed{};
    std::atomic<bool> mLiveFault{};
    std::size_t mLiveHead{};
    std::size_t mLiveCount{};
    bool mLiveStop{};
    mt::AleRxPhase mPhase{mt::AleRxPhase::streaming};
    mt::ModuleStatus mFault{mt::ModuleStatus::ok};
    bool mApplied{};
    bool mStartAttempted{};
    bool mStarted{};
    bool mFinishDone{};
    bool mStopRequested{};
    bool mStopCompleted{};
    bool mDrained{};
};

} // namespace
} // namespace modem_ale_provider

// The factory is inert: it copies the stamp and allocates; no device, file,
// decoder or worker is touched before Start.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_ale_provider::AleProviderModule{stamp};
}
