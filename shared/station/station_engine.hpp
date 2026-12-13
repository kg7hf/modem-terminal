/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The ALE station engine: the rules of one local ALE station.
//
// 50K view: this is the station itself. It scans the channels of the selected
// group, answers and places calls, sounds, sends messages, and cleans up after
// every transmission. It is one object that one owner drives by calling step().
// It contains no code for a particular radio, sound card, screen or file. The
// program that hosts it gives it an Environment, which turns the engine's
// requests ("tune", "key", "play this audio", "is receive confirmed?") into
// real devices, and an ExchangeObserver, which hears about every directed
// exchange as it happens. The same engine source runs on the PC and, later,
// in an embedded modem.
//
// Detailed view: the engine moves the station rules that lived inside the
// terminal's StationRuntime. The rules are unchanged; only the surroundings
// are different. The radio, the capture route and the playback device are
// reached through Environment, which also supplies the identities the engine
// issues. Time comes from the AleReceiveClock the host passes in. The
// settings record is a station::Settings, checked by validate_settings()
// before it is installed. The transmit audio is rendered into storage the host
// supplies, so no call allocates, and a transmission that does not fit that
// storage is refused before anything is keyed. Text the engine keeps is held
// in bounded values. Only diagnostic text may be shortened to fit; an oversized
// AMD message is rejected. Every call runs on one owner: the engine has no
// locks and starts no thread. Nothing here includes Qt, a thread library, a
// file API, a device API
// or the module loader.
//
// A call from a stopped scan. A stopped station listens to nothing and owns no
// channel, so a Call there first takes the frequency the radio has confirmed,
// whatever it is: the engine prepares the radio and the receive route as Scan
// does, with that one frequency as the only channel, holds it, and places the
// call. When the exchange is over, however it ended, the station stops again.
// The operator gets the three steps Scan, Hold and Call, and Stop afterwards,
// from the one Call. The frequency need not be in the channel plan. A frequency
// the plan names with TX off, and any frequency while the selected network has
// TX off, is refused.
//
// 5th-grade view: the engine is the person running the radio desk. They look
// at the clock, listen, answer when called, and put the microphone down when
// they are done. The desk is the same wherever it is set up; the radio and
// speaker on it are plugged in by whoever sets up the desk.

#include "modem/m141/modulation/ale_tx_render.hpp"
#include "shared/ale/link_controller.hpp"
#include "shared/ale/link_playback.hpp"
#include "shared/ale/scan_coordinator.hpp"
#include "shared/ale/station_types.hpp"
#include "shared/station/ale_contract.hpp"
#include "shared/station/settings_validator.hpp"

