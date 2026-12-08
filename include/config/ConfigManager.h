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

#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include <ArduinoJson.h>
#include "config/SecureStorage.h"
#include <array>
#include <string>
#include <cstdint>
#include <SPI.h>

// LCD configuration defaults for hellocubic lite
static constexpr int16_t LCD_W = 240;
static constexpr int16_t LCD_H = 240;
static constexpr uint8_t LCD_ROTATION = 4;
static constexpr int8_t LCD_MOSI_GPIO = 13;
static constexpr int8_t LCD_SCK_GPIO = 14;
static constexpr int8_t LCD_DC_GPIO = 0;
static constexpr int8_t LCD_RST_GPIO = 2;
static constexpr uint8_t LCD_SPI_MODE = SPI_MODE3;
static constexpr uint32_t LCD_SPI_HZ = 40000000;
static constexpr int8_t LCD_BACKLIGHT_GPIO = 5;
static constexpr bool LCD_BACKLIGHT_ACTIVE_LOW = true;

class ConfigManager {
   public:
    static constexpr size_t MAX_WIFI = 3;
    struct WifiNetwork {
        std::string ssid;
        std::string password;
    };
    using WifiList = std::array<WifiNetwork, MAX_WIFI>;

    ConfigManager(const char* filename = "/config.json");
    bool load();
    bool save();
    // Saved networks are kept packed from the front; slot 0 uses the original wifi_ssid / wifi_password keys
    const WifiList& wifiNetworks() const { return wifi; }
    size_t wifiCount() const;
    bool hasWifi() const { return !wifi[0].ssid.empty(); }
    // True if the network is already saved or there is a free slot
    bool canRememberWifi(const char* ssid) const;
    // Adds the network or updates its password; false if the list is full. Call save() afterwards.
    bool rememberWifi(const char* ssid, const char* password);
    // Removes the network and closes the gap; false if it was not saved. Call save() afterwards.
    bool forgetWifi(const char* ssid);
    const char* getSSID() const;
    const char* getPassword() const;
    const char* getApiToken() const;
    void setApiToken(const char* newApiToken);
    uint8_t getLCDRotation() const;
    void setLCDRotation(uint8_t newRotation);
    uint32_t getLCDSpiHz() const;

   public:
    uint8_t getLCDRotationSafe() const { return lcd_rotation; }
    WifiList wifi;
    std::string api_token;
    std::string filename;
    SecureStorage secure;
    uint8_t lcd_rotation = 4;
    uint8_t claude_layout = 0;
    bool claude_pace = true;
    bool claude_outline = false;
    uint8_t claude_colors = 0;
    uint32_t claude_color = 0xD97757;  // 0xRRGGBB for the single-colour scheme
    uint8_t brightness = 100;
    uint8_t brightness_night = 20;
    bool brightness_auto = false;
    // Location for sunrise and sunset in auto brightness, defaults to the middle of Germany
    float latitude = 51.16F;
    float longitude = 10.45F;
    std::string ntp_server;

    const char* getNtpServer() const { return ntp_server.c_str(); }
    void setNtpServer(const char* s) {
        if (s) ntp_server = s;
    }
};

#endif  // CONFIG_MANAGER_H
