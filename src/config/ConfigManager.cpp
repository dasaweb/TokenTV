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

#include <ArduinoJson.h>
#include <LittleFS.h>

#include <Logger.h>
#include "config/ConfigManager.h"
#include "config/SecureStorage.h"

namespace {
// Secure storage key of a Wi-Fi slot: slot 0 keeps the original key, the others get a suffix ("wifi_ssid_2")
auto wifiKey(const char* base, size_t slot) -> String {
    return slot == 0 ? String(base) : String(base) + "_" + String(static_cast<unsigned>(slot + 1));
}

// put() and remove() commit the whole EEPROM, so skip them when nothing changes
void storeSecret(SecureStorage& secure, const char* key, const std::string& value) {
    const String current = secure.get(key, "");
    if (value.empty()) {
        if (current.length() != 0) {
            secure.remove(key);
        }
        return;
    }
    if (current != value.c_str()) {
        secure.put(key, value.c_str());
    }
}

// Moves saved networks to the front, so slot 0 is always the first one
void packWifi(ConfigManager::WifiList& list) {
    size_t next = 0;
    for (auto& entry : list) {
        if (entry.ssid.empty()) {
            continue;
        }
        if (&list[next] != &entry) {
            list[next] = entry;
            entry = ConfigManager::WifiNetwork{};
        }
        ++next;
    }
}
}  // namespace

ConfigManager::ConfigManager(const char* filename) : filename(filename), secure() {}

/**
 * @brief Loads the configuration from a file stored in SPIFFS
 *
 * @return true if the configuration was successfully loaded and parsed false otherwise
 */
auto ConfigManager::load() -> bool {
    if (!LittleFS.begin()) {
        Logger::error("Failed to mount LittleFS", "ConfigManager");
        return false;
    }

    File file = LittleFS.open(filename.c_str(), "r");
    if (!file) {
        Logger::error("Failed to open config file", "ConfigManager");
        return false;
    }

    size_t size = file.size();
    if (size == 0) {
        Logger::warn("Config file is empty", "ConfigManager");
        file.close();
        return false;
    }

    std::unique_ptr<char[]> buf(new char[size + 1]);
    file.readBytes(buf.get(), size);
    buf[size] = '\0';
    file.close();

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, buf.get());
    if (error) {
        Logger::error(("Failed to parse config file : " + String(error.c_str())).c_str(), "ConfigManager");
        return false;
    }

    String ssid = doc["wifi_ssid"] | "";
    String password = doc["wifi_password"] | "";
    String api_token = doc["api_token"] | "";
    String ntp_server_cfg = doc["ntp_server"] | "";

    this->lcd_rotation = doc["lcd_rotation"] | lcd_rotation;
    this->claude_layout = doc["claude_layout"] | claude_layout;
    this->claude_pace = doc["claude_pace"] | claude_pace;
    this->claude_outline = doc["claude_outline"] | claude_outline;
    this->claude_colors = doc["claude_colors"] | claude_colors;
    this->claude_color = doc["claude_color"] | claude_color;
    this->brightness = doc["brightness"] | brightness;
    this->brightness_night = doc["brightness_night"] | brightness_night;
    this->brightness_auto = doc["brightness_auto"] | brightness_auto;
    this->latitude = doc["latitude"] | latitude;
    this->longitude = doc["longitude"] | longitude;

    String nvs_ssid = secure.get("wifi_ssid", "");
    String nvs_password = secure.get("wifi_password", "");
    String nvs_api_token = secure.get("api_token", "");

    if ((ssid.length() != 0 && nvs_ssid.length() == 0) || (password.length() != 0 && nvs_password.length() == 0)) {
        secure.put("wifi_ssid", ssid.c_str());
        secure.put("wifi_password", password.c_str());

        this->wifi[0].ssid = secure.get("wifi_ssid").c_str();
        this->wifi[0].password = secure.get("wifi_password").c_str();

        if (ntp_server_cfg.length() != 0) {
            this->ntp_server = ntp_server_cfg.c_str();
        }

        // Ensure we delete the wifi credentials from the json config after migrating
        ConfigManager::save();

        Logger::info("WiFi credentials migrated to SecureStorage", "ConfigManager");
    } else {
        this->wifi[0].ssid = secure.get("wifi_ssid").c_str();
        this->wifi[0].password = secure.get("wifi_password").c_str();
    }
    for (size_t i = 1; i < MAX_WIFI; ++i) {
        this->wifi[i].ssid = secure.get(wifiKey("wifi_ssid", i).c_str(), "").c_str();
        this->wifi[i].password = secure.get(wifiKey("wifi_password", i).c_str(), "").c_str();
    }
    packWifi(this->wifi);

    if (api_token.length() != 0 && nvs_api_token.length() == 0) {
        secure.put("api_token", api_token.c_str());
        this->api_token = secure.get("api_token").c_str();

        // Ensure we delete the api token from the json config after migrating
        ConfigManager::save();

        Logger::info("API token migrated to SecureStorage", "ConfigManager");
    } else {
        this->api_token = secure.get("api_token").c_str();
    }

    return true;
}