#include "modem/m141/rx/frame_assembler.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace modem_app::station
{

using CoreStatus = ::modem::common::Status;
using CoreCode = ::modem::common::StatusCode;

// What the engine reads of the radio. The host fills it from its radio owner.
enum class RadioPhase : std::uint8_t
{
    no_provider,
    disconnected,
    connecting,
    receive_confirmed,
    preparing_transmit,
    transmit_confirmed,
    unknown,
    stopping,
    cleanup_pending
};

struct RadioView
{
    RadioPhase phase{RadioPhase::no_provider};
    std::optional<std::uint64_t> confirmed_hz{}; // Only the radio's own read-back sets this.
    bool in_flight{};                            // A radio operation has been admitted and not finished.
    bool split_scan{};                           // The radio can park a second VFO for scanning.
};

// One protocol frame the receive route has decoded for the engine.
struct ProtocolFrame
{
    ::modem::m141::Ale2GReceivedFrame frame{};
    std::optional<AleLocalQuality> local_quality{};
};

enum class FramePoll : std::uint8_t
{
    empty, // Nothing is waiting.
    stale, // A frame from a channel that is no longer current; skip it.
    frame, // The frame is filled in.
    lost   // Frames were lost; the engine stops.
};

// The devices and the identity source of one engine. The scan radio, the
// scan capture and the playback port are the services the scan coordinator
// and the playback already use; the rest are the facts and operations the
// station rules need around them. The host calls these only through the
// engine, and only from the engine's owner.
class Environment : public AleScanRadio, public AleScanCapture, public AlePlaybackPort
{
public:
    // A nonzero identity that is never issued twice in the host process.
    [[nodiscard]] virtual std::uint64_t issue_identity() noexcept = 0;

    // The radio can take operations and the output device is present. The scan
    // radio and the playback port both ask this; one answer serves both.
    [[nodiscard]] bool available() const noexcept override = 0;

    // Facts.
    [[nodiscard]] virtual RadioView radio() const noexcept = 0;
    [[nodiscard]] virtual bool output_ready() const noexcept = 0; // Modem audio output is usable for transmit.
    [[nodiscard]] virtual bool live_input_ready() const noexcept = 0;
    [[nodiscard]] virtual bool output_active() const noexcept = 0;  // A transmit stream is open.
    [[nodiscard]] virtual bool waiting_rx() const noexcept = 0;     // Receive is waiting to be readmitted.
    [[nodiscard]] virtual bool receive_fenced() const noexcept = 0; // The receive route is suspended.
    [[nodiscard]] virtual std::uint64_t receive_generation() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t source_gaps() const noexcept = 0;
    // The engine marks the capture source when a scan starts and later asks
    // whether the capture is still the same one in the same format.
    virtual void mark_capture_source() noexcept = 0;
    [[nodiscard]] virtual bool capture_source_matches() const noexcept = 0;

    // Operations. Each returns busy while it is still finishing and is called
    // again on the next step until it succeeds or fails.
    [[nodiscard]] virtual CoreStatus prepare_scan(std::optional<std::uint64_t> park_hz) noexcept = 0;
    [[nodiscard]] virtual CoreStatus end_scan() noexcept = 0;
    [[nodiscard]] virtual CoreStatus retire_tune() noexcept = 0;
    [[nodiscard]] virtual CoreStatus refresh_receive() noexcept = 0;
    [[nodiscard]] virtual CoreStatus service_receive() noexcept = 0;
    virtual void service_playback() noexcept = 0;
    [[nodiscard]] virtual FramePoll poll_frame(ProtocolFrame& frame) noexcept = 0;

protected:
    Environment() noexcept = default;
    ~Environment() = default;
};

enum class StopCause : std::uint8_t
{
    operator_stop,
    host_fault
};

// The operator's actions, in the order the operator screen lists them.
enum class Action : std::uint8_t
{
    configure_channels,
    scan_start,
    scan_hold,
    scan_resume,
    scan_stop,
    arm_transmit,
    disarm_transmit,
    sound_twas,
    sound_tis,
    call,
    unlink,
    call_with_message,
    send_message,
    count
};
inline constexpr std::size_t action_count = static_cast<std::size_t>(Action::count);

enum class CommandStatus : std::uint8_t
{
    ok,
    busy,
    invalid,
    unavailable,
    stale,
    failed
};

struct CommandResult
{
    CommandStatus status{CommandStatus::unavailable};
    Reason detail{};
};

// Whether one action can be taken now and, if not, why. The inhibit is the
// wire's typed reason and is chosen at the same decision that makes the action
// available or not, so no reader derives it from the sentence. It is none
// exactly when the action is available, with one exception: an action whose
// target state already holds (TX already enabled, no scan to stop) is not
// available, has no inhibit and is marked redundant. A host that presents
// repeated actions as harmless can treat a redundant action as available. The
// reason is one sentence with static storage, for an operator to read.
struct ActionView
{
    bool available{};
    Inhibit inhibit{Inhibit::none};
    bool redundant{};
    const char* reason{""};
};

// One decision about one action: clear, or the inhibit and the sentence.
struct Blocker
{
    Inhibit inhibit{Inhibit::none};
    const char* reason{nullptr}; // Null means the action is available.
};

// How the transmit-side cleanup stands: nothing is owed, step() is still
// retrying it, or it failed and waits for an explicit retry (Disable TX again).
enum class CleanupState : std::uint8_t
{
    none,
    retrying,
    failed
};

// How the last whole-station stop stands. A stop that was busy when it was
// asked can still end in failure on a later step, so a host reads this rather
// than inferring success from idle.
enum class StopProgress : std::uint8_t
{
    none,
    pending,
    done,
    failed
};

// How the most recent manual sounding ended.
enum class SoundingResult : std::uint8_t
{
    none,        // None has ended since one began, or none has begun.
    played,      // It was played and the radio unkeyed.
    interrupted, // A Disable TX or a stop cut it short.
    failed       // The transmission or its cleanup failed.
};

// What the engine shows. A host copies it into whatever it presents.
struct EngineView
{
    Token command_scope{};
    std::optional<std::size_t> current_channel{}; // Index into the settings' channels.
    std::optional<std::uint64_t> confirmed_hz{};
    ScanPhase scan{ScanPhase::stopped};
    LinkPhase link{LinkPhase::idle};
    MessagePhase message{MessagePhase::idle};
    bool transmit_armed{};           // The remembered TX permission, not readiness.
    bool transmit_cleanup_pending{}; // Disable TX stays available to retry checked cleanup.
    CleanupState transmit_cleanup{};
    StopProgress stop{};
    SoundingResult sounding_result{};
    bool receive_pending{};      // Receive is queued to resume and has not been readmitted.
    bool sounding{};             // A manual sounding is being played.
    std::uint64_t exchange_id{}; // The directed exchange in progress, or zero.
    Address peer{};
    std::optional<PeerLqa> peer_lqa{};
    Reason detail{};
    std::array<ActionView, action_count> actions{};
};

enum class ExchangeOutcome : std::uint8_t
{
    request_sent,
    linked,
    peer_report_received,
    no_response,
    cancelled,
    failed,
    unlinked
};

// Why a directed exchange ended, as the engine decided it. It is none for a
// fact that is not an ending. Hosts map this, never the detail sentence, to what
// they record.
enum class ExchangeEnd : std::uint8_t
{
    none,
    response_timeout,
    acknowledgment_timeout,
    hard_failure,
    operator_stop,
    station_fault,
    unlinked,    // This station unlinked.
    peer_closed, // The link ended and this station had not asked it to.
    ended_early, // The exchange ended before a link was up.
    inactivity   // The link carried no ALE traffic for the inactivity timeout and this station left it. Nothing was sent.
};

// One fact about one directed exchange, captured when it happened. The
// station's own address, the confirmed frequency and the local BER code are
// those of that moment, never rebuilt from a later view.
struct ExchangeNotice
{
    std::uint64_t exchange_id{};
    ExchangeOutcome outcome{ExchangeOutcome::request_sent};
    ExchangeEnd end{ExchangeEnd::none};
    // The link phases before and after this fact, as the station held them.
    LinkPhase old_phase{LinkPhase::idle};
    LinkPhase new_phase{LinkPhase::idle};
    bool local_origin{}; // True when this station called.
    bool lqa_requested{};
    Address own{};
    Name peer{};
    std::optional<std::uint64_t> confirmed_hz{};
    std::optional<std::uint8_t> local_ber_code{};
    std::optional<PeerLqa> peer_lqa{};
    Reason detail{};
};

class ExchangeObserver
{
public:
    // Called on the engine's owner, in the order the facts happen. It must
    // not call back into the engine.
    virtual void on_exchange(const ExchangeNotice& notice) noexcept = 0;

protected:
    ExchangeObserver() noexcept = default;
    ~ExchangeObserver() = default;
};

class Engine final
{
public:
    // The environment, the clock and the transmit storage outlive the engine.
    Engine(Environment& environment, const AleReceiveClock& clock, ::modem::m141::AleTxStorage transmit_storage) noexcept;
    ~Engine() noexcept = default;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    void set_observer(ExchangeObserver* observer) noexcept { mObserver = observer; }
    // The next exchange identity. Hosts that keep older exchanges set it above
    // every identity they have kept so identities never collide.
    void set_next_exchange_id(std::uint64_t next) noexcept { mNextExchangeId = next; }

    // Identity and permissions. Accepted changes also update settings() readback.
    // Identity changes require an idle station and a valid ALE address.
    void set_identity(std::string_view own_address) noexcept;
    [[nodiscard]] std::string_view own_address() const noexcept { return mAddress.view(); }
    // Automatic replies need this preference AND global TX permission and
    // operational readiness. Changing it does not alter an established exchange.
    void set_answer_preference(bool enabled) noexcept;
    // Scalar user permission. Disabling retains checked cleanup even if enabled again.
    void set_transmit_permission(bool enabled) noexcept;

    // Settings. validate() judges a record without any effect. While idle, apply()
    // activates the complete record: plan, own address, TX and answer preferences.
    // A busy station takes only a record that differs from the active one in the TX
    // and answer preferences and the two durations, which it reads when it acts.
    // Invalid/busy records change none of them. settings() is the active readback;
    // initial readback has an incomplete plan and enabled TX/answer preferences.
    [[nodiscard]] SettingsCheck validate(const Settings& settings) const noexcept { return validate_settings(settings); }
    [[nodiscard]] CommandResult apply(const Settings& settings) noexcept;
    [[nodiscard]] const Settings& settings() const noexcept { return mPlan; }
    // The sentence the operator sees as the station's current detail, for a
    // host that has just done something the station would otherwise not say.
    void set_note(std::string_view text) noexcept { set_detail(text); }

    [[nodiscard]] CommandResult perform(Action action, std::uint64_t scope, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t sounding_duration_s,
                                        std::uint32_t call_scan_duration_s) noexcept;
    void step() noexcept;
    // Retires every station activity with checked cleanup. Busy means the
    // cleanup is not finished; call again or let step() continue it.
    [[nodiscard]] CommandStatus stop(StopCause cause) noexcept;

    [[nodiscard]] bool idle() const noexcept;
    [[nodiscard]] EngineView view() const noexcept;
    [[nodiscard]] std::uint64_t session() const noexcept { return mSession; }

private:
    [[nodiscard]] bool scalar_change_only(const Settings& settings) const noexcept;
    [[nodiscard]] const Group* selected_group() const noexcept;
    [[nodiscard]] std::optional<std::size_t> channel_index() const noexcept;
    void inhibit_transmit() noexcept;
    [[nodiscard]] CoreStatus finish_transmit_stop() noexcept;
    void synchronize_link() noexcept;
    void remember(CoreStatus value) noexcept;
    void set_detail(std::string_view text) noexcept;
    void append_detail(std::string_view text) noexcept;
    void emit_exchange(ExchangeOutcome outcome, ExchangeEnd end, ::modem::m141::Ale2GLinkState previous, const AleLinkSnapshot& now_link, std::string_view detail) noexcept;
    void observe_exchange(::modem::m141::Ale2GLinkState previous, CoreStatus value) noexcept;
    void remember_link(CoreStatus value, ::modem::m141::Ale2GLinkState previous = ::modem::m141::Ale2GLinkState::idle) noexcept;
    [[nodiscard]] bool can_recover_capture_gap() const noexcept;
    [[nodiscard]] CommandStatus retire() noexcept;
    [[nodiscard]] CommandStatus note_stop(CommandStatus status) noexcept;
    void interrupt_sounding() noexcept;
    [[nodiscard]] CoreStatus begin_scan() noexcept;
    [[nodiscard]] CoreStatus begin_sounding(Action action, std::uint32_t duration_s) noexcept;
    [[nodiscard]] Blocker scan_start_blocker(bool stopped) const noexcept;
    [[nodiscard]] Blocker radio_receive_blocker(const RadioView& radio, const char* cleanup_text) const noexcept;
    [[nodiscard]] Blocker direct_call_blocker() const noexcept;
    [[nodiscard]] bool direct_tx_permitted(std::uint64_t frequency_hz) const noexcept;
    [[nodiscard]] bool direct_channel_confirmed() const noexcept;
    [[nodiscard]] Inhibit channel_inhibit(const AleLinkSnapshot& linked) const noexcept;
    [[nodiscard]] Inhibit call_inhibit(const AleLinkSnapshot& linked, bool held, bool no_exchange) const noexcept;
    [[nodiscard]] Inhibit linked_inhibit(const AleLinkSnapshot& linked, bool not_transmitting, bool needs_channel) const noexcept;
    void open_call_exchange(Action action, std::string_view peer, bool request_lqa) noexcept;
    [[nodiscard]] CoreStatus place_call(Action action, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t call_scan_duration_s) noexcept;
    [[nodiscard]] CoreStatus begin_call(Action action, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t call_scan_duration_s) noexcept;
    [[nodiscard]] CoreStatus begin_direct_call(Action action, std::string_view peer, bool request_lqa, std::string_view message, std::uint32_t call_scan_duration_s) noexcept;
    [[nodiscard]] bool expire_direct_call() noexcept;
    [[nodiscard]] bool pump_direct_call() noexcept;
    void fail_direct_call(const char* text) noexcept;
    [[nodiscard]] bool pump_cleanup() noexcept;
    [[nodiscard]] bool pump_scan_preparation() noexcept;
    [[nodiscard]] bool pump_capture_health() noexcept;
    [[nodiscard]] bool pump_frames() noexcept;
    void pump_auto_unlink() noexcept;
    void pump_idle_scan() noexcept;
    [[nodiscard]] std::uint32_t time_ms() const noexcept;
    [[nodiscard]] static CommandStatus command_status(const CoreStatus& value) noexcept;
    [[nodiscard]] static CoreStatus core_status(CommandStatus value, const char* message) noexcept;

    Environment& mEnvironment;
    const AleReceiveClock& mClock;
    AleScanCoordinator mScan;
    AleLinkPlayback mPlayback;
    AleLinkController mLink;
    ExchangeObserver* mObserver{};

    Settings mPlan{};
    Address mAddress{};
    Reason mDetail{};
    Token mScope{};
    const Token mSession;

    std::uint64_t mNextExchangeId{1U};
    std::uint64_t mOpenExchangeId{};
    bool mOpenLocalOrigin{};
    bool mOpenLqaRequested{};
    bool mOpenPeerReportSeen{}; // The open exchange delivered a peer's directed report.
    // The explicit retirement cause: an operator Stop/Disarm/Close and a host
    // fault retire the same way but mean different outcomes.
    std::optional<StopCause> mOpenRetireCause{};
    Reason mOpenExchangeFailure{};
    bool mOpenUnlinkRequested{};
    Name mPendingCallPeer{};
    std::uint64_t mSeenPeerReportRevision{};
    std::uint64_t mSourceGaps{};
    std::optional<AleLinkTransmissionToken> mSounding{};
    SoundingResult mSoundingResult{};
    StopProgress mStopProgress{};
    bool mArmed{true}; // User permission; faults never overwrite the persisted selection.
    bool mTxInhibited{};
    std::uint64_t mInhibitedRxGeneration{};
    bool mTxStopPending{};
    bool mTxCleanupRetry{};
    bool mTxReadmissionStarted{};
    bool mTxResumeScan{};
    // The persisted automatic-answer preference. Default ON keeps the
    // eligible-reply behavior every existing profile has; it only ever GATES
    // the one enable below. The disable paths ignore it, so the global
    // disarm and every failure path dominate as before.
    bool mAnswerPreference{true};
    bool mResumeAfterExchange{};
    // A directed LQA call ends its own link (pump_auto_unlink): the link is
    // up and its termination is owed, since when, and whether the termination
    // now on the air is that one.
    bool mAutoUnlinkDue{};
    std::uint32_t mAutoUnlinkSinceMs{};
    bool mAutoUnlinking{};
    bool mStopping{};
    bool mPollCleanup{};
    bool mPreparingScan{};
    bool mScanReceiveFenced{};
    bool mScanRadioOwned{};

    // A call asked for on a stopped scan, from the Call command until the
    // station has stopped again. Until started, the engine is still taking the
    // radio's frequency and the link has not been given the call.
    struct DirectCall
    {
        Action action{Action::call};
        bool request_lqa{};
        std::uint32_t call_scan_s{};
        std::uint64_t frequency_hz{};
        std::uint32_t asked_ms{};
        bool started{};
    };
    std::optional<DirectCall> mDirectCall{};
    AmdText mDirectMessage{};
};

} // namespace modem_app::station
