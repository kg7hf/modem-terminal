<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# ALE1 station wire reference

The tables below describe the ALE1 framing and records, including the 1.2 settings extension. The negotiated version and advertised capabilities determine which operations a peer can use. See the [station architecture](../architecture/station.md). Software protocol checks do not establish hardware qualification.
The terminal negotiates ALE1 1.0 through 1.2. The base layout below uses 1.0 examples; section 13 describes the later extensions. Board, processor partition and hardware timer are not wire properties. Zero represents an unconfigured loss policy, not a selected operational default.

The format can describe capabilities beyond a particular endpoint. Treat the operation list, station features and cache/event capacities returned by Hello as authoritative. In particular, a zero mutation-cache capacity gives no cross-session reconciliation guarantee; this client does not issue GetRequestResult or automatically retry an unknown operation. The cache behavior described below applies only to an endpoint that advertises and implements it, not to every compatible modem.

## 1. Scope, representation and limits

One remote station owns audio, CI-V, ALE timing and station logic. The PC selects only the remote-modem provider and USB endpoint. No Audio/Radio plugin binding, PCM, CI-V pass-through, filesystem path, firmware update, scheduled sounding or bootloader operation exists in v1.
This wire endpoint's autonomous detach/loss rules apply to Remote mode. Local provider retirement must Stop ALE and complete checked drain before unloading its engine; no background desktop daemon or autonomous Local detach is introduced, and a Local station does not require a remote loss-policy selection to activate.
Portable records belong in shared/station/ale_contract.hpp; the provider imports them from include/terminal/ale_station.hpp. Codec/endpoint belong in shared/remote_modem/. Neither Qt nor these transport/provider headers enter modem-core-full. Both endpoints use the same shared station validation and orchestration.

The following grammar defines field order. Concatenation has no padding/alignment. Counts and lengths are encoded, never inferred from C++ layout.

~~~text
u8/u16/u32/u64: unsigned integers of 1/2/4/8 bytes, little endian
i64: two's-complement signed 8-byte integer, little endian
f64: finite IEEE-754 binary64, little endian; NaN/infinity forbidden
b: u8, exactly 0=false or 1=true
T(N): u16 byte length followed by 0..N well-formed UTF-8 bytes, no NUL
B(N): u16 byte length followed by 0..N arbitrary bytes
V(N,X): u8 count followed by 0..N consecutive X records
O(X): b present; X follows only when true
ID: T(63); nonempty ASCII [A-Za-z0-9_.-]+
Name: T(127); nonempty, no U+0000..001F/U+007F, not all ASCII spaces
Address: T(15); requests/settings require 1..15 ASCII [A-Z0-9]
AMD: T(90); requests require 1..90 bytes, each ASCII 0x20..0x5F
Reason: T(160); diagnostic text, no control characters
Token: u64; nonzero opaque identity/revision, zero only where stated
~~~

Lengths count bytes, not characters. No normalization, case conversion or truncation occurs. Empty display addresses are permitted only in observations/snapshots. Unknown enum values, noncanonical booleans, invalid UTF-8, invalid lengths, extra trailing bytes and absent-required fields are invalid payloads. Unknown bits MUST be zero. Structural invalidity is distinct from a well-formed unsupported operation.

| Protocol limit or advertised resource | Value |
|---|---:|
| Header / maximum payload / maximum frame | 40 / 16,384 / 16,424 bytes |
| Channels / groups / members per group | 32 / 16 / 32 |
| Profile name / IDs / channel or group name | 63 / 63 / 127 UTF-8 bytes |
| Own or peer address / transmitted AMD | 15 / 90 ASCII bytes |
| Complete event record / events per ReadEvents result | 4,096 bytes / 3 |
| Per-result field errors | 8 |
| Ordinary / cleanup / control requests outstanding | 8 / 2 / 4 |
| Reference mutation-cache budget, when offered | Up to 64 records / 600,000 ms; use Hello values, including zero |
| Best-effort final control cache | 8 records, 5,000 ms after completion |
| Event ring | Up to 128 complete records; use the Hello capacity |
| Heartbeat period / loss timeout / incomplete-frame timeout | 1,000 / 3,000 / 5,000 ms |
| PC UTC synchronization interval / mapping validity | 300,000 / 900,000 ms |
| GetTime anchor cache | 4 samples, 10,000 ms maximum age |

Encoding bounds are protocol maxima, not measured board memory use. A provider may advertise smaller station limits, cache capacity or event retention. It MUST NOT advertise operations it cannot execute. The table is not a promise that an endpoint allocates the reference resource budgets.

## 2. Header and framing

| Byte offset | Field |
|---|---|
| 0..3 | 41 4C 45 31 (ASCII ALE1) |
| 4 | Major=1 |
| 5 | Negotiated minor version: 0, 1 or 2; worked base vectors use 0 |
| 6 | Kind: request=1, result=2, event=3, transport_ready=4 |
| 7 | Flags=0 |
| 8..9 | Operation ID for request/result; event kind for event; 0000 for transport_ready |
| 10..11 | Reserved=0 |
| 12..15 | Payload byte count, 0..16,384 |
| 16..23 | Controller session ID |
| 24..31 | Nonzero request ID for request/result; event sequence for event; zero for transport_ready |
| 32..39 | Boot ID; zero only on an initial Hello request |

Pre-session Hello requests/results and TransportReady use controller session=0. A successful Hello result carries the assigned session and actual boot. A failed pre-session Hello result uses session=0 and actual boot. Event frames carry the active recipient session; the event's own identity remains (device_id,boot_id,sequence).
All multibyte header fields are little endian. Header and payload can be split at any byte or coalesced with other frames. There is no checksum/trailer or application retransmission of byte fragments: v1 uses the ordered reliable USB CDC stream, length validation and transaction IDs. It is not a specification for an unreliable UART/RF link.

The receiver accumulates one bounded header/payload. A frame is not admitted until complete and validated. Bad magic, unsupported header version, nonzero reserved bits, oversized length, unexpected direction/kind, or incomplete-frame expiry ends the controller session; do not scan corrupt bytes for another magic and continue executing. Return incompatible/invalid only if a trustworthy request identity/header exists and response capacity permits. Apply the active loss policy; never reset the device because of malformed input.
A well-formed unknown operation gets rejected/unsupported and leaves the session open. Invalid operation payload gets rejected/invalid. Frames from a wrong boot/session get rejected/stale when a reply is possible and have no effects.
USB CDC line-coding values do not control the station. UART-attached stations use 115200 8N1 with hardware flow control disabled. DTR, mirrored on RTS for UART transports without a DTR wire, is used only for the transport-reset handshake below: never as PTT, a processor reset, station start/stop, configuration selection or protocol selection. Station effects after an existing session is revoked come only from its configured controller-loss policy. Opening a COM port must not reboot the modem.

### Transport-reset handshake

A COM open alone is not notification to the modem. On initial open, recovery and resume, the PC provider exclusively owns the handle, cancels and waits for previous I/O callbacks, drives DTR and RTS low, waits for the control transfers to finish, purges host RX/TX buffers and its parser/partial-write suffix, then drives DTR and RTS high. The Windows implementation lowers DTR then RTS, waits 100 ms, purges both directions, then raises DTR followed by RTS; any failed control or purge operation fails the reset. CDC stations use DTR and ignore RTS. UART stations without DTR use RTS as the equivalent transport-reset signal (the SK-AM64 CP2105 routes PC RTS to the SoC CTS input). It does not send Hello into an unreset byte stream.

