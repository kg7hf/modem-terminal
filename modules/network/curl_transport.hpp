/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "http_client_module.hpp"

namespace modem_modules
{

// libcurl's multi interface on Linux and macOS: one easy handle per POST,
// driven by the calling worker with bounded polling so cancel and the
// deadline are checked while it waits. Requires a libcurl built with SSL and
// asynchronous DNS; the system CA store verifies servers. Once it has used
// libcurl, the network module stays loaded until the process exits (its
// resolver threads may outlive cleanup): it can be stopped and released, not
// unloaded.
class CurlTransport final : public HttpTransport
{
public:
    [[nodiscard]] modem_app::terminal::ModuleStatus check_url(const char* url) noexcept override;
    [[nodiscard]] modem_app::terminal::HttpCompletion perform(const modem_app::terminal::HttpPostRequest& request, const HttpCancelToken& cancel) noexcept override;
};

} // namespace modem_modules
