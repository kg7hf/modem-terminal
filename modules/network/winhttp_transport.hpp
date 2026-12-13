/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "http_client_module.hpp"

namespace modem_modules
{

// WinHTTP, the Windows SDK's HTTP client, in asynchronous mode. One session,
// connection and request per POST, all owned by the calling worker.
class WinHttpTransport final : public HttpTransport
{
public:
    [[nodiscard]] modem_app::terminal::ModuleStatus check_url(const char* url) noexcept override;
    [[nodiscard]] modem_app::terminal::HttpCompletion perform(const modem_app::terminal::HttpPostRequest& request, const HttpCancelToken& cancel) noexcept override;
};

} // namespace modem_modules
