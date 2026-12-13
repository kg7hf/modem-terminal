/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "radio_control/serial_link.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <vector>

namespace modem_modules
{

using radio_control::Result;
using radio_control::Status;
using radio_control::StatusCode;

// The deterministic fake CI-V endpoint behind the test-only radio provider
// library, agreed with the central registry owner so loaded-DLL tests run
// without physical devices. Two endpoints exist, selected by name at open():
//
// "fake-civ" (19200): open succeeds and the script walks the agreed sequence -
// Start's unconditional TX-OFF with RX readback, a confirmed 14109000 Hz tune
// (frequency, USB, final exact readback), then a 7102000 Hz tune whose final
// readback returns 7102100 (confirmation lost), then drain's forced RX
// recovery. The first checked close is rejected with the handle retained; the
// retry succeeds, and any serial write after the first close attempt is an
// error (retirement retries close alone).
//
// "fake-civ-partial" (19200): open allocates the raw handle, then fails before
// any usable protocol operation; the link never reports ready, every write is
// refused, the first checked close is rejected and the retry succeeds.
//
// "fake-civ-radio" (9600 or 19200): a simulated IC-9100 rather than a script.
// It keeps the radio's own state - frequency, mode, transmit, data mode and
// data input - and answers every command the protocol sends from that state:
// any tune with its exact read-back, key and unkey with the TX read-back, and
// the data settings a key saves and an unkey restores. Its close succeeds the
// first time. Operator and station tests use it for arbitrary scan channels;
// the two scripted endpoints keep the failure cases.
//
// Replies are armed only AFTER the matching command write: the real protocol
// drains stale input before each transaction and would discard pre-queued
// bytes. Every command is echoed back first, as the CI-V interface does.
class FakeCivScriptedLink final : public radio_control::SerialLink
{
public:
    FakeCivScriptedLink() noexcept = default;

    [[nodiscard]] Status open(const char* device, std::uint32_t baud) noexcept override
    {
        if (mReady || mRawRetained || device == nullptr || (baud != 9600U && baud != 19200U))
        {
            return {StatusCode::invalid_argument, "fake radio: invalid or repeated open"};
        }

        const std::string_view name{device};

        if (name == "fake-civ")
        {
            arm_confirmed_script();
            mReady = true;
            return Status::success();
        }

        if (name == "fake-civ-radio")
        {
            mDynamic = true;
            mReady = true;
            return Status::success();
        }

        if (name == "fake-civ-partial")
        {
            // The raw handle is allocated, then setup fails before any usable
            // protocol operation: not ready, but close_checked must retire it.
            mRawRetained = true;
            return {StatusCode::io_error, "fake radio: endpoint setup failed after allocating the raw handle"};
        }

        return {StatusCode::unavailable, "fake radio: unknown scripted endpoint"};
    }

    [[nodiscard]] bool is_open() const noexcept override { return mReady; }

    [[nodiscard]] Result<std::size_t> read_available(std::span<std::byte> output) noexcept override
    {
        if (mHoldingTunerReadback.load())
        {
            return std::size_t{0U};
        }
        const auto count = std::min(mPending.size(), output.size());
        std::copy_n(mPending.begin(), count, output.begin());
        mPending.erase(mPending.begin(), mPending.begin() + static_cast<std::ptrdiff_t>(count));
        return count;
    }

    [[nodiscard]] Status write_all(std::span<const std::byte> bytes) noexcept override
    {
        if (!mReady)
        {
            mViolated = true;
            return {StatusCode::io_error, "fake radio: write without a ready endpoint"};
        }

        if (mCloseAttempts != 0U)
        {
            // Retirement began: the retry issues close alone, never commands.
            mViolated = true;
            return {StatusCode::io_error, "fake radio: serial write after the first close attempt"};
        }

        if (mDynamic)
        {
            if (mHoldingTunerReadback.exchange(false))
            {
                // The timed-out transaction cannot supply a later reply.
                mPending.clear();
            }
            mPending.insert(mPending.end(), bytes.begin(), bytes.end());
            const auto reply = answer(bytes);
            mPending.insert(mPending.end(), reply.begin(), reply.end());
            ++mNext;
            return Status::success();
        }

        if (mNext >= mScript.size() || !std::ranges::equal(mScript[mNext].expect, bytes))
        {
            mViolated = true;
            return {StatusCode::io_error, "fake radio: CI-V command outside the agreed scenario"};
        }

        // Echo first, as the interface does; then the scripted radio reply.
        mPending.insert(mPending.end(), bytes.begin(), bytes.end());
        const auto& reply = mScript[mNext].reply;
        mPending.insert(mPending.end(), reply.begin(), reply.end());
        ++mNext;
        return Status::success();
    }

