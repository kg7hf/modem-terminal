// Copyright (C) 2026 Paul R. Decker (KG7HF)
// SPDX-License-Identifier: GPL-3.0-or-later
#include "modules/station/ale_remote/serial_port_win.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <vector>

namespace modem_test
{
namespace
{

using modem_app::remote::WinSerialApi;
using modem_app::remote::WinSerialPort;

enum class Call
{
    clear_dtr,
    clear_rts,
    settle,
    purge,
    set_dtr,
    set_rts,
    close
};

struct FakeWin32
{
    // Win32 APIs have no user context. These cases execute serially in one test
    // process; the table is scoped to the fake and never installed globally.
    static inline FakeWin32* current{};
    std::vector<Call> calls;
    Call failure{Call::close};
    bool fail{};
    DCB configured{};
    DWORD settle_ms{};
    DWORD purge_flags{};
    std::string opened_path;
    DWORD access{};
    DWORD sharing{};

    FakeWin32() { current = this; }
    ~FakeWin32() { current = nullptr; }

    static HANDLE WINAPI create(LPCSTR path, DWORD access, DWORD sharing, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE)
    {
        current->opened_path = path;
        current->access = access;
        current->sharing = sharing;
        return current;
    }
    static BOOL WINAPI get_state(HANDLE, LPDCB state)
    {
        // A previous user may have enabled handshake flow control.
        state->fOutxCtsFlow = TRUE;
        state->fDtrControl = DTR_CONTROL_HANDSHAKE;
        state->fRtsControl = RTS_CONTROL_HANDSHAKE;
        return TRUE;
    }
    static BOOL WINAPI set_state(HANDLE, LPDCB state)
    {
        current->configured = *state;
        return TRUE;
    }
    static BOOL WINAPI timeouts(HANDLE, LPCOMMTIMEOUTS) { return TRUE; }
    static BOOL WINAPI setup(HANDLE, DWORD, DWORD) { return TRUE; }
    static BOOL record(Call call)
    {
        current->calls.push_back(call);
        return !(current->fail && current->failure == call);
    }
    static BOOL WINAPI escape(HANDLE, DWORD operation)
    {
        switch (operation)
        {
        case CLRDTR:
            return record(Call::clear_dtr);
        case CLRRTS:
            return record(Call::clear_rts);
        case SETDTR:
            return record(Call::set_dtr);
        case SETRTS:
            return record(Call::set_rts);
        default:
            return FALSE;
        }
    }
    static void WINAPI sleep(DWORD milliseconds)
    {
        current->settle_ms = milliseconds;
        static_cast<void>(record(Call::settle));
    }
    static BOOL WINAPI purge(HANDLE, DWORD flags)
    {
        current->purge_flags = flags;
        return record(Call::purge);
    }
    static DWORD WINAPI last_error() { return 123U; }
    static BOOL WINAPI close(HANDLE) { return record(Call::close); }

    WinSerialApi api() const
    {
        WinSerialApi result;
        result.CreateFileA = create;
        result.GetCommState = get_state;
        result.SetCommState = set_state;
        result.SetCommTimeouts = timeouts;
        result.SetupComm = setup;
        result.EscapeCommFunction = escape;
        result.Sleep = sleep;
        result.PurgeComm = purge;
        result.GetLastError = last_error;
        result.CloseHandle = close;
        return result;
    }
};

const std::vector<Call> reset_calls{Call::clear_dtr, Call::clear_rts, Call::settle, Call::purge, Call::set_dtr, Call::set_rts};

TEST_CASE("Windows modem reset mirrors RTS around the existing settle and purge", "[remote-serial][standalone-terminal]")
{
    FakeWin32 fake;
    WinSerialPort port(fake.api());
    REQUIRE(port.open("COM_TEST"));
    CHECK(fake.opened_path == R"(\\.\COM_TEST)");
    CHECK(fake.access == (GENERIC_READ | GENERIC_WRITE));
    CHECK(fake.sharing == 0U);
    CHECK(fake.configured.BaudRate == CBR_115200);
    CHECK(fake.configured.ByteSize == 8U);
    CHECK(fake.configured.Parity == NOPARITY);
    CHECK(fake.configured.StopBits == ONESTOPBIT);
    CHECK(fake.configured.fDtrControl == DTR_CONTROL_DISABLE);
    CHECK(fake.configured.fRtsControl == RTS_CONTROL_DISABLE);
    CHECK(fake.configured.fOutxCtsFlow == FALSE);
    CHECK(fake.configured.fOutxDsrFlow == FALSE);
    CHECK(fake.calls.empty());
    REQUIRE(port.reset());
    CHECK(fake.calls == reset_calls);
    CHECK(fake.settle_ms == 100U);
    CHECK(fake.purge_flags == (PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT));
    fake.calls.clear();
    port.close();
    CHECK(fake.calls == std::vector<Call>{Call::close});
    port.close();
    CHECK(fake.calls.size() == 1U);
}

TEST_CASE("Windows modem reset reports each control or purge failure without advancing", "[remote-serial][standalone-terminal]")
{
    constexpr std::array failures{Call::clear_dtr, Call::clear_rts, Call::purge, Call::set_dtr, Call::set_rts};
    constexpr std::array messages{"DTR could not be lowered", "RTS could not be lowered", "The port could not be purged", "DTR could not be raised", "RTS could not be raised"};
    for (std::size_t index = 0; index < failures.size(); ++index)
    {
        CAPTURE(index);
        FakeWin32 fake;
        WinSerialPort port(fake.api());
        REQUIRE(port.open("COM_TEST"));
        fake.failure = failures[index];
        fake.fail = true;
        REQUIRE_FALSE(port.reset());
        CHECK(port.error() == std::string(messages[index]) + " (Windows error 123).");
        std::vector<Call> expected;
        for (const auto call : reset_calls)
        {
            expected.push_back(call);
            if (call == fake.failure)
                break;
        }
        CHECK(fake.calls == expected);
        fake.calls.clear();
        port.close();
        CHECK(fake.calls == std::vector<Call>{Call::close});
    }
}

TEST_CASE("Windows modem reset refuses a closed port without any platform calls", "[remote-serial][standalone-terminal]")
{
    FakeWin32 fake;
    WinSerialPort port(fake.api());
    REQUIRE_FALSE(port.reset());
    CHECK(port.error() == "The port is not open (Windows error 0).");
    CHECK(fake.calls.empty());
}

} // namespace
} // namespace modem_test
