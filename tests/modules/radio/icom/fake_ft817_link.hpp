/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// A simulated FT-817 behind a SerialLink, for the provider's tests. Copied from
// radio-control-full's tests/simulated_ft817_radio.hpp (at ae83a88), where it
// serves the protocol's own tests. It keeps the radio's own
// state (frequency, mode, transmit, split and the EEPROM bytes the menus live
// in) and answers each five-byte CAT block from that state, as the bench
// showed the real radio does (2026-11-29, 4800 baud):
//   01 and 07 answer 00; 08 and 88 answer 00, or F0 when the radio is already
//   in that state; 02 and 82 the same; 03 answers four BCD bytes and the mode;
//   F7 answers FF while receiving; BB answers the byte at the address and the
//   one after it.
// A reply is queued only after its block is written, so the protocol's stale
// input drain cannot discard it.

#include "radio_control/serial_link.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace modem_test
{

using radio_control::Result;
using radio_control::Status;
using radio_control::StatusCode;

class SimulatedFt817Link final : public radio_control::SerialLink
{
public:
    SimulatedFt817Link() noexcept
    {
        // The bench radio's settings of 2026-11-29 (4800 baud, TOT and APO off, DIG MIC 50, no
        // shifts, high power, HF antenna FRONT), with Menu 26 DIG MODE on USER-U as the DATA
        // jack needs. The bench radio itself held RTTY, which shifted its frequency by 2.12 kHz.
        mEeprom[0x64] = 0x05U;
        mEeprom[0x65] = 0x80U;
        mEeprom[0x6A] = 0x32U;
        mEeprom[0x7A] = 0x32U;
    }

    [[nodiscard]] Status open(const char* device, std::uint32_t baud) noexcept override
    {
        ++opens;
        baud_seen = baud;
        device_seen = device;
        mReady = true;
        return Status::success();
    }

    [[nodiscard]] bool is_open() const noexcept override { return mReady; }

    [[nodiscard]] Result<std::size_t> read_available(std::span<std::byte> output) noexcept override
    {
        if (mAckCountdown != 0U && --mAckCountdown == 0U)
        {
            mPending.push_back(static_cast<std::byte>(mDelayedAck));
        }
        const auto count = std::min(mPending.size(), output.size());
        std::copy_n(mPending.begin(), count, output.begin());
        mPending.erase(mPending.begin(), mPending.begin() + static_cast<std::ptrdiff_t>(count));
        return count;
    }

    [[nodiscard]] Status write_all(std::span<const std::byte> bytes) noexcept override
    {
        for (std::size_t offset = 0U; offset + 5U <= bytes.size(); offset += 5U)
        {
            answer(bytes.subspan(offset, 5U));
        }
        return Status::success();
    }

    [[nodiscard]] Status close_checked() noexcept override
    {
        mReady = false;
        return Status::success();
    }

    // What the radio is doing.
    [[nodiscard]] bool transmitting() const noexcept { return mTransmit; }
    [[nodiscard]] std::uint64_t frequency_hz() const noexcept { return mHertz; }
    [[nodiscard]] std::uint8_t mode() const noexcept { return mMode; }
    [[nodiscard]] bool split() const noexcept { return mSplit; }
    // Every opcode written, in order.
    [[nodiscard]] const std::vector<std::uint8_t>& opcodes() const noexcept { return mOpcodes; }
    [[nodiscard]] bool wrote(std::uint8_t opcode) const noexcept { return std::ranges::find(mOpcodes, opcode) != mOpcodes.end(); }
    void forget_opcodes() noexcept { mOpcodes.clear(); }

    // The operator's hands on the front panel.
    void set_front_panel_frequency(std::uint64_t hertz) noexcept { mHertz = hertz; }
    void set_front_panel_mode(std::uint8_t mode) noexcept { mMode = mode; }
    void set_keyed() noexcept { mTransmit = true; }
    void set_eeprom(std::uint16_t address, std::uint8_t value) noexcept { mEeprom[address] = value; }

    // Faults.
    void answer_nothing() noexcept { mSilent = true; }
    void answer_again() noexcept { mSilent = false; }
    void lose_next_acknowledgment() noexcept { mLoseAcknowledgment = true; }
    void ignore_set_frequency() noexcept { mIgnoreSetFrequency = true; }
    void ignore_set_mode() noexcept { mIgnoreSetMode = true; }
    void ignore_ptt_on() noexcept { mIgnorePttOn = true; }
    void ignore_ptt_off() noexcept { mIgnorePttOff = true; }
    void obey_ptt_off() noexcept { mIgnorePttOff = false; }
    void ignore_split() noexcept { mIgnoreSplit = true; }
    // A byte already waiting on the line when the protocol starts.
    // How many 2 ms polls the radio takes to acknowledge a retune (95 = 190 ms, as measured).
    void set_retune_delay_polls(unsigned polls) noexcept { mRetuneDelayPolls = polls; }
    void inject_stale_byte(std::uint8_t value) noexcept { mPending.push_back(static_cast<std::byte>(value)); }

    std::size_t opens{};
    std::uint32_t baud_seen{};
    const char* device_seen{};

private:
    void queue(std::uint8_t value) { mPending.push_back(static_cast<std::byte>(value)); }

    // The ack comes `delay_polls` reads later: the real radio acknowledges a frequency change only after it has retuned (about 190 ms on the bench).
    void acknowledge(bool accepted, unsigned delay_polls = 0U)
    {
        if (mLoseAcknowledgment)
        {
            mLoseAcknowledgment = false;
            return;
        }
        const std::uint8_t value = accepted ? 0x00U : 0xF0U;
        if (delay_polls == 0U)
        {
            queue(value);
            return;
        }
        mDelayedAck = value;
        mAckCountdown = delay_polls;
    }

    // BCD, 10 Hz units, most significant pair first.
    void queue_frequency()
    {
        auto value = mHertz / 10U;
        std::array<std::uint8_t, 4U> bcd{};
        for (std::size_t index = bcd.size(); index > 0U; --index)
        {
            const auto pair = static_cast<unsigned>(value % 100U);
            value /= 100U;
            bcd[index - 1U] = static_cast<std::uint8_t>(((pair / 10U) << 4U) | (pair % 10U));
        }
        for (const auto byte : bcd)
        {
            queue(byte);
        }
    }

    [[nodiscard]] static std::uint64_t decode_frequency(std::span<const std::byte> bcd)
    {
        std::uint64_t value = 0U;
        for (const auto byte : bcd)
        {
            const auto pair = std::to_integer<unsigned>(byte);
            value = value * 100U + (pair >> 4U) * 10U + (pair & 0x0FU);
        }
        return value * 10U;
    }

    void answer(std::span<const std::byte> block)
    {
        const auto opcode = std::to_integer<std::uint8_t>(block[4]);
        mOpcodes.push_back(opcode);

        if (mSilent)
        {
            return;
        }

        switch (opcode)
        {
        case 0x01U:
            if (!mIgnoreSetFrequency)
            {
                mHertz = decode_frequency(block.first(4U));
            }
            acknowledge(true, mRetuneDelayPolls);
            break;
        case 0x03U:
            queue_frequency();
            queue(mMode);
            break;
        case 0x07U:
            if (!mIgnoreSetMode)
            {
                mMode = std::to_integer<std::uint8_t>(block[0]);
            }
            acknowledge(true);
            break;
        case 0x08U:
        {
            const bool already = mTransmit;
            if (!mIgnorePttOn)
            {
                mTransmit = true;
            }
            acknowledge(!already);
            break;
        }
        case 0x88U:
        {
            const bool already = !mTransmit;
            if (!mIgnorePttOff)
            {
                mTransmit = false;
            }
            acknowledge(!already);
            break;
        }
        case 0x02U:
        {
            const bool already = mSplit;
            if (!mIgnoreSplit)
            {
                mSplit = true;
            }
            acknowledge(!already);
            break;
        }
        case 0x82U:
        {
            const bool already = !mSplit;
            if (!mIgnoreSplit)
            {
                mSplit = false;
            }
            acknowledge(!already);
            break;
        }
        case 0xF7U:
            // Bit 7 is 1 while receiving, bit 5 is 1 while split is off; the rest read 1.
            queue(static_cast<std::uint8_t>(0x5FU | (mTransmit ? 0x00U : 0x80U) | (mSplit ? 0x00U : 0x20U)));
            break;
        case 0xBBU:
        {
            const auto address = static_cast<std::size_t>((std::to_integer<unsigned>(block[0]) << 8U) | std::to_integer<unsigned>(block[1]));
            queue(mEeprom[address % mEeprom.size()]);
            queue(mEeprom[(address + 1U) % mEeprom.size()]);
            break;
        }
        default:
            queue(0xF0U);
            break;
        }
    }

    bool mReady{};
    bool mTransmit{};
    bool mSplit{};
    bool mSilent{};
    bool mLoseAcknowledgment{};
    bool mIgnoreSetFrequency{};
    bool mIgnoreSetMode{};
    bool mIgnorePttOn{};
    bool mIgnorePttOff{};
    bool mIgnoreSplit{};
    unsigned mRetuneDelayPolls{95U};
    unsigned mAckCountdown{};
    std::uint8_t mDelayedAck{};
    std::uint64_t mHertz{7184530U};
    std::uint8_t mMode{0x00U}; // LSB, as the bench radio was
    std::array<std::uint8_t, 0x100U> mEeprom{};
    std::vector<std::byte> mPending{};
    std::vector<std::uint8_t> mOpcodes{};
};

} // namespace modem_test
