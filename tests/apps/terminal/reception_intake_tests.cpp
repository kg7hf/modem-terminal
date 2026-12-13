/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The reception intake: one row per Reception event, and a session stamp this
// PC issued on every row. The cases here guard one fault: a modem counts its
// inputs itself, and that number was used as the row's session stamp, where it
// could equal the stamp of the saved receptions restored at start. A new
// reception was then shown as "Saved".
#include "framework/identity.hpp"
#include "operator_contract.hpp"
#include "reception_intake.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string_view>

namespace modem_test
{
namespace
{

using namespace modem_app::terminal;
namespace station = modem_app::station;

constexpr std::int64_t pc_utc_ms = 1'800'000'000'123;

ExchangeEventContext modem_context(std::uint8_t device = 0xA1U)
{
    ExchangeEventContext value{};
    REQUIRE(value.device.push_back(device));
    value.session = {detail::issue_identity(), 1U};
    value.exchange_id_base = 1'000U;
    return value;
}

// A sounding as a modem publishes it: its own boot, sequence and input number.
station::StationEvent sounding_event(std::uint64_t boot, std::uint64_t sequence, std::uint64_t input_epoch, station::EventDelivery delivery = station::EventDelivery::live)
{
    station::StationEvent event{};
    event.meta.kind = station::EventKind::reception;
    event.meta.boot = boot;
    event.meta.sequence = sequence;
    event.meta.input_epoch = input_epoch;
    event.meta.source = station::Source::live;
    event.meta.utc = station::UtcTime{1'795'541'000'123, station::UtcSource::synchronized_external, 3U, 8U};
    event.delivery = delivery;
    station::Reception reception{};
    reception.observation_kind = station::ObservationKind::sounding;
    REQUIRE(reception.own.assign("KG7HF"));
    REQUIRE(reception.origin.assign("VE3WHZ"));
    reception.confirmed_hz = 14'109'000U;
    reception.flags = 0x03U;
    event.body = reception;
    return event;
}

// The saved receptions restored at start, as OperatorController restores them:
// one stamp this PC issues for the restore, on every restored row.
struct Restored
{
    SessionStamp stamp{detail::issue_identity(), 1U};
    OperatorSnapshot view{};

    Restored()
    {
        view.restored_activity_session = stamp;
        view.restored_activity_count = 2U;
    }