On DTR low (or its RTS equivalent on the UART binding), USB reset/deconfiguration/removal or framing failure, the modem revokes any current session exactly once and applies its existing loss policy. It stops byte admission, increments a nonzero boot-local `transport_epoch`, cancels/retires old transfers, and discards RX/TX staging, parser fragments and transport-wrapper-owned partial suffixes. Old-generation callbacks cannot append bytes to the new stream. For CDC, the low control transfer completes only after the reset boundary is established. The UART binding has no acknowledgement of that boundary; the PC instead waits the fixed 100 ms settle after lowering DTR and RTS, then purges and raises both lines. The TransportReady/Hello epoch check below still applies. USB reset/deconfiguration remains unready until configured and a fresh low/high sequence is observed. No reset of station, boot identity, settings, UTC mapping, event ring or outcome cache is implied; pending station actions follow the loss policy, and their outcomes remain retained even if serialized bytes were discarded.

After low/high completion and retirement of old transfers, the modem emits `TransportReady`: kind=4, opcode=0000, session=0, ID=0, actual boot, payload `transport_epoch:u64` (8 bytes). It emits only complete Ready frames while awaiting Hello, at most one pending and one every 250 ms. The PC validates Ready, sends Hello carrying that exact epoch, and accepts success only when HelloInfo echoes it and the result boot matches Ready. A stale epoch is rejected/stale without assigning authority. No Hello from the discarded partial stream is admitted. Transport epoch never wraps; exhaustion requires a new execution boot identity.

The PC ignores duplicate Ready frames with the same boot and epoch, including those received after Hello succeeds. A partially emitted Ready must finish as a complete frame before the Hello result; no frame interleaving is allowed. Stop scheduling Ready once Hello is admitted. A changed Ready after establishment requires recovery. Invalid pre-session bytes or no successful handshake within 3,000 ms restart the complete low/purge/high handshake, at most three attempts, then expose connection failure. Neither endpoint searches arbitrary payload bytes for a new magic. The reset removes both a partial PC request and a partial modem reply. A serial backend without this observable control-line reset is unsupported in v1.

## 3. Sessions, IDs, admission and liveness

Hello is provider-managed after TransportReady. The PC sends no other request until its successful result; it then starts heartbeats, synchronizes UTC as specified below, and reads Snapshot and active/saved Settings before enabling UI actions. A failed UTC update exposes the synchronization fault while retaining any still-valid mapping until its original expiry; absent a valid mapping, UTC is unavailable. Neither case manufactures RF readiness or blocks otherwise permitted reception. The modem allocates a nonzero session unique within the boot. Boot identity changes on every execution-host restart; persistent device identity does not. A second Hello while another controller is alive returns busy; there is no implicit takeover.
Hello requests are the sole exception to normal session/boot preconditions. Repeating the same initial Hello on the same still-open connection returns its original success if the request bytes/ID match; a different Hello cannot replace the established session. Disconnect creates a new session on reconnect, not revival of the old one.

Request IDs are provider-assigned, strictly increasing nonzero u64 per session; no wrap/reuse. New IDs may have gaps. The endpoint advances a high-water mark for every complete new request, including rejected/busy requests. IDs at/below it are never new work. If cached, identical bytes return the cached phase/body; changed bytes return invalid. If evicted/not cached, return unknown with status unknown_outcome; never execute. A client retry after busy uses a new ID.
Only one accepted copy exists for an ID. For an in-flight duplicate, return its current accepted result. An endpoint offering retained final mutation outcomes reserves its advertised cache space before effects. On an endpoint that offers the reference cache, protected cache entries cause new ordinary mutations to return busy. Expired entries are evicted oldest-first; pending commands are never evicted. StopAle and SetTransmitEnabled(false) have two separate active cleanup slots and two separate final cache slots: completed cleanup outcomes are retained for at most 600,000 ms, replacing the oldest when needed. Their retention is best effort, so exhausted ordinary cache capacity cannot prevent cleanup. If both active cleanup slots are occupied, return busy; current cleanup state remains visible in Snapshot.
Admission classes are exact: control = 0001..0006,0010,0011,0030; cleanup = 0028 and 0022(false); ordinary mutation = 0007,0012,0013,0020,0021,0022(true),0023..0027,0029. Control commands reserve one terminal result, mutations reserve accepted and terminal results. ValidateSettings is read-only control; Detach is session control, not a station mutation. SetUtc changes time metadata only.
Control cache retention is best effort under its fixed count/age; GetRequestResult queries the current/previous sessions' guaranteed mutation and cleanup cache in this boot. Unknown is honest after eviction/reboot. Cache entries store exact original request bytes for equality, original operation and the final outcome. No transmission is reconstructed from a query.
For GetRequestResult querying a completed read, the returned cached Outcome does not include its original large data body; perform a fresh read with a new ID. An identical-ID direct retry instead returns the original COMPLETE cached result including its body, or unknown if no longer retained. It must never send completed without a required body. Fresh reads cannot initiate a transmission.

Heartbeat is sent at least every 1,000 ms. Only a complete valid Heartbeat for the active session renews its 3,000 ms lease; ordinary traffic is not a heartbeat. Lease starts when Hello succeeds. Endpoint time is monotonic. Missing heartbeat, USB removal or accepted Detach revokes authority once and invokes the active policy. Pending commands not yet at their first effect are failed/controller_lost; accepted work already started follows the loss policy. The parser and TX queue cannot block station processing or cleanup.
On reconnect, a new Hello does not clear loss-policy holds, start ALE, alter configuration or authorize TX. The provider may query old request outcomes using their old session/ID. It never automatically repeats Sound, Call, CallWithMessage or SendLinkedMessage. Unknown outcome stays unknown in the UI.

USB suspend and PC sleep do not pause the lease. Monotonic time and authority deadlines advance while the PC-facing USB link is suspended. The modem expires the old lease before processing buffered traffic on resume; a late heartbeat cannot revive it. A platform unable to maintain deadlines must retire authority before entering that power state. Recovery uses a fresh transport handshake/session. The loss policy determines whether the station continued, became receive-only or stopped. Suspend of the PC-facing link is not itself a fault of a separate radio/audio interface.

The Windows CDC installation should use a device-specific Usbser policy that prevents selective suspend while the COM handle is open (`IdleUsbSelectiveSuspendPolicy=0`), and the provider keeps that handle open while connected. Use the supported installation/descriptor mechanism; do not disable USB power management globally or silently edit machine policy from the application. System sleep, removal and driver failure still require lease recovery. [Microsoft Usbser policy](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-driver-installation-based-on-compatible-ids)

## 4. Common enums, scopes and results

All enums below are u8 unless explicitly u16. Numbers not listed are reserved.