    [[nodiscard]] Status close_checked() noexcept override
    {
        if (!mReady && !mRawRetained)
        {
            return Status::success(); // an already closed link closes again
        }

        ++mCloseAttempts;

        if (mCloseAttempts == 1U && !mDynamic)
        {
            // The handle stays live with the same owner for the retried close.
            return {StatusCode::io_error, "fake radio: first checked close rejected"};
        }

        mReady = false;
        mRawRetained = false;
        return Status::success();
    }

    // Product-test visibility; the central loaded-DLL test owns its own
    // assertions over the module interface alone.
    [[nodiscard]] bool violated() const noexcept { return mViolated; }
    [[nodiscard]] bool scenario_complete() const noexcept { return mNext == mScript.size(); }
    [[nodiscard]] unsigned close_attempts() const noexcept { return mCloseAttempts; }
    [[nodiscard]] bool transmitting() const noexcept { return mTransmit.load(); }
    [[nodiscard]] std::uint64_t frequency_hz() const noexcept { return active_frequency().load(); }
    [[nodiscard]] std::uint64_t vfo_b_hz() const noexcept { return mVfoBHz.load(); }
    [[nodiscard]] bool split() const noexcept { return mSplit.load(); }
    [[nodiscard]] bool tuner_inline() const noexcept { return mTunerInline.load(); }
    [[nodiscard]] std::uint64_t last_tx_hz() const noexcept { return mLastTxHz.load(); }
    [[nodiscard]] unsigned tuner_writes() const noexcept { return mTunerWrites.load(); }
    void fail_next_split_readback() noexcept { mFailSplitReadback.store(true); }
    void fail_next_tuner_readback() noexcept { mFailTunerReadback.store(true); }
    void hold_next_tuner_readback() noexcept { mHoldNextTunerReadback.store(true); }
    [[nodiscard]] bool holding_tuner_readback() const noexcept { return mHoldingTunerReadback.load(); }
    void release_tuner_readback() noexcept { mHoldingTunerReadback.store(false); }
    void ignore_next_vfo_b_select() noexcept { mIgnoreVfoBSelect.store(true); }
    void recall_tuner_on_tune() noexcept { mRecallTuner.store(true); }
    // The operator turns the dial: the simulated radio moves without a command.
    void set_front_panel_frequency(std::uint64_t hertz) noexcept { active_frequency().store(hertz); }
    void set_front_panel_split(bool split) noexcept { mSplit.store(split); }

private:
    [[nodiscard]] const std::atomic<std::uint64_t>& active_frequency() const noexcept
    {
        return mVfoBSelected.load() ? mVfoBHz : mVfoAHz;
    }

    [[nodiscard]] std::atomic<std::uint64_t>& active_frequency() noexcept
    {
        return mVfoBSelected.load() ? mVfoBHz : mVfoAHz;
    }

    struct Exchange
    {
        std::vector<std::byte> expect{};
        std::vector<std::byte> reply{};
    };

    [[nodiscard]] static std::vector<std::byte> frame(std::byte to, std::byte from, std::initializer_list<unsigned> body)
    {
        std::vector<std::byte> result{std::byte{0xFE}, std::byte{0xFE}, to, from};
        for (const auto value : body)
        {
            result.push_back(static_cast<std::byte>(value));
        }
        result.push_back(std::byte{0xFD});
        return result;
    }

    // A command as the controller sends it: FE FE 7C E0 <body> FD.
    [[nodiscard]] static std::vector<std::byte> command(std::initializer_list<unsigned> body)
    {
        return frame(std::byte{0x7C}, std::byte{0xE0}, body);
    }

    // A radio reply: FE FE E0 7C <payload> FD.
    [[nodiscard]] static std::vector<std::byte> reply(std::initializer_list<unsigned> payload)
    {
        return frame(std::byte{0xE0}, std::byte{0x7C}, payload);
    }

    [[nodiscard]] static std::vector<std::byte> acknowledgment()
    {
        return reply({0xFBU});
    }

