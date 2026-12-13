/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recording_module.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>

namespace modem_modules
{
namespace
{

using ::modem::common::Status;
using ::modem::common::StatusCode;
namespace terminal = ::modem_app::terminal;

[[nodiscard]] bool nonzero_stamp(const terminal::AudioSourceStamp& stamp) noexcept
{
    return stamp.session.session != 0U && stamp.session.generation != 0U && stamp.source != 0U;
}

[[nodiscard]] terminal::ModuleStatus map_status_public(const Status& status) noexcept
{
    switch (status.code)
    {
    case StatusCode::busy:
        return terminal::ModuleStatus::busy;
    case StatusCode::invalid_argument:
    case StatusCode::invalid_configuration:
        return terminal::ModuleStatus::invalid;
    case StatusCode::unavailable:
        return terminal::ModuleStatus::unavailable;
    default:
        return terminal::ModuleStatus::failed;
    }
}

// Little-endian u32 into a patch buffer.
void put_u32(std::span<std::byte> into, std::uint32_t value) noexcept
{
    for (unsigned byte = 0U; byte < 4U; ++byte)
    {
        into[byte] = static_cast<std::byte>((value >> (byte * 8U)) & 0xFFU);
    }
}

} // namespace

RecordingModule::RecordingModule(RecordingIo& io) noexcept : mIo{io} {}

RecordingModule::~RecordingModule() noexcept
{
    {
        const std::lock_guard<std::mutex> lock{mQueueMutex};
        mWorkerExit = true;
    }

    mQueueSignal.notify_all();

    if (mWorker.joinable())
    {
        mWorker.join();
    }

    if (mFinalizeWorker.joinable())
    {
        mFinalizeWorker.join();
    }
}

terminal::RoleViews RecordingModule::roles() noexcept
{
    terminal::RoleViews views{};
    views.recording = this;
    return views;
}

terminal::ModuleDiagnostic RecordingModule::diagnostic() const noexcept
{
    const std::lock_guard<std::mutex> lock{mDiagnosticMutex};
    return mDiagnostic;
}

void RecordingModule::note_diagnostic(const Status& status) noexcept
{
    terminal::ModuleDiagnostic fresh{};
    static_cast<void>(std::snprintf(fresh.text.data(), fresh.text.size(), "%s", status.message == nullptr ? "" : status.message));
    const std::lock_guard<std::mutex> lock{mDiagnosticMutex};
    mDiagnostic = fresh;
}

terminal::ModuleStatus RecordingModule::configure(std::string_view absolute_utf8_path, terminal::AudioSourceStamp source, const terminal::AudioFormat& format) noexcept
{
    // Inert, created phase only: everything is validated before anything is
    // created, and an unsupported representation is refused HERE.
    if (mStarted || mStopRequested || mDrained)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (!nonzero_stamp(source))
    {
        return terminal::ModuleStatus::invalid;
    }

    if (absolute_utf8_path.empty() || absolute_utf8_path.size() > terminal::file_audio_path_max_bytes || absolute_utf8_path.find('\0') != std::string_view::npos)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (!std::filesystem::path{std::u8string_view{reinterpret_cast<const char8_t*>(absolute_utf8_path.data()), absolute_utf8_path.size()}}.is_absolute())
    {
        return terminal::ModuleStatus::invalid;
    }

    if (!wav::writable(format))
    {
        note_diagnostic({StatusCode::unavailable, "this recorder cannot preserve the requested representation exactly"});
        return terminal::ModuleStatus::unsupported;
    }

    mPath.fill('\0');
    std::memcpy(mPath.data(), absolute_utf8_path.data(), absolute_utf8_path.size());
    mStamp = source;
    mFormat = format;
    mHeader = wav::build_header(format);
    mConfigured = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus RecordingModule::start() noexcept
{
    if (mStarted || mStopRequested || mDrained)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (!mConfigured)
    {
        return terminal::ModuleStatus::unavailable;
    }

    mBytes.reset(new (std::nothrow) std::byte[queue_bytes]{});

    if (mBytes == nullptr)
    {
        return terminal::ModuleStatus::failed;
    }

    // Start acquires a NEW file: an existing file is never replaced.
    if (const Status created = mIo.create_exclusive(mPath.data()); !created.is_ok())
    {
        note_diagnostic(created);
        return map_status_public(created);
    }

    const auto header = mIo.write_sequential(std::span{mHeader.bytes}.first(mHeader.size));

    if (!header || header.value() != mHeader.size)
    {
        // The created file stays for checked drain retirement; nothing is
        // silently deleted.
        note_diagnostic(header ? Status{StatusCode::io_error, "the recording header was written short"} : header.error());
        mFault.store(terminal::ModuleStatus::failed);
        mStarted = true; // lifecycle proceeds to checked Stop/drain
        return terminal::ModuleStatus::failed;
    }

    mWorkerExit = false;
    mWorkerQuiesced.store(false);
    mWorker = std::thread{[this] { writer_worker(); }};
    mWorkerSpawned = true;
    mStarted = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus RecordingModule::submit(const terminal::AudioBlockInfo& block, std::span<const std::byte> bytes) noexcept
{
    if (!mStarted || mStopRequested)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (mFault.load() != terminal::ModuleStatus::ok)
    {
        return terminal::ModuleStatus::failed;
    }

    // The block must be this subscription's, in this exact format: a stale
    // source never addresses its replacement.
    if (!(block.source == mStamp) || !(block.format == mFormat))
    {
        return terminal::ModuleStatus::invalid;
    }

    const std::size_t frame_bytes = wav::bytes_per_frame(mFormat);

    if (block.frames == 0U || bytes.size() != static_cast<std::size_t>(block.frames) * frame_bytes || bytes.size() > terminal::audio_block_max_bytes)
    {
        return terminal::ModuleStatus::invalid;
    }

    // Whole contiguous blocks only.
    if (mNextFrame.has_value() && block.first_frame != *mNextFrame)
    {
        return terminal::ModuleStatus::invalid;
    }

    // RIFF sizes are 32-bit: beyond the limit the recording faults rather
    // than wrapping or truncating silently.
    if ((mAcceptedFrames + block.frames) * frame_bytes > wav::data_byte_limit(mHeader.size))
    {
        note_diagnostic({StatusCode::io_error, "the WAV size limit was reached; the recording is finalized at the committed prefix"});
        mFault.store(terminal::ModuleStatus::failed);
        return terminal::ModuleStatus::failed;
    }

    {
        const std::lock_guard<std::mutex> lock{mQueueMutex};

        // Busy accepts ZERO bytes: the whole block fits or none of it does.
        if (mEntryCount == queue_entries || queue_bytes - mByteCount < bytes.size())
        {
            return terminal::ModuleStatus::busy;
        }

        for (std::size_t offset = 0U; offset < bytes.size(); ++offset)
        {
            mBytes[(mByteHead + mByteCount + offset) % queue_bytes] = bytes[offset];
        }

        mByteCount += bytes.size();
        mEntries[(mEntryHead + mEntryCount) % queue_entries] = QueueEntry{block.frames, static_cast<std::uint32_t>(bytes.size())};
        ++mEntryCount;
    }

    mQueueSignal.notify_one();
    mNextFrame = block.first_frame + block.frames;
    mAcceptedFrames += block.frames;
    return terminal::ModuleStatus::ok;
}

terminal::RecordingProgress RecordingModule::progress() const noexcept
{
    terminal::RecordingProgress progress{};
    progress.committed_frames = mCommittedFrames.load();
    progress.fault = mFault.load();
    return progress;
}

terminal::ModuleStatus RecordingModule::request_stop() noexcept
{
    // Closes admission and hands the rest to the worker: it drains the
    // accepted prefix, finalizes the file and signals quiescence, so drain
    // never has to wait on the disk.
    mStopRequested = true;

    {
        const std::lock_guard<std::mutex> lock{mQueueMutex};
        mWorkerExit = true;
    }

    mQueueSignal.notify_all();
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus RecordingModule::drain() noexcept
{
    if (!mStopRequested)
    {
        return terminal::ModuleStatus::invalid;
    }

    if (mDrained)
    {
        return terminal::ModuleStatus::ok;
    }

    // Drain NEVER waits on the disk: while the worker is still writing or
    // finalizing, the answer is a prompt busy and the host's bounded retries
    // stay bounded. The join happens only after the worker signaled
    // quiescence, when it returns immediately.
    if (mWorkerSpawned && !mWorkerQuiesced.load())
    {
        return terminal::ModuleStatus::busy;
    }

    if (!mWorkerRetired)
    {
        if (mWorker.joinable())
        {
            mWorker.join();
        }

        mWorkerRetired = true;
    }

    // Normally the worker already finalized. The checked RETRY (a worker
    // fault before Stop, a failed worker finalize, or a Start that only got
    // the file created) is scheduled on its own worker: this call returns
    // busy promptly and a later call surfaces the attempt's result - the
    // owned file is retained throughout, and a failing disk stalls only the
    // attempt thread, never the host.
    //
    // The attempt state is inspected FIRST, unconditionally: a running
    // attempt owns mFinalized and the file, so nothing else is read beside
    // it; a done attempt has its outcome consumed before anything can
    // retire, so even an attempt whose failed fclose consumed the handle
    // never hides its checked failure. Only the idle state, with no attempt
    // in flight, reads the finalized/open facts to schedule or retire.
    switch (mFinalizeState.load())
    {
    case FinalizeState::running:
        return terminal::ModuleStatus::busy;

    case FinalizeState::done:
    {
        if (mFinalizeWorker.joinable())
        {
            mFinalizeWorker.join(); // the attempt already signaled done
        }

        mFinalizeState.store(FinalizeState::idle);

        if (mFinalizeOutcome != terminal::ModuleStatus::ok)
        {
            return mFinalizeOutcome; // surfaced; the next call schedules or retires
        }

        break; // finalized: fall through to retirement
    }

    case FinalizeState::idle:
    {
        if (!mFinalized && mIo.is_open())
        {
            if (mFinalizeWorker.joinable())
            {
                mFinalizeWorker.join();
            }

            mFinalizeState.store(FinalizeState::running);
            mFinalizeWorker = std::thread{[this]
                                          {
                                              mFinalizeOutcome = finalize_file();
                                              mFinalizeState.store(FinalizeState::done);
                                          }};
            return terminal::ModuleStatus::busy;
        }

        break; // nothing left to finalize: retire
    }
    }

    mDrained = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus RecordingModule::finalize_file() noexcept
{
    // The header is patched with what was actually committed - the accepted
    // prefix that reached the file - never with what was merely submitted.
    const std::uint64_t committed = mCommittedFrames.load();
    const std::uint64_t data_bytes = committed * wav::bytes_per_frame(mFormat);
    std::array<std::byte, 4U> value{};

    // RIFF chunks are even-aligned: an odd data length gets one zero pad
    // byte after the data, outside the data chunk size but inside the RIFF
    // size. A fault may have left stray partial-frame bytes at the tail; the
    // declared sizes stay truthful to the committed whole frames either way.
    if (!mPadWritten && wav::data_pad_bytes(data_bytes) != 0U)
    {
        constexpr std::array<std::byte, 1U> pad{};
        const auto padded = mIo.write_sequential(pad);

        if (!padded || padded.value() != pad.size())
        {
            note_diagnostic(padded ? Status{StatusCode::io_error, "the RIFF pad byte was not written"} : padded.error());
            mFault.store(terminal::ModuleStatus::failed);
            return terminal::ModuleStatus::failed;
        }

        mPadWritten = true;
    }

    put_u32(value, wav::riff_size(mHeader.size, data_bytes));

    if (const Status riff = mIo.patch(mHeader.riff_size_offset, value); !riff.is_ok())
    {
        note_diagnostic(riff);
        mFault.store(terminal::ModuleStatus::failed);
        return terminal::ModuleStatus::failed;
    }

    if (mHeader.fact_frames_offset != 0U)
    {
        put_u32(value, static_cast<std::uint32_t>(committed));

        if (const Status fact = mIo.patch(mHeader.fact_frames_offset, value); !fact.is_ok())
        {
            note_diagnostic(fact);
            mFault.store(terminal::ModuleStatus::failed);
            return terminal::ModuleStatus::failed;
        }
    }

    put_u32(value, static_cast<std::uint32_t>(data_bytes));

    if (const Status data = mIo.patch(mHeader.data_size_offset, value); !data.is_ok())
    {
        note_diagnostic(data);
        mFault.store(terminal::ModuleStatus::failed);
        return terminal::ModuleStatus::failed;
    }

    if (const Status flushed = mIo.flush(); !flushed.is_ok())
    {
        // A failed flush means the committed count is NOT durable: the fault
        // is latched and drain is retryable with everything retained.
        note_diagnostic(flushed);
        mFault.store(terminal::ModuleStatus::failed);
        return terminal::ModuleStatus::failed;
    }

    if (const Status closed = mIo.close(); !closed.is_ok())
    {
        note_diagnostic(closed);
        mFault.store(terminal::ModuleStatus::failed);
        return terminal::ModuleStatus::failed;
    }

    mFinalized = true;
    return terminal::ModuleStatus::ok;
}

terminal::ModuleStatus RecordingModule::Release() noexcept
{
    if (!mDrained)
    {
        return terminal::ModuleStatus::busy;
    }

    delete this;
    return terminal::ModuleStatus::ok;
}

void RecordingModule::writer_worker() noexcept
{
    // The ONLY file writer: capture-side submit never touches I/O. Each
    // accepted block is written whole; committed_frames advances only after
    // its bytes reached the file, so progress never overstates the prefix.
    std::unique_lock<std::mutex> lock{mQueueMutex};

    while (true)
    {
        mQueueSignal.wait(lock, [this] { return mEntryCount != 0U || mWorkerExit; });

        if (mEntryCount == 0U && mWorkerExit)
        {
            // Every accepted block drained. Finalizing is the WORKER's job,
            // so a stalled disk stalls this thread, never the host's drain;
            // quiescence is the very last signal.
            lock.unlock();

            if (mStopRequested && mIo.is_open() && mFault.load() != terminal::ModuleStatus::failed)
            {
                static_cast<void>(finalize_file());
            }

            mWorkerQuiesced.store(true);
            return;
        }

        const QueueEntry entry = mEntries[mEntryHead];
        const std::size_t first_span = std::min<std::size_t>(entry.bytes, queue_bytes - mByteHead);
        const std::size_t byte_head = mByteHead;
        lock.unlock();

        // Write outside the lock: submit stays wait-free with respect to the
        // disk. The ring region is owned by this entry until the counts move.
        // A short write (a full disk mid-block, or the second span of a
        // wrapped entry) still committed its WHOLE FRAMES: they are counted,
        // so progress and the finalized header never lose written frames.
        std::size_t bytes_written = 0U;
        Status failure = Status::success();
        const auto first = mIo.write_sequential({mBytes.get() + byte_head, first_span});

        if (first)
        {
            bytes_written = first.value();

            if (first.value() == first_span && first_span < entry.bytes)
            {
                const auto second = mIo.write_sequential({mBytes.get(), entry.bytes - first_span});

                if (second)
                {
                    bytes_written += second.value();
                }
                else
                {
                    failure = second.error();
                }
            }
        }
        else
        {
            failure = first.error();
        }

        const bool complete = bytes_written == entry.bytes;
        const std::size_t frame_bytes = wav::bytes_per_frame(mFormat);

        lock.lock();
        mEntryHead = (mEntryHead + 1U) % queue_entries;
        --mEntryCount;
        mByteHead = (mByteHead + entry.bytes) % queue_bytes;
        mByteCount -= entry.bytes;

        if (!complete)
        {
            // The truthful committed prefix keeps every whole frame that
            // reached the file; the fault is latched and admission refuses.
            mCommittedFrames.fetch_add(bytes_written / frame_bytes);
            note_diagnostic(failure.is_ok() ? Status{StatusCode::io_error, "recording write was cut short"} : failure);
            mFault.store(terminal::ModuleStatus::failed);
            mWorkerExit = true;
            mWorkerQuiesced.store(true); // the fault retires this worker; drain finalizes the prefix
            return;
        }

        mCommittedFrames.fetch_add(entry.frames);
    }
}

} // namespace modem_modules