| Enum | Values |
|---|---|
| Phase | 1 accepted, 2 rejected, 3 completed, 4 failed, 5 cancelled, 6 unknown |
| Status (u16) | 0 ok, 1 invalid, 2 unsupported, 3 busy, 4 stale, 5 unavailable, 6 incompatible, 7 persistence_failure, 8 transport_failure, 9 station_failure, 10 unknown_outcome, 11 denied, 12 limit, 13 cancelled, 14 cursor_reset_required, 15 controller_lost |
| LossPolicy | 0 unconfigured, 1 continue_operation, 2 receive_scan_only, 3 stop_ale |
| ReceivePhase | 0 stopped, 1 starting, 2 receiving, 3 stopping, 4 faulted |
| ScanPhase | 0 stopped, 1 tuning, 2 settling, 3 scanning, 4 signal_hold, 5 manual_hold, 6 faulted |
| LinkPhase | 0 idle, 1 calling, 2 waiting_response, 3 responding, 4 waiting_ack, 5 linked, 6 retiring, 7 faulted |
| MessagePhase | 0 idle, 1 pending, 2 cancelling, 3 transmitted, 4 failed, 5 cancelled |
| CleanupPhase | 0 none, 1 pending, 2 failed |
| HoldCause | 0 none, 1 policy_unconfigured, 2 controller_receive_only, 3 controller_stop, 4 explicit_stop, 5 runtime_fault |
| PersistencePhase | 0 clean, 1 saving, 2 saved_not_active, 3 failed |
| Inhibit (u16) | 0 none, 1 permission_off, 2 channel_denied, 3 group_denied, 4 radio_not_ready, 5 output_not_ready, 6 cleanup_pending, 7 controller_loss, 8 policy_unconfigured, 9 save_failed_disable, 10 runtime_fault, 11 no_channel, 12 busy, 13 station_unconfigured |
| Readiness | 0 unavailable, 1 not_ready, 2 ready, 3 faulted |
| Source | 0 live, 1 replay, 2 injected |
| UtcSource | 0 unset, 1 execution_host_clock, 2 synchronized_external, 3 pc_estimate |
| ObservationKind | 0 sounding, 1 call, 2 partial_frame, 3 discontinuity |
| Conclusion | 0 none, 1 TIS, 2 TWAS, 3 FROM |

~~~text
Scope = station_epoch:u64, command_scope:u64, config_revision:u64,
        channel_generation:u64, link_epoch:u64                    // 40 bytes
FieldError = field:u16, element:O(ID), member:O(u8), status:u16     // <=72
Outcome = phase:u8, status:u16, scope:Scope, saved_revision:u64,
          diagnostic:Reason, errors:V(8,FieldError)               // <=790
ResultPayload = outcome:Outcome, operation_body                  // <=16,384
~~~

The result header correlates boot/session/request and echoes the operation. accepted has status ok and no operation body; rejected/failed/cancelled/unknown have no operation body. completed has status ok and the exact operation body below. Invalid fields beyond the first eight are represented by field=0/status=limit as the eighth error. No object pointers or platform errno values cross the wire. Local-only transport failure may be synthesized by the PC provider, clearly distinguished from a received result.
Scope values in every Outcome/Snapshot describe current host state, not invented acknowledgments of requested state. A field not yet available is zero. Completed validates a defined milestone, not merely queue acceptance. Every accepted mutating request reaches exactly one terminal Outcome; later station transitions use events.

Tokens start nonzero when established and never wrap; reset the execution host before u64 exhaustion. Station epoch changes only when the station instance is replaced/reset. Command scope changes on configuration activation, manual selection/hold context replacement or explicit station restart, never on ordinary autonomous scan dwell/tuning. Channel generation changes on a confirmed capture-channel context transition. Link epoch changes when an exchange begins or retires; idle has the latest epoch, initially zero. Configuration revisions identify immutable complete records and are monotonically allocated; active and saved may differ.
When no valid active Settings record exists, A=0 is a valid exact-match precondition for ValidateSettings/ApplySettings only; a valid station E still comes from Snapshot. The first successful activation creates a nonzero active revision. In a request Scope, unused fields MUST be zero. The command table's preconditions use E=station_epoch, C=command_scope, A=active config revision, H=channel_generation, L=link_epoch. Listed fields must match at admission and immediately before first effects. Scan operations deliberately require E,C but not H; normal scan progress cannot invalidate Hold/Stop. Sound/Call require H and a held confirmed channel. Linked operations require L, not a PC-derived frequency.
Cleanup commands StopAle and SetTransmitEnabled(false) use an all-zero Scope and require only valid boot/session authority. Their effect cannot be blocked by stale configuration, tune or link tokens. They do not bypass TX cleanup checks.

## 5. Settings and capability records

~~~text
Channel = id:ID, name:Name, frequency_hz:u64, tx_allowed:b          // <=203
Group = id:ID, name:Name, channel_indices:V(32,u8), dwell_ms:u32,
        tx_allowed:b, sounding_allowed:b                         // <=233
Settings = schema:u16, profile_id:ID, profile_name:T(63), own:Address,
           channels:V(32,Channel), groups:V(16,Group),
           selected_group:O(u8), parked_tx_hz:O(u64),
           sounding_seconds:u32, call_scan_seconds:u32,
           tx_preference:b, auto_answer:b, loss_policy:u8         // <=10,397
SettingsRecord = revision:u64, settings:Settings                  // <=10,405
FieldLimit = max_channels:u8, max_groups:u8, max_members:u8,
             max_address:u8, max_amd:u8                           // 5
Capability = operation:u16, variants:u16                         // 4
HelloInfo = major:u8, minor:u8, transport_epoch:u64,
            device_id:B(32), firmware:T(63),
            core_revision:T(64), station_revision:T(64),
            limits:FieldLimit, capabilities:V(32,Capability),
            station_features:u16, event_kinds:u16, heartbeat_ms:u32, loss_ms:u32,
            payload_max:u32, event_record_max:u16, event_batch_max:u8,
            mutation_cache_count:u16, mutation_cache_ms:u32,
            event_ring_count:u16                                 // <=402
~~~

Settings schema is exactly 1. Profile ID is an opaque single-active-profile identity, not a remote path or multi-profile management API. Name is 1..63 bytes with the Name character rules. Addresses use the source validator [A-Z0-9], not arbitrary displayed partial addresses. Channel IDs and group IDs are unique within their own tables; frequencies are distinct. Group names are distinct; member indices refer to the same Settings record's channel array, preserve order and are unique within a group. Empty groups and no selected group are valid inactive configuration. All v1 channels are receive-enabled USB mode; there is no remote peripheral mode setting.
Channel frequency range is 1,800,000..54,000,000 Hz, subject to additional host eligibility. Parked TX frequency uses that same range; absence disables this station policy. Dwell is 1..60,000 ms. Sounding and call-scan duration are each 5..60 seconds. Automatic answer does not grant TX permission. There is no scheduled-sounding preference/capability in v1. Contacts/preset editors remain PC conveniences; actual calls/messages send their bounded selected values.
Remote cold boot loads valid saved settings but leaves station reception/scanning/transmission stopped. Saved TX preference is retained but does not start transmission. Policy 0 is an explicit unconfigured state, not an alias for any runtime choice: it inhibits remote station activation and all TX until a durable policy 1/2/3 is applied. Missing/corrupt settings expose unavailable readback and HoldCause=policy_unconfigured; no fallback record grants autonomous operation. A configured record cannot be changed back to policy 0 through Apply.
Policy 0 represents an unconfigured policy; the operator must select a supported policy before relying on unattended operation.

Capabilities list supported operation IDs sorted ascending without duplicates. Mandatory: 0001..0007, 0010..0013, 0020,0021,0022,0028,0029,0030. TX Sound/Call/AMD/Unlink are listed only when implemented; readiness temporarily false does not remove a capability. Capability variants are a bitset: Scan uses bits 0..3; ReadSettings/ApplySettings/SetReceiveEnabled/SetTransmitEnabled/Sound use bits 0..1 corresponding to their selector/mode/boolean/kind; Call uses bit 0 ordinary and bit 1 directed LQA; every other operation uses only bit 0. Mandatory operations support all their defined variants. Unsupported variants are rejected/unsupported, not guessed from other bits.
station_features bits: 0 parked-TX-frequency station policy, 1 local estimated SNR, 2 local decoder-vote quality, 3 peer LQA. Other bits zero. Missing optional station features are not advertised; a present parked frequency without bit 0 is unsupported. Supported event bits correspond to kinds 1..8 below (bit kind-1); reception/config/health/gap bits are mandatory. No future feature bit is advertised.
Device ID contains 1..32 stable opaque bytes. Firmware/station/core revision strings identify the installed builds; empty means unavailable and must be shown as unknown, not inferred. HelloInfo's transport/cache limits equal this document; the five FieldLimit values are positive and at most the fixed maxima. Remote binding has no audio/radio plugin names.

