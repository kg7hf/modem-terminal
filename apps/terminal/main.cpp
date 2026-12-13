/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "terminal_window.hpp"

#include <QApplication>
#include <QString>

#if defined(MODEM_TERMINAL_OPERATOR)
#include "modem_backend_store.hpp"
#include "operator_controller.hpp"

#include <QFile>
#include <QStandardPaths>

#include <utility>
#endif

#if defined(MODEM_TERMINAL_OPERATOR)
namespace
{

std::filesystem::path native_path(const QString& path)
{
#if defined(_WIN32)
    return path.toStdWString();
#else
    return QFile::encodeName(path).toStdString();
#endif
}

} // namespace
#endif

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Modem Terminal"));

#if defined(MODEM_TERMINAL_OPERATOR)
    const auto package = native_path(QApplication::applicationDirPath());
    const auto config = native_path(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation));
    modem_app::terminal::OperatorProviders providers{.audio = package / TERMINAL_FILE_AUDIO_LIBRARY,
                                                   .ale = package / TERMINAL_ALE_LIBRARY,
                                                   .recording = package / TERMINAL_RECORDING_LIBRARY,
                                                   .logging = package / TERMINAL_LOGGING_LIBRARY,
                                                   .recordings_directory = package / "Recordings",
                                                   .reception_logs_directory = package / "Logs"};
    providers.station_module = package / TERMINAL_ALE_LOCAL_LIBRARY;
#if defined(TERMINAL_ALE_REMOTE_LIBRARY)
    providers.station_module_remote = package / TERMINAL_ALE_REMOTE_LIBRARY;
#endif
#if defined(TERMINAL_NATIVE_AUDIO_LIBRARY)
    providers.native_audio = package / TERMINAL_NATIVE_AUDIO_LIBRARY;
#endif
#if defined(TERMINAL_ICOM_RADIO_LIBRARY)
    providers.radio = package / TERMINAL_ICOM_RADIO_LIBRARY;
#endif
#if defined(TERMINAL_NETWORK_LIBRARY)
    providers.network = package / TERMINAL_NETWORK_LIBRARY;
#endif
    if (!config.empty())
    {
        providers.audio_settings = config / "audio-v1.conf";
        providers.station_plan = config / "ale-channel-plan.conf";
        providers.station_settings = config / "ale-station.conf";
        providers.radio_settings = config / "radio-v1.conf";
        providers.contact_directory = config / "ale-contacts.conf";
        providers.amd_presets = config / "ale-amd-presets.conf";
        providers.logging_settings = config / "logging-v1.conf";
        providers.reporting_settings = config / "reporting-v1.conf";
        providers.answer_policy = config / "answer-policy-v1.conf";
        providers.tx_permission = config / "tx-permission-v1.conf";
        providers.recording_settings = config / "recording-v1.conf";
        providers.exchange_history = config / "ale-exchange-history.conf";
        providers.station_installation = config / "ale-installation-id.txt";
        providers.station_record = config / "ale-station-settings-v1.conf";
        providers.modem_backend = config / "modem-backend-v1.conf";
    }
    // Where the station runs for THIS run is read once, here. A missing or damaged file
    // means the station on this PC; the embedded modem is used only when it was chosen,
    // the package ships its provider, and the file is valid.
    {
        providers.modem_backend_loaded = modem_app::terminal::load_modem_backend(providers.modem_backend);
        const auto& chosen = *providers.modem_backend_loaded;
        providers.embedded_modem = chosen.error.empty() && chosen.settings.backend == modem_app::terminal::ModemBackend::embedded && !providers.station_module_remote.empty();
    }
    modem_app::terminal::OperatorController controller(std::move(providers));
    modem_app::TerminalWindow window(controller);
    window.show();
    return app.exec();
#else
    modem_app::TerminalWindow window;
    window.show();
    return app.exec();
#endif
}