    // Five little-endian BCD bytes, 1 Hz to 1 GHz digits, as CI-V carries frequency.
    [[nodiscard]] static std::uint64_t decode_frequency(std::span<const std::byte> bcd)
    {
        std::uint64_t hertz = 0U;
        for (auto index = bcd.size(); index > 0U; --index)
        {
            const auto value = std::to_integer<unsigned>(bcd[index - 1U]);
            hertz = hertz * 100U + (value >> 4U) * 10U + (value & 0x0FU);
        }
        return hertz;
    }

    static void encode_frequency(std::uint64_t hertz, std::vector<std::byte>& out)
    {
        for (int index = 0; index < 5; ++index)
        {
            const auto pair = static_cast<unsigned>(hertz % 100U);
            out.push_back(static_cast<std::byte>(((pair / 10U) << 4U) | (pair % 10U)));
            hertz /= 100U;
        }
    }

    // The simulated radio's reply to one controller frame FE FE 7C E0 <body> FD.
    [[nodiscard]] std::vector<std::byte> answer(std::span<const std::byte> frame_bytes)
    {
        if (frame_bytes.size() < 5U || frame_bytes[2] != std::byte{0x7C} || frame_bytes.back() != std::byte{0xFD})
        {
            return reply({0xFAU});
        }
        const auto body = frame_bytes.subspan(4U, frame_bytes.size() - 5U);
        const auto is = [&](std::initializer_list<unsigned> prefix, std::size_t size)
        {
            if (body.size() != size || prefix.size() > size)
            {
                return false;
            }
            return std::ranges::equal(prefix, body.first(prefix.size()), [](unsigned left, std::byte right) { return left == std::to_integer<unsigned>(right); });
        };
        const auto at = [&](std::size_t index) { return std::to_integer<unsigned>(body[index]); };
        std::vector<std::byte> payload{};
        const auto respond = [&](std::initializer_list<unsigned> head)
        {
            std::vector<std::byte> result{std::byte{0xFE}, std::byte{0xFE}, std::byte{0xE0}, std::byte{0x7C}};
            for (const auto value : head)
            {
                result.push_back(static_cast<std::byte>(value));
            }
            result.insert(result.end(), payload.begin(), payload.end());
            result.push_back(std::byte{0xFD});
            return result;
        };

        if (is({0x1CU, 0x00U}, 2U))
        {
            payload.push_back(mTransmit.load() ? std::byte{0x01} : std::byte{0x00});
            return respond({0x1CU, 0x00U});
        }
        if (is({0x1CU, 0x00U}, 3U) && at(2) <= 1U)
        {
            const bool key = at(2) == 1U;
            if (key)
            {
                const auto hertz = mSplit.load() ? (mVfoBSelected.load() ? mVfoAHz.load() : mVfoBHz.load())
                                                : active_frequency().load();
                mLastTxHz.store(hertz);
            }
            mTransmit.store(key);
            return acknowledgment();
        }
        if (is({0x05U}, 6U))
        {
            // Retuning a keyed transmitter is refused, as the protocol expects.
            if (mTransmit.load())
            {
                return reply({0xFAU});
            }
            active_frequency().store(decode_frequency(body.subspan(1U)));
            if (mRecallTuner.load())
            {
                mTunerInline.store(true);
            }
            return acknowledgment();
        }
        if (is({0x03U}, 1U))
        {
            encode_frequency(active_frequency().load(), payload);
            return respond({0x03U});
        }
        if (is({0x06U}, 3U))
        {
            mMode = at(1);
            mFilter = at(2);
            return acknowledgment();
        }
        if (is({0x04U}, 1U))
        {
            return reply({0x04U, mMode, mFilter});
        }
        if (is({0x07U}, 2U) && at(1) <= 1U && !mTransmit.load())
        {
            const bool vfo_b = at(1) == 1U;
            if (!vfo_b || !mIgnoreVfoBSelect.exchange(false))
            {
                mVfoBSelected.store(vfo_b);
            }
            return acknowledgment();
        }
        if (is({0x0FU}, 1U))
        {
            const auto result = mFailSplitReadback.exchange(false) ? 2U : mSplit.load() ? 1U : 0U;
            return reply({0x0FU, result});
        }
        if (is({0x0FU}, 2U) && at(1) <= 1U && !mTransmit.load())
        {
            mSplit.store(at(1) == 1U);
            return acknowledgment();
        }
        if (is({0x1CU, 0x01U}, 2U))
        {
            mHoldingTunerReadback.store(mHoldNextTunerReadback.exchange(false));
            return reply({0x1CU, 0x01U, mFailTunerReadback.exchange(false) ? 2U : mTunerInline.load() ? 1U : 0U});
        }
        if (is({0x1CU, 0x01U}, 3U) && at(2) <= 1U && !mTransmit.load())
        {
            ++mTunerWrites;
            mTunerInline.store(at(2) == 1U);
            return acknowledgment();
        }
        if (is({0x1AU, 0x06U}, 2U))
        {
            return reply({0x1AU, 0x06U, mDataMode, mDataFilter});
        }
        if (is({0x1AU, 0x06U}, 4U))
        {
            mDataMode = at(2);
            mDataFilter = at(3);
            return acknowledgment();
        }
        if (is({0x1AU, 0x05U, 0x00U, 0x57U}, 4U))
        {
            return reply({0x1AU, 0x05U, 0x00U, 0x57U, mDataInput});
        }
        if (is({0x1AU, 0x05U, 0x00U, 0x57U}, 5U))
        {
            mDataInput = at(4);
            return acknowledgment();
        }
        return reply({0xFAU});
    }