FieldError field IDs (u16): 0 whole record, 1 schema, 2 profile_id, 3 profile_name, 4 own, 5 channels, 6 channel.id, 7 channel.name, 8 channel.frequency, 9 channel.tx, 10 groups, 11 group.id, 12 group.name, 13 group.members, 14 group.dwell, 15 group.tx, 16 group.sounding, 17 selected_group, 18 parked_tx, 19 sounding_seconds, 20 call_scan_seconds, 21 tx_preference, 22 auto_answer, 23 loss_policy, 24 peer, 25 AMD, 26 scope. element is the relevant channel/group ID when available; member is a zero-based array index when useful.

## 6. Exact request/response payloads

All IDs are hexadecimal. An empty payload/body has zero bytes. Sizes are maximum request payload bytes. Scope follows the field order in section 4; operation data follows it.

| ID / operation | Request payload, in order | Preconditions | Max | completed body / milestone |
|---|---|---|---:|---|
| 0001 Hello | transport_epoch:u64,min_major:u8,min_minor:u8,max_major:u8,max_minor:u8,client_id:B(32),client_name:T(63) | initial, Ready epoch | 111 | HelloInfo; authority assigned, no station action |
| 0002 Heartbeat | empty | session | 0 | empty; lease refreshed |
| 0003 GetSnapshot | after_revision:u64 | session | 8 | O(Snapshot); absent iff unchanged |
| 0004 GetRequestResult | target_boot:u64,target_session:u64,target_request:u64 | session | 24 | QueryResult; no execution |
| 0005 Detach | empty | session | 0 | empty; authority revoked and loss handling admitted, not proof of unkey |
| 0006 GetTime | empty | session | 0 | TimeSample; monotonic anchor captured at dispatch, no clock change |
| 0007 SetUtc | expected_utc_revision:u64,reference_time_request:u64,anchor_unix_ms:i64,uncertainty_ms:O(u32),valid_for_ms:u32 | session, UTC revision and fresh anchor | 33 | ClockStatus; mapping installed/invalidated, no station action |
| 0010 ReadSettings | selector:u8 (0 active,1 saved) | session | 1 | SettingsRecord; unavailable if no valid record |
| 0011 ValidateSettings | scope:Scope,candidate:Settings | E,A | 10,437 | empty; whole candidate valid, no effects |
| 0012 ApplySettings | scope:Scope,mode:u8 (0 volatile,1 durable),candidate:Settings | E,A | 10,438 | empty; record activated; revisions in Outcome |
| 0013 SaveSettings | scope:Scope | E,A | 40 | empty; exact active record durably committed |
| 0020 SetReceiveEnabled | scope:Scope,enabled:b | E,C when true; E when false | 41 | empty; receive admitted/retired, cleanup observed |
| 0021 Scan | scope:Scope,action:u8 (0 start,1 hold,2 resume,3 stop) | E,C | 41 | empty; start/resume intent admitted, hold/stop settled |
| 0022 SetTransmitEnabled | scope:Scope,enabled:b | E,A when true; none when false | 41 | empty; durable preference activated; disable also cleaned up |
| 0023 Sound | scope:Scope,kind:u8 (0 TWAS,1 TIS) | E,C,H | 41 | empty; requested burst played and radio unkeyed |
| 0024 Call | scope:Scope,peer:Address,directed_lqa:b | E,C,H | 58 | empty; link established; any LQA report is a separate correlated event |
| 0025 CallWithMessage | scope:Scope,peer:Address,text:AMD | E,C,H | 149 | empty; link established after call carrying AMD, not peer application delivery proof |
| 0026 SendLinkedMessage | scope:Scope,peer:Address,text:AMD | E,C,L | 149 | empty; message played and RX restored, not peer delivery proof |
| 0027 Unlink | scope:Scope | E,C,L | 40 | empty; link retired and cleanup observed |
| 0028 StopAle | scope:Scope (all zero) | none | 40 | empty; ALE receive/scan/exchange retired and checked cleanup complete |
| 0029 ResumeAfterControllerLoss | scope:Scope | E,A | 40 | empty; loss hold cleared, interrupted TX/exchange not replayed |
| 0030 ReadEvents | cursor_boot:u64,next_sequence:u64,max_count:u8 | session | 17 | EventBatch; at most requested count and 3 |

~~~text
QueryResult = target_boot:u64, target_session:u64, target_request:u64,
              cached:O(CachedOutcome)                            // <=817
CachedOutcome = operation:u16, outcome:Outcome                   // <=792
EventBatch = first_retained:u64, next_cursor:u64, lost_before:u64,
             has_more:b, events:V(3,B(4096))                     // <=12,320
~~~

Each EventBatch blob is one complete EventRecord below, not a nested 40-byte frame. The response header belongs to ReadEvents; max_count is 1..3, otherwise invalid. QueryResult can return an in-flight accepted outcome; absent means unknown, not failed/unsent. A target_boot different from the current boot always returns absent, even if numeric session/request IDs have been reused since restart; all three target IDs must be nonzero. Do not recursively embed operation bodies. Detach's result is the last ordinary result allowed on that session; encode/queue it before closing transport, with a 250 ms flush budget. If lost, the PC cannot assert board state; loss handling is already active.
Hello range MUST include 1.0; this release selects only 1.0. Empty client ID is invalid. Client identity is diagnostic, not authentication. All mutating operations except Detach send accepted before the terminal result; control operations send one terminal result. The provider must tolerate the terminal result immediately following accepted in the same read.
Call, including directed LQA, completes when the link is established. The directed flag requests the supported LQA exchange but does not make command completion proof of a report: any observed peer/local report is separately published with exchange_id and validity; absence remains absent. A link-establishment timeout is failed/station_failure with current Snapshot link/cleanup state. Call/AMD never claims application-level delivery acknowledgment absent such a protocol signal.
A missing optional operation is unsupported, not busy. A configured but unavailable action is unavailable with an inhibit/readiness reason. SetReceiveEnabled(false) while a scan/exchange is active returns busy; StopAle is the explicit broad stop. Scan(start/resume) does not wait for an entire sweep; Snapshot/events confirm actual tune progression. Hold completion captures its current confirmed channel in the result Scope, allowing a subsequent channel-bound TX command.
ResumeAfterControllerLoss restores only pre-loss receive/scan intent retained by the station; it does not restart a retired exchange, clear explicit Stop/fault/save-failure inhibits or change saved TX permission. If no loss hold exists it is an idempotent no-op. Under policy 0 it fails/denied.

### UTC synchronization from the PC

The PC provider MUST synchronize on each successful connection, including application startup and reconnection, then attempt a fresh synchronization every 300,000 ms while connected. It also synchronizes after detecting a PC wall-clock adjustment. Heartbeats continue independently throughout. Each exchange has a 3,000 ms response deadline; failure is visible, and the provider retries after 30,000 ms without a busy loop. A missed update preserves an existing mapping only until its stated expiry; it does not extend validity. The standard PC provider requests 900,000 ms validity. These are control-interface defaults, independent of board or processor.

