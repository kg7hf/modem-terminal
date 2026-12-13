/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "terminal/audio.hpp"

#include <QPainter>
#include <QWidget>

#include <algorithm>
#include <optional>

namespace modem_app::terminal
{

// A Windows-recording-style live level bar rendered purely from the copied
// snapshot meter: RMS fill, a peak tick and a clip mark. It never animates,
// decays or invents a level; without a meter the track stays empty, and the
// truthful text line beside it remains the authoritative reading. Header-only
// so the Audio page and the Settings page share it without a build change.
class AudioLevelBar final : public QWidget
{
public:
    explicit AudioLevelBar(QWidget* parent = nullptr) : QWidget(parent)
    {
        setMinimumHeight(14);
        setMaximumHeight(14);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    void set_meter(const std::optional<AudioMeter>& meter)
    {
        mMeter = meter;
        // Dynamic properties expose the rendered truth to the view tests.
        setProperty("meter_present", meter.has_value());
        setProperty("rms_dbfs", meter ? QVariant{meter->rms_dbfs} : QVariant{});
        setProperty("peak_dbfs", meter ? QVariant{meter->peak_dbfs} : QVariant{});
        setProperty("clipped", meter ? QVariant{meter->clipped_samples > 0U} : QVariant{false});
        update();
    }

private:
    // dBFS maps to the track with the quiet floor at -60 dBFS, like common
    // recording meters; anything quieter renders as empty, 0 dBFS as full.
    [[nodiscard]] static double fraction(double dbfs)
    {
        return std::clamp((dbfs + 60.0) / 60.0, 0.0, 1.0);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        const auto track = rect().adjusted(0, 2, -1, -3);
        painter.setPen(QColor(0xd4, 0xde, 0xe7));
        painter.setBrush(QColor(0xee, 0xf2, 0xf5));
        painter.drawRect(track);
        if (!mMeter)
        {
            return;
        }
        const int width = track.width() - 1;
        const int fill = static_cast<int>(fraction(mMeter->rms_dbfs) * width);
        if (fill > 0)
        {
            // The loud top of the fill (above -6 dBFS) draws amber, below teal.
            const int calm = std::min(fill, static_cast<int>(fraction(-6.0) * width));
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(0x2f, 0x8f, 0x83));
            painter.drawRect(track.x() + 1, track.y() + 1, calm, track.height() - 1);
            if (fill > calm)
            {
                painter.setBrush(QColor(0xc9, 0x8a, 0x2c));
                painter.drawRect(track.x() + 1 + calm, track.y() + 1, fill - calm, track.height() - 1);
            }
        }
        const int peak = static_cast<int>(fraction(mMeter->peak_dbfs) * width);
        painter.setPen(QPen(QColor(0x14, 0x2b, 0x40), 2));
        painter.drawLine(track.x() + 1 + peak, track.y() + 1, track.x() + 1 + peak, track.y() + track.height() - 1);
        if (mMeter->clipped_samples > 0U)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(0x8c, 0x2f, 0x39));
            painter.drawRect(track.x() + width - 4, track.y() + 1, 5, track.height() - 1);
        }
    }

    std::optional<AudioMeter> mMeter{};
};

} // namespace modem_app::terminal
