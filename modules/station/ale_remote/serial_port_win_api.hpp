// Copyright (C) 2026 Paul R. Decker (KG7HF)
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace modem_app::remote
{

// Internal Win32 boundary, not a provider ABI. Production uses these exact APIs;
// tests replace the calls while exercising the real port's ordering and errors.
// No function may be null. The port copies the table and owns its returned handle.
struct WinSerialApi
{
    decltype(&::CreateFileA) CreateFileA{&::CreateFileA};
    decltype(&::GetCommState) GetCommState{&::GetCommState};
    decltype(&::SetCommState) SetCommState{&::SetCommState};
    decltype(&::SetCommTimeouts) SetCommTimeouts{&::SetCommTimeouts};
    decltype(&::SetupComm) SetupComm{&::SetupComm};
    decltype(&::EscapeCommFunction) EscapeCommFunction{&::EscapeCommFunction};
    decltype(&::Sleep) Sleep{&::Sleep};
    decltype(&::PurgeComm) PurgeComm{&::PurgeComm};
    decltype(&::GetLastError) GetLastError{&::GetLastError};
    decltype(&::ReadFile) ReadFile{&::ReadFile};
    decltype(&::WriteFile) WriteFile{&::WriteFile};
    decltype(&::CloseHandle) CloseHandle{&::CloseHandle};
};

} // namespace modem_app::remote
