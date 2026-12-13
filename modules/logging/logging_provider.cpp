/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "logging_module.hpp"

#include "shared/logging/diagnostic_file_writer.hpp"

#include <new>

namespace modem_modules
{
namespace
{

// The production sink: the shared writer, so the provider's file holds the
// same JSON lines and rotation as the legacy collector, created new each time.
class WriterSink final : public LogFileSink
{
public:
    [[nodiscard]] ::modem::common::Status open_new(const char* absolute_utf8_path) noexcept override { return mWriter.open_new(absolute_utf8_path); }
    [[nodiscard]] ::modem::common::Status write(const ::modem::common::DiagnosticRecord& record) noexcept override { return mWriter.write(record); }
    [[nodiscard]] ::modem::common::Status close() noexcept override { return mWriter.close(); }

private:
    modem_app::DiagnosticFileWriter mWriter{};
};

// The sink lives in a base constructed before, and destroyed after, the module.
struct SinkHolder
{
    WriterSink sink{};
};

class FileLoggingModule final : private SinkHolder, public LoggingModule
{
public:
    FileLoggingModule() noexcept : LoggingModule{sink} {}
};

} // namespace
} // namespace modem_modules

// The coordinated factory is the sole export. Load and the factory are inert:
// no thread runs and no file exists before Start and an explicit set_file.
extern "C" MODEM_TERMINAL_MODULE_EXPORT modem_app::terminal::Module* MODEM_TERMINAL_MODULE_FACTORY(const modem_app::terminal::ModuleCreateContext& context) noexcept
{
    const auto& stamp = context.session;
    if (stamp.session == 0U || stamp.generation == 0U)
    {
        return nullptr;
    }
    return new (std::nothrow) modem_modules::FileLoggingModule{};
}
