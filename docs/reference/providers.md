<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Module, replay, audio and radio APIs

## How the pieces fit

The host loads a provider, creates its root object, configures the appropriate
role, starts it and services its results. One serialized owner controls the
provider. Qt views send commands to that owner and render copied snapshots;
they do not call devices or provider objects directly. The station owns protocol
policy, while the Audio and Radio providers own their device operations.

Public interfaces live in [module.hpp](../../include/terminal/module.hpp),
[audio.hpp](../../include/terminal/audio.hpp) and
[station_host.hpp](../../include/terminal/station_host.hpp). The
[ModuleRegistry](../../framework/module_registry.hpp) checks role, session,
resource ownership and lifecycle before entering a provider. Use it instead of
building a second loader or calling a borrowed role after its root retires.

## Coordinated ABI and ownership

Every provider exports one C-linkage factory named by
`MODEM_TERMINAL_MODULE_FACTORY`; its signature is `ModuleFactory`, returning a
`Module*` from a `const ModuleCreateContext&`. The current generated contract in
[TerminalModuleContract.cmake](../../cmake/TerminalModuleContract.cmake) selects
that symbol. Do not hardcode a historical factory version. Hosts and providers
must share compiler, standard library, architecture, build configuration and
C++ runtime. No exception or Qt type crosses the interface. A Debug provider is
not a Release provider, even when its DLL filename is the same.

The context carries the session identity and borrowed host services. A provider
copies the handles it needs; it does not retain a reference to the temporary
context. Role pointers returned in `RoleViews` borrow the root's lifetime.
The allocating module destroys its own object through `Release()`; the caller
must not use `delete` on it. The dynamic library remains loaded while any root
or borrowed role can still execute code.

## Module lifecycle reference

These calls are `noexcept`. Check every `ModuleStatus`; failure is not permission
to advance to the next lifecycle stage. The registry enforces the phase and
resource checks around the same operations.

| Function | Purpose and result | How to use it |
|---|---|---|
| `roles()` | Returns borrowed typed role views; absent roles are null. | Obtain after creation; retain only while the root lives. A missing role is unsupported, not a reason to cast the root. |
| `diagnostic()` | Returns copied diagnostic text and optional discarded-observation count. | Read after a failed operation to explain the result; it is not a device command. |
| `start()` | Starts the configured provider; returns checked status. | Configure first. Discovery/configuration must not be confused with permission to open devices. Keep ownership if start fails and cleanup is still needed. |
| `request_stop()` | Closes normal admission and requests shutdown. | Do not release or unload merely because the request was accepted. |
| `drain()` | Performs/checks outstanding cleanup. | Service through the host's bounded shutdown path. On failure retain the same root, dependencies and library; a failed unkey or close cannot be discarded. |
| `Release()` | Module-owned final destruction after successful retirement. | Call only after the required drain. A failed checked release retains ownership. Never use borrowed roles afterward. |

The following is a lifecycle illustration, not a replacement for the registry's
session checks and shutdown scheduling:

```cpp
// root is owned by the host; its library and borrowed services remain alive.
if (root->request_stop() != ModuleStatus::ok)
    return; // Report the error and retain ownership.
if (root->drain() != ModuleStatus::ok)
    return; // Retry only through the existing bounded owner policy.
if (root->Release() != ModuleStatus::ok)
    return;
root = nullptr; // All borrowed role views are now invalid.
```

See the [session API](../architecture/station.md) for the complete dependency
retention policy when shutdown cannot be confirmed.

## File input and ALE replay

`FileAudio::configure_file(absolute_utf8_path, source)` copies a bounded path and
source identity before start. `total_frames()` returns an optional frame count;
unknown length is not EOF. `AudioInput::capture(output)` borrows a writable byte
span for that call and returns an `AudioCaptureResult`; inspect its status and
block metadata before using the bytes. A frame includes all configured channels.
Use the format's sample rate, encoding, container/valid bits and channel order;
bytes are not implicitly mono samples and are not implicitly converted.

