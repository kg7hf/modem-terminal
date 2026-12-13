/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reception_intake.hpp"

#include "framework/identity.hpp"

namespace modem_app::terminal
{

// The PC's stamp for the modem input an event names. One input keeps one stamp
// for as long as events name it; another device, boot or input gets another.
// An event that names no input (epoch 0) gets none: it stays unidentified, and
// nothing downstream takes it for a live source.
SessionStamp ReceptionIntake::embedded_stamp(const station::EventMeta& meta, const station::DeviceId& device)
{
    if (meta.input_epoch == 0U)
    {
        return SessionStamp{0U, 1U};
    }
    if (!mEmbeddedInput || !(mEmbeddedInput->device == device) || mEmbeddedInput->boot != meta.boot || mEmbeddedInput->input_epoch != meta.input_epoch)
    {
        mEmbeddedInput = EmbeddedInput{device, meta.boot, meta.input_epoch, SessionStamp{detail::issue_identity(), 1U}};
    }
    return mEmbeddedInput->stamp;
}

std::optional<AdaptedStationReception> ReceptionIntake::admit(const station::StationEvent& event, const ExchangeEventContext& context, std::string_view input_identity, bool embedded,
                                                              std::int64_t receipt_utc_ms)
{
    if (event.meta.boot == mLastBoot && event.meta.sequence <= mLastSequence)
    {
        return std::nullopt;
    }
    mLastBoot = event.meta.boot;
    mLastSequence = event.meta.sequence;
    std::optional<std::int64_t> receipt;
    if (event.delivery == station::EventDelivery::live && event.meta.source == station::Source::live && !event.meta.utc)
    {
        receipt = receipt_utc_ms;
    }
    ReceptionEventContext reception{input_identity};
    if (embedded)
    {
        reception.session = embedded_stamp(event.meta, context.device);
    }
    return reception_event_from(event, context, reception, ++mPublication, receipt);
}

} // namespace modem_app::terminal
