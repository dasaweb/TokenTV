// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GeekMagic Open Firmware
 * Copyright (C) 2026 Times-Z
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef RESCUE_MODE_H
#define RESCUE_MODE_H

#include <cstdint>

// Boot loop detection: rescue mode is entered after BOOT_LOOP_THRESHOLD crashes, or POWER_CYCLE_THRESHOLD
// power-ons, that happen before the device has been running for BOOT_STABLE_MS. Power-ons get the higher
// limit because a flaky supply (USB dock) produces short ones on its own.
static constexpr uint32_t BOOT_LOOP_THRESHOLD = 3;
static constexpr uint32_t POWER_CYCLE_THRESHOLD = 6;
static constexpr uint32_t BOOT_STABLE_MS = 20000;
// Rescue mode reboots normally after this long without a client on its access point
static constexpr uint32_t RESCUE_IDLE_TIMEOUT_MS = 300000;

class RescueMode {
   public:
    static bool checkBootLoop();
    static void markBootStable();
    static bool isActive();
    static void run();
    static void loop();

   private:
    static void drawDebugScreen();
    static void registerRescueApi();
    static bool _active;
};

#endif  // RESCUE_MODE_H