~~~text
UtcMapping = revision:u64, anchor_monotonic_us:u64, anchor_unix_ms:i64,
             uncertainty_ms:O(u32), rate_uncertainty_ppm:O(u32),
             valid_until_monotonic_us:u64, source:u8               // <=43
ClockStatus = utc_revision:u64, mapping:O(UtcMapping)               // <=52
TimeSample = sample_monotonic_us:u64, clock:ClockStatus             // <=60
~~~

At cold boot without another qualified time source, ClockStatus is revision=0/mapping absent. An optional onboard time source can establish a mapping under the same rules; the interface never assumes such hardware exists. GetTime captures the execution-host monotonic value at dispatch and returns current ClockStatus. The modem caches the four most recent fresh GetTime request IDs and their captured anchors for this session, expiring each after 10,000 ms (evict oldest when full). A duplicate-ID GetTime returns its cached result, not a fresh measurement; the PC uses a new request ID for each time measurement. Retiring a session discards these anchor references, not an already installed UTC mapping.

The PC samples its UTC and monotonic clock immediately before sending GetTime and after receiving its result. A PC clock step during that interval invalidates the measurement. It assigns the midpoint of the two UTC readings to the returned modem anchor, rounded to the nearest millisecond (ties toward later UTC). SetUtc carries that UTC estimate and the GetTime request ID. If a bounded host-clock error is known, uncertainty includes that bound, half the elapsed round-trip interval and rounding, rounded upward to whole milliseconds. If the host accuracy is unknown, uncertainty is absent, never fabricated zero. This is `pc_estimate`, not a claim of RF or externally calibrated time.

SetUtc requires the current UTC revision (0 is valid before the first mapping), a retained GetTime from the same boot/session no older than 10,000 ms, and validity in 1..3,600,000 ms. Preconditions are checked again at commit. A stale reference/revision returns stale without change. Success increments utc_revision and installs a mapping at the referenced monotonic anchor, with expiry `anchor + 1000 * valid_for_ms`; already-expired or overflowing values are invalid. Mapping revision equals ClockStatus.utc_revision. Source is always 3 for this operation. Any optional rate-error bound comes from the execution host's qualified clock characteristics, not a guessed PC value. No filesystem write or RTC hardware change is required.

`valid_for_ms=0` explicitly invalidates the mapping; reference_time_request and anchor_unix_ms MUST then be zero and uncertainty absent. Only the current UTC revision/session are required. It increments utc_revision even if already unset. The PC uses this when its wall clock is known invalid; a routine failed exchange alone need not erase a still-valid mapping. An uncertain SetUtc outcome is reconciled by GetTime/QueryResult, never by replaying an old anchor as a new measurement. Concurrent SetUtc operations serialize and compare revisions. Expiry increments utc_revision and clears the active mapping once; a stale PC revision requires a fresh GetTime.

UTC at an event is derived from that event's original monotonic capture time, not transport arrival or delayed decoder publication: `anchor_unix_ms + floor((event_monotonic_us - anchor_monotonic_us) / 1000)`. A mapping applies only at or after its anchor and strictly before expiry. Keep at most four mapping versions, oldest first, for delayed observations, with nonoverlapping effective intervals: installing a mapping closes ALL older intervals at the new anchor; explicit invalidation closes ALL retained intervals at the invalidation instant. Expiry ends the current interval without reviving an older one. Never fall back to an old mapping after a supersession/invalidation/expiry boundary. A new anchor predating the most recent UTC revision-change instant is stale, even if its GetTime reference remains cached. Retain closed intervals only for observations captured before their end; if the needed version is gone, UTC is absent. These interval boundaries also apply to onboard time-source updates. Freeze published events and logs; later corrections never rewrite them. Mapping corrections may move UTC backward while monotonic ordering remains unchanged.

When clock-anchor, rate and event-time uncertainty are all bounded, event UTC uncertainty is the anchor bound plus `ceil(elapsed_us * ppm / 1,000,000,000)` plus `ceil(event_time_uncertainty_us / 1000)` milliseconds; otherwise it is absent. Arithmetic must be overflow-checked. All present uncertainties are bounds, not accuracy guarantees. Event UTC carries its mapping revision/source/optional uncertainty. The UI can show synchronization age from GetTime's monotonic sample and the mapping anchor, current validity from ClockStatus, and failed sync attempts from provider diagnostics. Missing UTC remains missing in logs/report preparation; PC arrival time may be stored separately but never substituted as RF time. A PC consumer that needs some time for its existing report, display or history policy (for example the recorded time of an HFLINK report) uses the PC's own receipt time, captured once at the first live delivery of an event that held no UTC and labeled as PC receipt time. It is never written into the event, never given to a recovered, replayed or restored event, and never presented as a capture time.

UTC synchronization MUST NOT step the monotonic clock, change sample indices, channel generation, configuration revision, command scope, scan dwell, heartbeat lease, TX deadline or operation ordering. No UTC field is used as an ALE timing authority. A discontinuous monotonic time source requires a new execution boot identity and invalidates mappings/anchors; it cannot be hidden with a SetUtc correction.

## 7. Settings commits and loss transitions

All complete settings mutations share one serialized authority, including SetTransmitEnabled. Validate has no effects. Apply/Save compare the supplied active revision before committing. Apply reaches a permitted reconfiguration boundary before its first effect; otherwise rejected/busy. Concurrent ordinary setting mutations are rejected/busy rather than partially merged. SetTransmitEnabled(false) is the reserved exception: its runtime inhibit/cleanup takes effect immediately even during an admitted Apply/Save; its durable update is serialized after that transaction.
Volatile Apply atomically activates a new immutable revision and leaves saved revision unchanged. It cannot alter loss policy. Durable Apply first persists the complete candidate, then activates that exact revision; failure before commit leaves both old records intact. Once saved commit succeeds, cancellation/controller loss does not abandon activation: the owner finishes activation before handling the loss transition. Power/reset between commit and activation can still expose differing records during recovery; both revisions are reported honestly. Cold boot installs the saved record but remains stopped.
Save persists the exact current active revision; it does not create a new active revision or change operation. It rejects stale if the specified active revision no longer matches. Save failure preserves the preceding saved record. An interrupted write never creates a partially valid saved Settings record.
The persistence adapter must recover a complete validated old or new committed record after interruption. Storage medium, partitioning and record format are platform design choices; redundant validated copies with generation/commit markers are one possible realization, not wire fields. Missing/corrupt media or unqualified write/flush behavior cannot be reported as durable success. Storage work must not block audio deadlines or immediate Disable TX. See the architecture's durability contract.
SetTransmitEnabled(true) performs the same durable transaction on only the preference field after validating E,A; activation cannot override other inhibit reasons. false immediately inhibits new TX and starts checked cleanup, bypassing revision preconditions, then persists a complete settings record with TX=false. Save failure leaves the effective inhibit latched and reports failed/persistence_failure with the actual active/saved revisions. Do not report a false remembered preference if the active record was not committed. A subsequent explicit successful true clears only this save-failure-disable latch; every other eligibility check still applies.
Every admitted false increments a disable generation. An earlier Apply/true activation MUST NOT clear a newer disable latch. The serialized false save edits the THEN-current complete active record, preserving fields committed by earlier transactions. Only an explicit true admitted after the latest disable may clear that latch after its successful commit, and only if no still-newer disable arrived. If cleanup and persistence both fail, the result uses station_failure with a field-21 persistence_failure detail; Snapshot exposes both cleanup/persistence phases. No failure restores TX.
The first durable selection of policy 1/2/3 removes only the policy-unconfigured activation inhibit. It does not start the station or clear a controller-loss hold. Changing the loss policy is not itself a detach/resume action.

