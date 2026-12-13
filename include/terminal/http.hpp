/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace modem_app::terminal
{

// The bounds every request is checked against before it is admitted.
inline constexpr std::size_t http_url_bytes = 512U;
inline constexpr std::size_t http_content_type_bytes = 128U;
inline constexpr std::size_t http_body_bytes = 2048U;
inline constexpr std::size_t http_diagnostic_bytes = 128U;
inline constexpr std::uint32_t http_default_connect_timeout_ms = 5000U;
inline constexpr std::uint32_t http_default_total_timeout_ms = 15000U;
inline constexpr std::uint32_t http_maximum_total_timeout_ms = 30000U;

// One POST, copied in full when it is admitted. The URL and content type are
// NUL-terminated within their arrays; the body is exactly body_size bytes.
// The URL is https://, or http:// to a literal loopback address only (for local
// proof); it carries no user information and no fragment. Neither text field
// may hold a control character, so no header can be injected. Timeouts are
// positive, connect <= total, and total <= 30000 ms.
struct HttpPostRequest
{
    std::array<char, http_url_bytes> url{};
    std::array<char, http_content_type_bytes> content_type{};
    std::array<std::byte, http_body_bytes> body{};
    std::size_t body_size{};
    std::uint32_t connect_timeout_ms{http_default_connect_timeout_ms};
    std::uint32_t total_timeout_ms{http_default_total_timeout_ms};
};

// Issued by the provider: nonzero and increasing, never reused.
struct HttpTicket
{
    std::uint64_t value{};
    friend constexpr bool operator==(HttpTicket, HttpTicket) noexcept = default;
};

// What is known about one request. A response proves only that a server
// answered: for a reporting portal it is not proof the report was published.
enum class HttpOutcome : std::uint8_t
{
    // A server answered; http_status holds its status code.
    http_response,
    // Nothing was sent: an address, connection or TLS failure before the
    // request went out.
    not_sent,
    // Cancelled or stopped before anything was sent.
    cancelled_before_send,
    // Sending may have begun and no response arrived: a timeout, a cancel or
    // a failure after that point. The server may or may not have acted on it.
    unknown
};

struct HttpCompletion
{
    HttpTicket ticket{};
    HttpOutcome outcome{HttpOutcome::not_sent};
    std::optional<std::uint16_t> http_status{};
    // Why it ended this way, as plain text. Never response content.
    std::array<char, http_diagnostic_bytes> diagnostic{};
};

enum class HttpClientState : std::uint8_t
{
    // No request: submit is admitted.
    idle,
    // One request is in progress.
    pending,
    // Its completion waits to be polled; submit is busy until then.
    completion_ready,
    // Stop was requested; any pending request is being cancelled.
    stopping,
    // The worker has ended. A final completion may still wait to be polled.
    stopped
};

struct HttpClientSnapshot
{
    HttpClientState state{HttpClientState::idle};
    // The request in progress or awaiting its poll.
    std::optional<HttpTicket> outstanding{};
    // The last request's diagnostic when it did not end in a response.
    std::array<char, http_diagnostic_bytes> diagnostic{};
    std::uint64_t submitted{};
    std::uint64_t completed{};
    bool admitting{};
};

// One HTTP POST at a time. Loading or starting the provider connects nowhere;
// its own worker does every network operation, and no call here waits on the
// network. No request is ever retried, redirected or repeated: a host that
// wants another attempt must submit it explicitly.
class HttpClient
{
public:
    // Admits one request, including its unread completion: busy while either
    // exists, with nothing changed and nothing sent. invalid for a request
    // outside the bounds above. unavailable before Start or after Stop.
    [[nodiscard]] virtual ModuleResult<HttpTicket> submit(const HttpPostRequest& request) noexcept = 0;
    // Copies and consumes the one terminal result; empty while none is ready.
    // Every admitted request produces exactly one.
    [[nodiscard]] virtual ModuleResult<std::optional<HttpCompletion>> poll() noexcept = 0;
    // Asks for the request to stop. Its result says only whether the ticket
    // was current, not what reached the server; the completion says that.
    // A stale ticket changes nothing.
    [[nodiscard]] virtual ModuleStatus cancel(HttpTicket ticket) noexcept = 0;
    [[nodiscard]] virtual HttpClientSnapshot snapshot() const noexcept = 0;

protected:
    ~HttpClient() = default;
};

} // namespace modem_app::terminal