    void arm_confirmed_script()
    {
        // Start: unconditional TX OFF, then the RX state readback.
        mScript.push_back({command({0x1CU, 0x00U, 0x00U}), acknowledgment()});
        mScript.push_back({command({0x1CU, 0x00U}), reply({0x1CU, 0x00U, 0x00U})});
        // Confirmed tune 14109000: frequency with exact readback, USB with
        // mode readback, final exact frequency readback.
        mScript.push_back({command({0x05U, 0x00U, 0x90U, 0x10U, 0x14U, 0x00U}), acknowledgment()});
        mScript.push_back({command({0x03U}), reply({0x03U, 0x00U, 0x90U, 0x10U, 0x14U, 0x00U})});
        mScript.push_back({command({0x06U, 0x01U, 0x01U}), acknowledgment()});
        mScript.push_back({command({0x04U}), reply({0x04U, 0x01U, 0x01U})});
        mScript.push_back({command({0x03U}), reply({0x03U, 0x00U, 0x90U, 0x10U, 0x14U, 0x00U})});
        // Tune 7102000: admitted, but the FINAL readback returns 7102100 -
        // the confirmation is lost and further tuning is barred.
        mScript.push_back({command({0x05U, 0x00U, 0x20U, 0x10U, 0x07U, 0x00U}), acknowledgment()});
        mScript.push_back({command({0x03U}), reply({0x03U, 0x00U, 0x20U, 0x10U, 0x07U, 0x00U})});
        mScript.push_back({command({0x06U, 0x01U, 0x01U}), acknowledgment()});
        mScript.push_back({command({0x04U}), reply({0x04U, 0x01U, 0x01U})});
        mScript.push_back({command({0x03U}), reply({0x03U, 0x00U, 0x21U, 0x10U, 0x07U, 0x00U})});
        // Drain: the uncertain state forces TX OFF plus RX readback once.
        mScript.push_back({command({0x1CU, 0x00U, 0x00U}), acknowledgment()});
        mScript.push_back({command({0x1CU, 0x00U}), reply({0x1CU, 0x00U, 0x00U})});
    }

    std::vector<Exchange> mScript{};
    std::vector<std::byte> mPending{};
    std::size_t mNext{};
    unsigned mCloseAttempts{};
    bool mReady{};
    bool mRawRetained{};
    bool mViolated{};
    // The simulated radio's state ("fake-civ-radio" only).
    bool mDynamic{};
    std::atomic<bool> mTransmit{};
    std::atomic<std::uint64_t> mVfoAHz{7'102'000U};
    std::atomic<std::uint64_t> mVfoBHz{5'357'000U};
    std::atomic<std::uint64_t> mLastTxHz{};
    std::atomic<bool> mVfoBSelected{};
    std::atomic<bool> mSplit{};
    std::atomic<bool> mTunerInline{};
    std::atomic<unsigned> mTunerWrites{};
    std::atomic<bool> mRecallTuner{};
    std::atomic<bool> mFailSplitReadback{};
    std::atomic<bool> mFailTunerReadback{};
    std::atomic<bool> mHoldNextTunerReadback{};
    std::atomic<bool> mHoldingTunerReadback{};
    std::atomic<bool> mIgnoreVfoBSelect{};
    unsigned mMode{0x01U};
    unsigned mFilter{0x01U};
    unsigned mDataMode{0x00U};
    unsigned mDataFilter{0x00U};
    unsigned mDataInput{0x01U};
};

} // namespace modem_modules