On authority loss, queued accepted requests that have not begun effects fail/controller_lost; started work is handled as follows:
- Policy 1 continues active configuration and already-started work, including automatic answers permitted by that configuration. No lost/unknown PC request is recreated.
- Policy 2 inhibits all new TX, cancels/cleans up the active exchange and resumes eligible receive/scan intent after cleanup. Policy 3 also retires receive and scanning. Both latch their hold until explicit ResumeAfterControllerLoss.
- Policy 0 remains stopped/inhibited. Every policy retains bounded TX completion/abort/unkey and faults; none authorizes leaving failed TX keyed.
A session is already invalid when policy work begins, so stale buffered commands cannot reverse it. Changes committed before loss are authoritative; uncommitted changes are not. Plugin detach/drain releases PC-owned buffers/callbacks, not proof that an intentionally autonomous station stopped.

## 8. Snapshot layout

~~~text
PeerLqa = report_requested:b, ber_code:O(u8), sinad_db:O(u8),
          multipath_ms:O(u8)                                     // <=7
ActionState = operation:u16, variant:u8, available:b, reason:u16  // 6
Pending = session:u64, request:u64, operation:u16, phase:u8        // 19
Snapshot = revision:u64, scope:Scope, saved_revision:u64,
           receive:u8, scan:u8, link:u8, message:u8,
           channel_index:O(u8), group_index:O(u8), peer:T(15),
           current_exchange:O(u64),
           requested_hz:O(u64), confirmed_hz:O(u64),
           tx_preference:b, tx_effective:b, inhibit:u16,
           rx_readiness:u8, tx_readiness:u8, cleanup:u8, hold:u8,
           persistence:u8, active_loss_policy:u8, saved_loss_policy:u8,
           peer_lqa:O(PeerLqa), pending:V(10,Pending),
           event_next:u64, event_first_retained:u64, event_dropped:u64,
           source_frames:u64, source_gap_events:u64, observation_drops:u64,
           actions:V(32,ActionState), diagnostic:Reason,
           clock:ClockStatus                                      // <=773
~~~

Snapshot boot/session are its enclosing frame identities. Event/history IDs are never inferred from PC state. revision starts at 1 and increments on any published value change; GetSnapshot(0) always includes a Snapshot. Wrong/future nonzero after_revision returns stale, not unchanged. Reading does not change station time. Readiness is board-authoritative. Disconnected cached snapshots are marked stale by the provider; no wire field falsely guarantees future freshness.
PeerLqa optional values are actual peer report values: BER code 0..30 (31/unknown becomes absent); SINAD dB 0..30 (31/unknown absent); multipath milliseconds 0..6 (7/not-measured absent). An unavailable metric is absent, not zero. Local measurement records below are separate. Per-action reason uses Inhibit, zero iff available; actions list every supported variant of state-changing station operations in ascending (operation,variant) order, using the Capability variant numbers. Thus Scan Start/Hold/Resume/Stop and TX Enable/Disable have separate board-authoritative availability. The presenter does not reimplement eligibility or infer it from PC resources.
source counters are cumulative within station_epoch; they never imply a measured physical BER. pending lists admitted nonterminal mutations (including cleanup) in request order. Missing channel/group is permitted before an applied plan or confirmed tuning. No PC Audio/Radio readiness enters these values.

## 9. Events and receive details

Event kinds: 1 reception, 2 amd_received, 3 link_transition, 4 local_quality, 5 peer_lqa, 6 config_change, 7 health, 8 gap. event_kinds uses those numeric positions. Every EventRecord includes its metadata even when carried in a standalone event frame; duplicate header sequence/kind/boot MUST match.

~~~text
EventMeta = kind:u16, boot:u64, sequence:u64, station_epoch:u64,
            input_epoch:u64, channel_generation:u64,
            sample:O(SamplePosition), monotonic_us:u64,
            time_basis:u8, time_uncertainty_us:O(u32),
            utc:O(UtcTime), source:u8                             // <=97
SamplePosition = segment:u64, sample_index:u64                    // 16
UtcTime = unix_milliseconds:i64, source:u8, mapping_revision:u64,
          uncertainty_ms:O(u32)                                  // <=22
EventRecord = meta:EventMeta, body                                // <=4,096
LocalQuality = mean_vote_disagreements:u8, accepted_words:u32      // 5
EstimatedSnr = db:f64, signal_symbols:u32, baseline_symbols:u32     // 16
ReceivedCommand = kind:u8, raw_word:u32, valid:b, text:T(128),
                  peer_lqa:O(PeerLqa)                             // <=144
Reception = observation_kind:u8, own:T(15), origin:T(15), dest:T(15),
            channel_id:T(63), declared_hz:O(u64), confirmed_hz:O(u64),
            conclusion:u8, flags:u16, first_sample:O(SamplePosition),
            raw_words:V(128,u32), raw_words_omitted:u32,
            commands:V(20,ReceivedCommand),
            local_quality:O(LocalQuality), estimated_snr:O(EstimatedSnr)
                                                                  // <=3,576
~~~

Reception flags bits: 0 origin_complete, 1 destination_complete, 2 chain_broken, 3 truncated, 4 acquired_mid_chain, 5 invites_response, 6 group_call; other bits zero. ReceivedCommand kind: 0 unknown,1 AMD,2 LQA; text may be empty/incomplete and up to 128 source bytes, unlike the 90-character TX limit. raw_word uses its lower 24 bits; upper eight zero. Invalid/partial commands remain observations, not actionable instructions. LocalQuality votes are 0..48 with accepted_words>0; EstimatedSnr counts are nonzero. Neither is a peer report. SNR is dB from the shared estimator; no wire conversion into SINAD/BER is permitted.
Source denotes live/replay/injected. Invalid address characters may be preserved in bounded reception text; completeness flags control interpretation. Input/sample metadata is absent/zero only when inapplicable. Monotonic microseconds are since boot; a present UTC has source 1, 2 or 3 and nonzero mapping revision; unset source 0 is represented by absent UTC. Sources 1/2 must meet the same bounded mapping/validity semantics; only a qualified execution-host adapter can assert them. UTC is never used for ALE protocol deadlines. Counter overflow is a station fault; never wrap event sequence.
`time_basis` is 0 occurrence, 1 capture, or 2 publication_only. Receive-derived kinds 1/2/4/5 use the original sample time (1) when mapped into the execution-host clock; if that mapping is unavailable, they use local publication time (2), with UTC absent. Publication time is diagnostic and MUST NOT be presented as RF time. Kinds 3/6/7/8 use their station/event occurrence time (0). `time_uncertainty_us` bounds that timestamp's uncertainty in the declared monotonic domain; absent means unknown, not zero. Optional sample positions remain useful even when their mapping to monotonic time is unavailable. UTC derives only from basis 0 or 1 and includes any known timestamp uncertainty as specified above. Unknown capture timing does not cause rejection of an otherwise useful decode.