`AleReceive::apply_profile(profile)` configures decoding. `submit(block, pcm,
input_level)` passes the metadata and matching PCM to the receiver. The level
records gain already applied to those bytes; it is not an instruction to apply
that gain again. `gap(discontinuity)` reports a real discontinuity;
`finish(end_frame)` marks actual source completion. `poll()` returns a checked
optional observation: an empty optional is no new observation, not a failure or
EOF. `progress()` exposes current progress. Preserve source/session identity and
frame positions throughout the path so a late observation cannot describe the
replacement source or a different tuned channel.

For a runnable example, use [the headless replay host](../../apps/replay/README.md)
and the independent ION2G fixture described in the [build guide](../build-and-test.md).
The retained fixture has 912,000 frames at 48 kHz. The installed-package test
checks the expected call, sample position and zero dropped samples, then requires
failures for a wrong expected call, missing input and missing provider. It does
not open a radio or sound device.

## Native audio: configure, capture and playback

`NativeAudio::enumerate(direction, output)` and `formats(direction, device,
output)` fill caller-provided bounded spans and return a count plus truncation
state. Device identity is the stable `AudioDeviceId`, not its display label.
`supports(direction, selection)` checks the full endpoint/format; `configure`
accepts a `NativeAudioConfiguration` before start. An unavailable saved identity
must not silently select a similarly named or default device.

`native_snapshot()` returns copied state. `hardware_level(direction)` and
`set_hardware_level(direction, unit, value)` address hardware controls only when
supported; a software gain is not a hardware-control confirmation.

| Playback operation | Ownership and result |
|---|---|
| `begin_playback(token)` | Selects the configured modem or monitor stream. A stale or conflicting token is refused. |
| `submit_playback(token, first_frame, samples)` | Copies before return. Busy consumes zero bytes. Supply contiguous whole interleaved frames in the configured format. Retrying must not skip or duplicate frames. |
| `finish_playback(token, end_frame)` | Ends submission, not playback. It does not release PTT or prove RF delivery. |
| `playback_progress(token)` | Returns checked progress for that token. Retain ownership until completion or checked abort and station-owned PTT cleanup. |
| `abort_playback(token)` | Requests checked termination for the matching playback. Preserve uncertainty or cleanup failure rather than reporting successful transmission. |

For example, keep the same block offset after a busy submission. On a later
owner turn, first service capture and control work, then retry that exact block.
After `finish_playback`, continue servicing progress; do not spin or unkey merely
because the final block was queued. The current Linux package has no live native
audio backend; its replay and portable tests do not establish that capability.

## Radio: asynchronous operations and checked retirement

`Radio::configure(endpoint)` validates and copies a `RadioEndpoint` on an inert
root. Start opens the endpoint through the provider's lifecycle. `submit(request)`
returns a `RadioTicket` or a checked refusal; pending or uncollected work makes
submission busy. `poll_operation()` copies and retires at most one completed
result. An empty optional means keep servicing normally, not spin or submit again.
`snapshot()` exposes copied state, optional confirmed tune and in-flight ticket.
`cancel_key(ticket)` cancels only a matching pending key, including keyed settling;
its terminal result still reports checked release or a fault.

Example flow: submit a tune request once, keep its returned ticket, and poll from
the normal worker turn. Accept a completion only for that operation/ticket. Use
its `confirmed` tune only when the completion reports success. A request queued
for a frequency is not proof that the radio reached it. The provider's single
serial worker owns command order and recovery; callers cannot bypass it with
separate raw CI-V writes.

For shutdown, stop admission, confirm unkey/restoration, then confirm endpoint
close before release. Failed cleanup retains the provider, library, claim and
handle. Radio profiles contain model/address/settling choices; a delay alone
never confirms state. Embedded radio configuration uses a different interface:
the [board's catalog and binding records](station-commands.md), not this PC Radio
role or a model inferred from a USB serial adapter.