/**
 * @brief Retrieves the current Wi-Fi SSID
 *
 * @return The SSID as a c style string
 */
auto ConfigManager::getSSID() const -> const char* { return wifi[0].ssid.c_str(); }

/**
 * @brief Retrieves the current Wi-Fi password
 *
 * @return The password as a c style string
 */
auto ConfigManager::getPassword() const -> const char* { return wifi[0].password.c_str(); }

/**
 * @brief Retrieves the current API token
 *
 * @return The API token as a c style string
 */
auto ConfigManager::getApiToken() const -> const char* { return api_token.c_str(); }

/**
 * @brief Retrieves the LCD rotation setting
 *
 * @return The rotation of the LCD
 */
auto ConfigManager::getLCDRotation() const -> uint8_t { return lcd_rotation; }

/**
 * @brief Set LCD rotation in memory
 *
 * @param newRotation Rotation value in range [0, 7]
 *
 * @return void
 */
auto ConfigManager::setLCDRotation(uint8_t newRotation) -> void { lcd_rotation = newRotation; }

auto ConfigManager::wifiCount() const -> size_t {
    size_t count = 0;
    for (const auto& entry : wifi) {
        if (!entry.ssid.empty()) {
            ++count;
        }
    }
    return count;
}

auto ConfigManager::canRememberWifi(const char* ssid) const -> bool {
    if (ssid == nullptr || ssid[0] == '\0') {
        return false;
    }
    for (const auto& entry : wifi) {
        if (entry.ssid.empty() || entry.ssid == ssid) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Save a Wi-Fi network in memory, or update its password if it is already saved
 * @param ssid The SSID
 * @param password The password (empty for open networks)
 *
 * @return false if the SSID is empty or all slots are taken by other networks
 */
auto ConfigManager::rememberWifi(const char* ssid, const char* password) -> bool {
    if (!canRememberWifi(ssid)) {
        return false;
    }
    for (auto& entry : wifi) {
        if (entry.ssid.empty() || entry.ssid == ssid) {
            entry.ssid = ssid;
            entry.password = password != nullptr ? password : "";
            return true;
        }
    }
    return false;
}

/**
 * @brief Remove a saved Wi-Fi network from memory
 * @param ssid The SSID
 *
 * @return false if the network was not saved
 */
auto ConfigManager::forgetWifi(const char* ssid) -> bool {
    for (auto& entry : wifi) {
        if (!entry.ssid.empty() && entry.ssid == ssid) {
            entry = WifiNetwork{};
            packWifi(wifi);
            return true;
        }
    }
    return false;
}
/**
 * @brief Set WiFi credentials in memory
 * @param newSsid The SSID
 * @param newPassword The password
 *
 * @return void
 */
auto ConfigManager::setApiToken(const char* newApiToken) -> void {
    if (newApiToken != nullptr) {
        api_token = newApiToken;
    }
}

/**
 * @brief Save the current configuration to the file
 *
 * @param clearWifiCreds If true wifi credentials will be cleared from json config
 *
 * @return true if the configuration was successfully saved false otherwise
 */
auto ConfigManager::save() -> bool {
    if (!LittleFS.begin()) {
        Logger::error("Failed to mount LittleFS", "ConfigManager");

        return false;
    }

    File file = LittleFS.open(filename.c_str(), "w");

    if (!file) {
        Logger::error("Failed to open config file for writing", "ConfigManager");

        return false;
    }

    JsonDocument doc;

    // Every put() commits the whole EEPROM, so only write what changed
    for (size_t i = 0; i < MAX_WIFI; ++i) {
        storeSecret(secure, wifiKey("wifi_ssid", i).c_str(), wifi[i].ssid);
        storeSecret(secure, wifiKey("wifi_password", i).c_str(), wifi[i].password);
    }

    // Without this a token changed via the API or rescue mode is lost on the next reboot
    if (!this->api_token.empty()) {
        storeSecret(secure, "api_token", this->api_token);
    }

    doc["lcd_rotation"] = lcd_rotation;
    doc["claude_layout"] = claude_layout;
    doc["claude_pace"] = claude_pace;
    doc["claude_outline"] = claude_outline;
    doc["claude_colors"] = claude_colors;
    doc["claude_color"] = claude_color;
    doc["brightness"] = brightness;
    doc["brightness_night"] = brightness_night;
    doc["brightness_auto"] = brightness_auto;
    doc["latitude"] = latitude;
    doc["longitude"] = longitude;
    if (!this->ntp_server.empty()) {
        doc["ntp_server"] = this->ntp_server.c_str();
    }

    if (serializeJson(doc, file) == 0) {
        Logger::error("Failed to write config file", "ConfigManager");
        file.close();

        return false;
    }

    file.close();
    Logger::info("Configuration saved", "ConfigManager");

    return true;
}