| Event | Body field order | Maximum body |
|---|---|---:|
| 1 reception | Reception | 3,576 |
| 2 amd_received | reception_sequence:u64,command_index:u8,origin:T(15),dest:T(15),text:T(128),complete:b | 174 |
| 3 link_transition | exchange_id:u64,link_epoch:u64,origin:u8,old_phase:u8,new_phase:u8,peer:T(15),own:T(15),confirmed_hz:O(u64),lqa_requested:b,local_ber_code:O(u8),cause:u8,terminal:b,status:u16,diagnostic:Reason | 231 |
| 4 local_quality | reception_sequence:u64,peer:T(15),confirmed_hz:u64,quality:O(LocalQuality),snr:O(EstimatedSnr) | 56 |
| 5 peer_lqa | reception_sequence:u64,exchange_id:u64,link_epoch:u64,peer:T(15),report:PeerLqa | 48 |
| 6 config_change | active_revision:u64,saved_revision:u64,active_policy:u8,saved_policy:u8,persistence:u8 | 19 |
| 7 health | severity:u8 (0 info,1 warning,2 fault),status:u16,inhibit:u16,diagnostic:Reason | 167 |
| 8 gap | first_missing:u64,last_missing:u64,reason:u8 (0 ring_overwrite,1 producer_drop) | 17 |

