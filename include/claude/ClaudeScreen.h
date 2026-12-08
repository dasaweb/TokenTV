// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Arduino.h>

class ClaudeScreen {
   public:
    static constexpr uint8_t LAYOUT_RINGS = 0;
    static constexpr uint8_t LAYOUT_BARS = 1;
    static constexpr uint8_t LAYOUT_COUNT = 2;

    // Gauge colours: three colour maps along the gauge, fixed steps, one colour for the current level, or a
    // single custom colour
    static constexpr uint8_t COLORS_GREEN_RED = 0;
    static constexpr uint8_t COLORS_BLUE_RED = 1;
    static constexpr uint8_t COLORS_VIRIDIS = 2;
    static constexpr uint8_t COLORS_STEPS = 3;
    static constexpr uint8_t COLORS_LEVEL = 4;
    static constexpr uint8_t COLORS_SOLID = 5;
    static constexpr uint8_t COLORS_COUNT = 6;
    static constexpr uint32_t DEFAULT_SOLID_RGB = 0xD97757;

    static void begin(const String& deviceIp);
    static void update();
    static void invalidate();
    static void setLayout(uint8_t newLayout);
    static auto layout() -> uint8_t;
    // Time marker on rings and bars, plus the reserve line on bars
    static void setPaceMarker(bool enabled);
    static auto paceMarker() -> bool;
    // Bar layout: black cards with a grey frame instead of filled dark grey cards
    static void setOutline(bool enabled);
    static auto outline() -> bool;
    // Colour scheme (COLORS_*) and the 0xRRGGBB colour used by COLORS_SOLID
    static void setColors(uint8_t scheme, uint32_t solidRgb);
    static auto colors() -> uint8_t;
    static auto solidColor() -> uint32_t;
};
