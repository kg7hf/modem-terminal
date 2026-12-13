/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "replay_session.hpp"

#include <algorithm>
#include <charconv>
#include <cinttypes>
#include <cstdio>
#include <string>

namespace modem_app::terminal
{
namespace
{
struct ExpectedCall
{
    std::string origin;
    std::string destination;
};

template <std::size_t N> std::string_view text(const std::array<char, N>& value) noexcept
{
    return {value.begin(), std::ranges::find(value, '\0')};
}

void print_json_string(std::string_view value) noexcept
{
    std::fputc('"', stdout);
    for (const auto character : value)
    {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < ' ')
        {
            std::printf("\\u%04x", static_cast<unsigned int>(byte));
            continue;
        }
        if (byte == '"' || byte == '\\')
        {
            std::fputc('\\', stdout);
        }
        std::fputc(byte, stdout);
    }
    std::fputc('"', stdout);
}

const char* observation_name(AleRxObservationKind kind) noexcept
{
    switch (kind)
    {
    case AleRxObservationKind::sounding:
        return "sounding";
    case AleRxObservationKind::call:
        return "call";
    case AleRxObservationKind::partial_frame:
        return "partial_frame";
    case AleRxObservationKind::discontinuity:
        return "discontinuity";
    }
    return "unknown";
}

void print_commands(const AleReceivedFrameDetails& frame) noexcept
{
    std::fputs(",\"commands\":[", stdout);
    for (std::size_t index = 0U; index < frame.command_count; ++index)
    {
        const auto& command = frame.commands[index];
        const char* kind = command.kind == AleCommandKind::amd ? "amd" : command.kind == AleCommandKind::lqa ? "lqa" : "unknown";
        std::printf("%s{\"kind\":\"%s\",\"word\":%" PRIu32 ",\"valid\":%s", index == 0U ? "" : ",", kind, command.raw_word, command.valid ? "true" : "false");
        if (command.kind == AleCommandKind::amd)
        {
            std::fputs(",\"text\":", stdout);
            print_json_string(text(command.text));
        }
        if (const auto& peer = command.peer_lqa)
        {
            std::printf(",\"report_requested\":%s", peer->report_requested ? "true" : "false");
            if (peer->ber_code)
            {
                std::printf(",\"ber_code\":%" PRIu32, *peer->ber_code);
            }
            if (peer->sinad_db)
            {
                std::printf(",\"sinad_db\":%" PRIu32, *peer->sinad_db);
            }
            if (peer->multipath_ms)
            {
                std::printf(",\"multipath_ms\":%" PRIu32, *peer->multipath_ms);
            }
        }
        std::fputc('}', stdout);
    }
    std::fputc(']', stdout);
}

void print_observation(const AleRxObservation& observation) noexcept
{
    std::printf("{\"event\":\"%s\",\"session\":%" PRIu64 ",\"generation\":%" PRIu64 ",\"sequence\":%" PRIu64 ",\"segment\":%" PRIu64 ",\"sample\":%" PRIu64 ",\"source\":\"replay\",\"origin\":",
                observation_name(observation.kind), observation.session.session, observation.session.generation, observation.sequence, observation.segment, observation.sample_index);
    print_json_string(text(observation.origin_address));
    std::fputs(",\"destination\":", stdout);
    print_json_string(text(observation.destination_address));
    std::fputs(",\"input\":", stdout);
    print_json_string(text(observation.input_identity));
    if (observation.declared_frequency_hz)
    {
        std::printf(",\"declared_frequency_hz\":%" PRIu64, *observation.declared_frequency_hz);
    }
    if (observation.frame)
    {
        print_commands(*observation.frame);
        if (const auto& quality = observation.frame->local_quality)
        {
            std::printf(",\"quality\":{\"mean_vote_disagreements\":%zu,\"word_count\":%zu}", quality->mean_vote_disagreements, quality->word_count);
        }
    }
    std::fputs("}\n", stdout);
}

ModuleStatus checked_stop(ReplaySession& replay) noexcept
{
    const auto stopped = replay.stop();
    return stopped == ModuleStatus::ok ? stopped : replay.stop();
}

int replay_failure(ReplaySession& replay, ModuleStatus status) noexcept
{
    const auto diagnostic = replay.diagnostics();
    std::fprintf(stderr, "Replay failed during %s (status %" PRIu32 ")\n", replay.stage().data(), static_cast<std::uint32_t>(status));
    if (diagnostic.native_load_error[0] != '\0')
    {
        std::fprintf(stderr, "%s\n", diagnostic.native_load_error.data());
    }
    if (diagnostic.last.text[0] != '\0')
    {
        std::fprintf(stderr, "%s\n", diagnostic.last.text.data());
    }
    if (const auto stopped = checked_stop(replay); stopped != ModuleStatus::ok)
    {
        std::fprintf(stderr, "Replay provider cleanup failed (status %" PRIu32 ")\n", static_cast<std::uint32_t>(stopped));
    }
    return 1;
}

int run_replay(const ReplayPaths& paths, const AleRxProfile& profile, const std::optional<ExpectedCall>& expected) noexcept
{
    const auto audio = replay_path_utf8(paths.audio_module);
    const auto ale = replay_path_utf8(paths.ale_module);
    if (!audio || !ale)
    {
        std::fputs("Invalid provider pathname\n", stderr);
        return 2;
    }
    ModuleRegistry registry;
    ReplaySession replay{registry};
    const auto session = replay.start(paths, profile);
    if (!session)
    {
        return replay_failure(replay, session.error());
    }
    std::fprintf(stderr, "Loaded terminal.audio.file from %s\nLoaded terminal.waveform.ale from %s\n", audio->c_str(), ale->c_str());

    std::uint64_t calls{};
    bool matched_call{};
    for (;;)
    {
        const auto step = replay.step(*session);
        if (!step)
        {
            return replay_failure(replay, step.error());
        }
        for (;;)
        {
            const auto observation = replay.poll(*session);
            if (!observation)
            {
                return replay_failure(replay, observation.error());
            }
            if (!*observation)
            {
                break;
            }
            const auto& event = **observation;
            print_observation(event);
            if (event.kind == AleRxObservationKind::call)
            {
                ++calls;
                matched_call = expected && expected->origin == text(event.origin_address) && expected->destination == text(event.destination_address);
            }
        }
        if (*step == ReplayStep::eof)
        {
            break;
        }
    }

    const auto progress = replay.progress(*session);
    if (!progress)
    {
        return replay_failure(replay, progress.error());
    }
    const auto stopped = checked_stop(replay);
    if (stopped != ModuleStatus::ok)
    {
        std::fprintf(stderr, "Replay provider cleanup failed (status %" PRIu32 ")\n", static_cast<std::uint32_t>(stopped));
        return 1;
    }
    const bool complete = progress->phase == AleRxPhase::eof && progress->processed_frames != 0U && progress->dropped_observations == 0U;
    const bool match = complete && calls == 1U && matched_call;
    std::printf("{\"event\":\"outcome\",\"result\":\"%s\",\"samples\":%" PRIu64 ",\"dropped\":%" PRIu64, complete ? "eof" : "failed", progress->processed_frames, progress->dropped_observations);
    if (expected)
    {
        std::printf(",\"comparison\":\"%s\"", match ? "match" : "mismatch");
    }
    std::fputs("}\n", stdout);
    return std::fflush(stdout) == 0 && complete && (!expected || match) ? 0 : 1;
}

template <typename Char> std::string ascii(const Char* input)
{
    std::string output;
    for (const auto value : std::basic_string_view<Char>{input})
    {
        if (static_cast<std::uint32_t>(value) > 127U || output.size() == 20U)
        {
            return {};
        }
        output.push_back(static_cast<char>(value));
    }
    return output;
}

bool address_shape(std::string_view value) noexcept
{
    return !value.empty() && value.size() < AleRxObservation{}.own_address.size();
}

int usage() noexcept
{
    std::fputs("usage: modem_terminal_replay <package-dir> <mono-48k-pcm16.wav> <own-address> [declared-hz] [--expect-call origin destination]\n", stderr);
    return 2;
}

template <typename Char> int replay_main(int argc, Char* argv[])
{
    if (argc < 4 || argc > 8)
    {
        return usage();
    }
    std::error_code error;
    const auto package = std::filesystem::absolute(std::filesystem::path{argv[1]}, error);
    if (error)
    {
        std::fputs("Cannot resolve provider package directory\n", stderr);
        return 2;
    }
    const auto wav = std::filesystem::absolute(std::filesystem::path{argv[2]}, error);
    if (error)
    {
        std::fputs("Cannot resolve WAV path\n", stderr);
        return 2;
    }
    const ReplayPaths paths{package / TERMINAL_FILE_AUDIO_LIBRARY, package / TERMINAL_ALE_LIBRARY, wav};
    const auto address = ascii(argv[3]);
    const auto identity = replay_path_utf8(wav.filename());
    if (!identity)
    {
        std::fputs("Invalid WAV pathname\n", stderr);
        return 2;
    }
    if (!address_shape(address) || identity->size() >= AleRxObservation{}.input_identity.size())
    {
        return usage();
    }

    AleRxProfile profile{address, *identity, "recording"};
    int next = 4;
    if (next < argc && ascii(argv[next]) != "--expect-call")
    {
        const auto argument = ascii(argv[next++]);
        std::uint64_t frequency{};
        const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), frequency);
        if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size() || frequency == 0U)
        {
            return usage();
        }
        profile.declared_frequency_hz = frequency;
    }
    std::optional<ExpectedCall> expected;
    if (next < argc)
    {
        if (argc - next != 3 || ascii(argv[next]) != "--expect-call")
        {
            return usage();
        }
        expected.emplace(ExpectedCall{ascii(argv[next + 1]), ascii(argv[next + 2])});
        if (!address_shape(expected->origin) || !address_shape(expected->destination))
        {
            return usage();
        }
    }
    return run_replay(paths, profile, expected);
}
} // namespace
} // namespace modem_app::terminal

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[])
#else
int main(int argc, char* argv[])
#endif
{
    return modem_app::terminal::replay_main(argc, argv);
}