    [[nodiscard]] AleRxObservation row(std::uint64_t sequence) const
    {
        AleRxObservation observation{};
        observation.session = stamp;
        observation.sequence = sequence;
        return observation;
    }
};

TEST_CASE("A modem's input number that equals the restored receptions' stamp does not make a new reception Saved", "[remote-serial][reception-intake]")
{
    const Restored restored;
    const auto context = modem_context();
    // The modem's own input count happens to be the very number this PC gave the restore.
    const std::uint64_t colliding_epoch = restored.stamp.session;

    // The fault, as it was: the modem's number taken as the stamp. This is what a
    // station on this PC does rightly (its input_epoch IS a PC stamp), and what
    // an embedded reception must not do.
    const auto aliased = reception_event_from(sounding_event(17U, 30U, colliding_epoch), context, ReceptionEventContext{"Modem"}, 1U, std::nullopt);
    REQUIRE(aliased.has_value());
    REQUIRE(restored.view.is_saved_reception(aliased->observation)); // a new reception, shown as Saved

    ReceptionIntake intake;
    const auto fresh = intake.admit(sounding_event(17U, 30U, colliding_epoch), context, "Modem", true, pc_utc_ms);
    REQUIRE(fresh.has_value());
    CHECK_FALSE(restored.view.is_saved_reception(fresh->observation));
    CHECK(fresh->observation.session.session != colliding_epoch);
    CHECK(fresh->observation.session.session != 0U);
    CHECK(fresh->observation.session.generation == 1U);
    // The modem's own number is still on the event: provenance kept, not aliased.
    CHECK(fresh->meta.input_epoch == colliding_epoch);
    CHECK(fresh->identity.boot == 17U);
    CHECK(fresh->identity.sequence == 30U);

    // The restored rows are still Saved, and their count is theirs alone.
    CHECK(restored.view.is_saved_reception(restored.row(1U)));
    CHECK(restored.view.is_saved_reception(restored.row(2U)));
    CHECK(restored.view.restored_activity_count == 2U);

    // The activity list selects a row by (session, sequence). The first new
    // reception has the PC sequence 1, as the first restored row has: with the
    // stamps apart, the two rows are two keys.
    CHECK(fresh->observation.sequence == 1U);
    CHECK_FALSE(fresh->observation.session == restored.row(1U).session);
}

TEST_CASE("Every modem input number near the PC's own stamps stays apart from them", "[remote-serial][reception-intake]")
{
    const Restored restored;
    const auto context = modem_context();
    ReceptionIntake intake;
    std::uint64_t sequence = 1U;
    // Small numbers, as a modem counts, and the numbers around the restore's stamp.
    for (std::uint64_t epoch = 1U; epoch <= restored.stamp.session + 3U; ++epoch)
    {
        const auto row = intake.admit(sounding_event(17U, sequence++, epoch), context, "Modem", true, pc_utc_ms);
        REQUIRE(row.has_value());
        CHECK_FALSE(restored.view.is_saved_reception(row->observation));
        CHECK_FALSE(row->observation.session == context.session);
    }
}

TEST_CASE("One modem input keeps one PC stamp; another input, boot or modem gets another", "[remote-serial][reception-intake]")
{
    const auto context = modem_context();
    ReceptionIntake intake;
    const auto first = intake.admit(sounding_event(17U, 1U, 3U), context, "Modem", true, pc_utc_ms);
    const auto second = intake.admit(sounding_event(17U, 2U, 3U), context, "Modem", true, pc_utc_ms);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(first->observation.session == second->observation.session); // one source: one reporting producer
    CHECK(second->observation.sequence == first->observation.sequence + 1U);

    const auto next_input = intake.admit(sounding_event(17U, 3U, 4U), context, "Modem", true, pc_utc_ms);
    REQUIRE(next_input.has_value());
    CHECK_FALSE(next_input->observation.session == first->observation.session);

    const auto next_boot = intake.admit(sounding_event(18U, 1U, 4U), context, "Modem", true, pc_utc_ms);
    REQUIRE(next_boot.has_value());
    CHECK_FALSE(next_boot->observation.session == next_input->observation.session);

    const auto other_modem = intake.admit(sounding_event(18U, 2U, 4U), modem_context(0xB2U), "Modem", true, pc_utc_ms);
    REQUIRE(other_modem.has_value());
    CHECK_FALSE(other_modem->observation.session == next_boot->observation.session);

    // An event that names no input stays unidentified: no stamp is made up for it.
    const auto unnamed = intake.admit(sounding_event(18U, 3U, 0U), context, "Modem", true, pc_utc_ms);
    REQUIRE(unnamed.has_value());
    CHECK(unnamed->observation.session.session == 0U);
}

TEST_CASE("An event is taken once, and a station on this PC keeps the stamp its events carry", "[remote-serial][reception-intake]")
{
    const auto context = modem_context();
    ReceptionIntake intake;
    REQUIRE(intake.admit(sounding_event(17U, 5U, 3U), context, "Modem", true, pc_utc_ms).has_value());
    CHECK_FALSE(intake.admit(sounding_event(17U, 5U, 3U), context, "Modem", true, pc_utc_ms).has_value()); // the same event again
    CHECK_FALSE(intake.admit(sounding_event(17U, 4U, 3U), context, "Modem", true, pc_utc_ms).has_value()); // an older one

    // On this PC the input_epoch is the native audio session's own stamp, the one
    // the host activates as the reporting producer: it must pass through unchanged.
    ReceptionIntake local;
    const SessionStamp native_audio{detail::issue_identity(), 1U};
    const auto row = local.admit(sounding_event(1U, 1U, native_audio.session), context, "Sound card", false, pc_utc_ms);
    REQUIRE(row.has_value());
    CHECK(row->observation.session == native_audio);
}

TEST_CASE("Only a first live delivery without a UTC of its own takes the PC's receipt time", "[remote-serial][reception-intake]")
{
    const auto context = modem_context();
    ReceptionIntake intake;
    const auto own_time = intake.admit(sounding_event(17U, 1U, 3U), context, "Modem", true, pc_utc_ms);
    REQUIRE(own_time.has_value());
    CHECK(own_time->time_basis == ReceptionTimeBasis::event_utc);
    CHECK(own_time->observation.observed_utc_unix_milliseconds == 1'795'541'000'123);

    auto live_without = sounding_event(17U, 2U, 3U);
    live_without.meta.utc.reset();
    const auto stamped = intake.admit(live_without, context, "Modem", true, pc_utc_ms);
    REQUIRE(stamped.has_value());
    CHECK(stamped->time_basis == ReceptionTimeBasis::pc_receipt);
    CHECK(stamped->observation.observed_utc_unix_milliseconds == pc_utc_ms);

    auto recovered_without = sounding_event(17U, 3U, 3U, station::EventDelivery::recovered);
    recovered_without.meta.utc.reset();
    const auto untimed = intake.admit(recovered_without, context, "Modem", true, pc_utc_ms);
    REQUIRE(untimed.has_value());
    CHECK(untimed->time_basis == ReceptionTimeBasis::unknown);
    CHECK_FALSE(untimed->observation.observed_utc_unix_milliseconds.has_value());
}

} // namespace
} // namespace modem_test