An exchange_id is a nonzero boot-local producer identity allocated once per incoming/outgoing exchange, retained through its terminal event and never reused in that boot. Its full identity is (device_id,boot_id,exchange_id), independent of event sequence, controller session and changing link_epoch. Link-transition origin is 0 local or 1 incoming; cause is 0 progress,1 completed,2 operator_stop,3 controller_loss,4 protocol_timeout,5 device_fault,6 peer_closed,7 local_unlink. terminal marks the last exchange outcome; a failure can still require cleanup, truthfully shown in Snapshot. The link-transition fields own, confirmed_hz, lqa_requested and local_ber_code are the station's facts at the moment of the transition, captured by the station owner then and never rebuilt from a later Snapshot: own is the station's own address in force for that exchange (empty only when none was configured); confirmed_hz is the confirmed channel of the exchange, absent when no frequency was confirmed; lqa_requested says the exchange carried a directed LQA request (ours when origin is local, the peer's when incoming); local_ber_code is the existing local BER code 0..30 for this exchange, absent when not measured (31/unknown becomes absent, as for PeerLqa). They exist because a call with no response has no Reception to join, and a scan or settings change after the exchange makes a later Snapshot say something else. They are observations, not history management. Peer-LQA exchange_id is zero only for a report outside an admitted exchange. Reconnect does not create replacement exchange identities.
AMD/local-quality/peer-LQA events refer to the associated reception sequence and are additional typed views, not duplicate received messages. A consumer displaying both MUST de-duplicate on that reference/command index. The reception can already be evicted; absence is explicit and does not invalidate its surviving typed event. Partial AMD is never labeled complete. Event kind 8 does not generate another event when it itself is overwritten.
The board event ring is RAM-only in v1. No persistent reception/exchange history or flash log is required. Reboot changes boot identity and loses the ring/cache; the provider must show the discontinuity rather than fabricate or silently join history. PC-owned history may preserve received records with their original producer identities.
Live event push is best effort and lower priority than command outcomes. A new session pushes only events produced after its successful Hello; pre-session events remain historical and are available only through ReadEvents. The event ring is authoritative for ReadEvents; push does not consume it. Cursor is (boot,next_sequence), with next_sequence=0 requesting earliest retained and normalizing to first_retained with lost_before=0. Wrong boot returns cursor_reset_required. Cursor ahead of event_next returns invalid. A nonzero cursor behind retained history returns the exact lost_before count and first retained events. Next cursor is one past the last returned sequence; with no events it is max(normalized_requested,first_retained), bounded by event_next. has_more is true iff another retained event exists at that moment.
Event sequence starts at 1 per boot and advances for every attempted event, including producer drops; Snapshot event_dropped counts omissions. ReadEvents skips missing sequences and reports them through lost_before for the gap before its first returned event; it stops a batch before an internal sequence gap, so the next call reports that gap. A no-event tail returns next_cursor=event_next and lost_before equal to the skipped tail. A resynchronization Snapshot cannot reconstruct missing receptions. A modem need not push any event (the firmware of 2026-12 serves them by ReadEvents only), so how an event arrived does not say whether it is new. The provider MUST keep history out of automatic reporting, and it decides by number: the event_next of the first Snapshot it applies after a session's Hello is that session's floor (a zero is not taken). An event is live iff it was pushed in this session, or was read back with a sequence at or above the floor on the session's boot. Every other event read back is recovered: the backlog of before the session, the events of an absence after a reconnect, a restarted modem's ring until the new session's own floor, and the events produced between Hello and that first Snapshot, which stay history rather than being guessed. PC arrival time is never the proof, and the rule adds no request. That distinction is the PC provider's own delivery record (`EventDelivery` live/recovered on the in-memory event, default recovered): it is never an ALE1 field and is not a modem obligation. Durable history, logs, report policy and HFLINK posting are PC functions; the modem publishes station facts and the bounded RAM event ring specified here, and carries no reporting field or logic. Events already delivered are de-duplicated by (device_id,boot_id,sequence). Every stored event carries the negotiated device identity out of band even though it is not repeated in each wire payload.

## 10. Scheduling, output ownership and failure

try_write/receive copy an admitted prefix before returning; callers retain unconsumed suffixes. try_read/take_output copy bytes into caller-owned storage and consume only that prefix. No pointer or borrowed buffer survives a call. No callback into station logic occurs while parsing. Closing stops admission and drains only local transport ownership; a USB failure may discard unsent bytes but never converts an uncertain transmission into confirmed-unsent.
MonotonicTime is u64 boot microseconds. WorkBudget contains u32 max_rx_bytes,max_records,max_tx_bytes; zero grants no work in that category. One service call is capped at 4,096 input bytes parsed, four total complete records dispatched/copied, and 4,096 output bytes encoded, also respecting the caller's smaller bounds. Partial work resumes next call. Engine scheduling/time is external and does not depend on these calls or PC polling. Processing a complete large Settings record is bounded by the fixed table sizes; no unbounded generic RPC/reflection work exists.
The endpoint reserves two outcome slots (accepted/final) per admitted mutation and one per admitted control request: at most 24 live result slots, plus the caches/ring above. A finished frame is never interleaved with another frame. At a frame boundary priority is cleanup result, other result (oldest first), event push. Ordinary commands cannot consume the two cleanup admission slots. Heartbeat/result-query/reads use control slots; when full, caller sees busy/backpressure, not overwritten results.
At most one complete frame plus one partial frame is staged in either direction, in addition to typed queues. Frame-size and timeout checks occur before allocation. If host reads stall, stop event push before filling result capacity. A command is not admitted unless its results fit; already admitted outcomes remain cached even when delivery fails. FIFO byte order means a cleanup command cannot overtake bytes already submitted by the PC; therefore the PC provider must prioritize cleanup before serializing its next ordinary frame.
Cached outcomes and logical identity survive controller detach for their retention interval but do not require persistence across board restart. Destruction releases all local callbacks/buffers; it does not wait for an intentionally autonomous station to stop. StopAle completion and Detach completion are different milestones.
On execution-host boot and every radio-control re-enumeration/recovery, output is inhibited and the radio adapter's first control action is unconditional unkey, followed by fresh receive confirmation before ordinary control or TX eligibility. Require a verified enabled independent radio TX timeout as a backstop; loss of controller execution cannot promise immediate CI-V unkey. For USB audio, normal drained completion means the last valid-sample packet actually completed transfer, prior packets are accounted for, and a qualified device/codec tail elapsed before checked unkey/RX restoration. Submission to a queue is not completion; none of these milestones proves RF output or peer delivery. Abort/reset recovery unkeys promptly without waiting for a successful normal drain. These are generic adapter obligations, not a prescribed board or radio command encoding.

## 11. Worked byte vectors

Spaces/newlines below are presentation only. All vectors include the exact 40-byte header; no CRC follows. Session=1 and boot=2 are illustrative opaque identities, not prescribed allocation values.

TransportReady for epoch=7, boot=2; payload length=8:
~~~text
41 4C 45 31 01 00 04 00 00 00 00 00 08 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
02 00 00 00 00 00 00 00
07 00 00 00 00 00 00 00
~~~

Initial Hello request ID=1: Ready epoch=7, version range exactly 1.0, client ID=01, name="PC"; payload length=19.
~~~text
41 4C 45 31 01 00 01 00 01 00 00 00 13 00 00 00
00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00
07 00 00 00 00 00 00 00
01 00 01 00 01 00 01 02 00 50 43
~~~

Heartbeat request ID=2, empty payload:
~~~text
41 4C 45 31 01 00 01 00 02 00 00 00 00 00 00 00
01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00
02 00 00 00 00 00 00 00
~~~

Heartbeat completed result ID=2: phase=3,status=0,E=3,C=4,A=5,H=6,L=0,saved=5, empty diagnostic/errors. Payload length=54.
~~~text
41 4C 45 31 01 00 02 00 02 00 00 00 36 00 00 00
01 00 00 00 00 00 00 00 02 00 00 00 00 00 00 00
02 00 00 00 00 00 00 00
03 00 00 03 00 00 00 00 00 00 00 04 00 00 00 00
00 00 00 05 00 00 00 00 00 00 00 06 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 05 00 00 00 00
00 00 00 00 00 00
~~~

Scan Hold request ID=3: E=3,C=4 and unused A/H/L=0, action=1; payload length=41. Channel progression since the preceding Snapshot does not stale this request.
~~~text
41 4C 45 31 01 00 01 00 21 00 00 00 29 00 00 00
01 00 00 00 00 00 00 00 03 00 00 00 00 00 00 00
02 00 00 00 00 00 00 00
03 00 00 00 00 00 00 00 04 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 01
~~~

SetUtc request ID=5: expected UTC revision=0, reference GetTime request=4, illustrative Unix milliseconds=1000, uncertainty=10 ms, validity=900,000 ms; payload length=33. A real PC supplies its current UTC, not this illustrative value.
~~~text
41 4C 45 31 01 00 01 00 07 00 00 00 21 00 00 00
01 00 00 00 00 00 00 00 05 00 00 00 00 00 00 00
02 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 04 00 00 00 00 00 00 00
E8 03 00 00 00 00 00 00 01 0A 00 00 00 A0 BB 0D
00
~~~

A header with payload length bytes 01 40 00 00 declares 16,385 bytes: reject/close before payload allocation. Splitting any valid vector after byte 1, 39 or 40 yields the same single message; concatenating Heartbeat and Scan Hold yields two messages. These vectors are exercised by the portable codec tests.

## 12. Source mapping

Existing limits/semantics: shared/ale/station_profile.hpp (32/16, 63-byte IDs, 127-byte names); shared/station/station_profile_store.cpp (63-byte profile name); shared/ale/call_policy.hpp and sounding_policy.hpp (5..60 seconds); apps/terminal/ale_station_panel_contract.hpp (station operations, group plan and peer LQA); shared/ale/received_frame.hpp and receive_service.hpp (reception provenance/quality); core m141/orderwire/ale_orderwire.hpp (ASCII 0x20..0x5F, 90-character TX AMD).
A v1 adapter maps group indices back to existing channel IDs and reuses the shared validators; it does not fork station policy or run a PC scan engine for remote mode. Device-specific validation can reject an otherwise well-formed configuration with field errors.
Board bring-up and RF validation are outside this wire reference. A wire value alone does not establish support; check the peer capabilities and the result of each command.

## 13. ALE1 1.2: the link inactivity timeout (2026-12-05)

minor versions: 1.0 is sections 1 to 12. 1.1 adds the radio operations 0040 ReadRadio and 0041 ApplyRadio and FieldError fields 27..33 (the firmware radio-selection contract); the terminal supports these operations through its embedded radio configuration page. 1.2 adds the three items below and nothing else.
Settings schema 2 = schema 1 + link_timeout_seconds:u32 after loss_policy // <=10,401. 0: no timeout. 1..3600: seconds. Default 30. A schema 1 record has no such field and means 30. A record has exactly its schema's length: schema 2 that stops before the field is truncated, schema 1 with bytes after loss_policy has trailing bytes.
station_features bit 4: link timeout. Reported in a 1.2 session and in no earlier one. Version and bit must agree; the client fails Hello when a 1.2 answer lacks the bit, a 1.0 or 1.1 answer has it, or the answered version is above the one asked for (modules/station/ale_remote/remote_client.cpp on_hello).
link_transition cause 8: inactivity. Sent in a 1.2 session. A 1.0 or 1.1 session is sent 6 peer_closed with the diagnostic that says what closed the link.
FieldError field 34: link_timeout_seconds (shared/station/settings_validator.cpp field::link_timeout_seconds). Not 27: 27..33 are the modem's radio setup.
session schema: a 1.2 session reads and applies schema 2; a session below 1.2 reads and applies schema 1. A record in the other schema is rejected, field 1, unsupported, on both ends.
client readback: a ReadSettings answer is compared with the session schema before at_current_schema (State::session_schema, modules/station/ale_remote/remote_client.cpp on_command_result). The other schema, or one the contract does not define, fails the session: "The modem's settings are not in the schema of this session."; a schema 2 timeout above 3600 fails it with "The modem's settings are not valid: the link timeout is out of range." The record is not handed on; the command settles unknown with the reason.
client to a modem below 1.2: a record whose timeout is 30 goes out as schema 1. Any other value, 0 included, is answered by the client as rejected, unsupported, field 34, "This modem's firmware has no link timeout setting." and is not sent. A record read from such a modem is held at schema 2 with 30 (at_current_schema, shared/station/ale_contract.hpp).
modem: holds and saves schema 2. A schema 1 record from a session below 1.2 or from a card written by earlier firmware is held with 30. A session below 1.2 cannot see a timeout a 1.2 session set, and a whole record it applies puts 30 back. Firmware from before 1.2 does not read a schema 2 card record.
after the timeout: nothing is sent and the scan is left as it was before the link, on both stations: a running scan goes on, a held channel stays held, a call made from a stopped scan ends stopped (shared/station/station_engine.cpp remember_link sets the resume flag only when the scan phase is not manual_hold; pump_idle_scan stops a stopped-origin call). Endings by a termination still release a held channel on the native station.
when it changes: ApplySettings only on an idle station (both stations). A link that is up keeps the timeout it started with. The engine gives the value to the core's Ale2GLinkStation at configure (Ale2GLinkTiming::wait_for_activity_ms); neither station runs a timer of its own.
PC settings file: a schema 2 record has an eighth policy value, the timeout; a schema 1 file has seven and loads with 30 (apps/terminal/station_settings_store.cpp).
what restarts the timer: ALE frames on the link only. Operator voice, external or front-panel PTT and non-ALE data are not observable by either station today. The core has an input for such traffic (Ale2GLinkStation::note_link_traffic); no consumer calls it, because no consumer has an indication to report.
UI: Settings > ALE station > Link. Disabled with its reason when the station holds no saved record or lacks bit 4 (OperatorSnapshot::link_timeout, apps/terminal/operator_contract.hpp); OperatorController::apply_settings takes no change of the value then.
