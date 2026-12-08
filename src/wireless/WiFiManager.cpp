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
#include <Logger.h>
#include <algorithm>
#include <array>
#include <climits>

#include "wireless/WiFiManager.h"
#include "display/DisplayManager.h"

static constexpr int LOADING_BAR_TEXT_X = 20;
static constexpr int LOADING_BAR_TEXT_Y = 60;
static constexpr int LOADING_BAR_Y = 110;
static constexpr int LOADING_DELAY_MS = 1000;

/**
 * @brief Maximum number of attempts to connect to a wifi network
 */
static constexpr int MAX_CONNECTION_ATTEMPTS = 20;

/**
 * @brief Delay in milliseconds between wifi connection attempts
 */
static constexpr uint32_t CONNECTION_DELAY_MS = 500;

namespace {
/**
 * @brief Station TX power in dBm. The 20.5 dBm default can overdrive a nearby access point.
 */
constexpr float STA_TX_POWER_DBM = 17.0F;

/**
 * @brief Time per boot connection attempt. A repeater handshake can take well over 10 s.
 */
constexpr uint32_t BOOT_CONNECT_TIMEOUT_MS = 20000;

/**
 * @brief Number of 802.11g + 802.11n attempt pairs at boot before falling back to the access point.
 */
constexpr int BOOT_CONNECT_ROUNDS = 3;

/**
 * @brief Settle time after dropping a previous station connection.
 */
constexpr uint32_t STA_RESET_DELAY_MS = 100;

WiFiEventHandler staDisconnectedHandler;

/**
 * @brief Reset the station interface and apply conservative settings before WiFi.begin().
 *        Logs every disconnect reason so failed handshakes show up in /api/v1/logs.
 */
void prepareStation(WiFiPhyMode_t phyMode) {
    if (!staDisconnectedHandler) {
        staDisconnectedHandler = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected& evt) {
            Logger::warn(String("STA disconnected, reason " + String(static_cast<int>(evt.reason))).c_str(),
                         "WiFiManager");
        });
    }

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    delay(STA_RESET_DELAY_MS);
    WiFi.setSleepMode(WIFI_NONE_SLEEP);
    WiFi.setOutputPower(STA_TX_POWER_DBM);
    WiFi.setPhyMode(phyMode);
}

struct Candidate {
    size_t slot;
    int32_t rssi;
};

/**
 * @brief Saved networks to try, strongest in range first. If none of them is in range (hidden SSID, or the scan
 *        missed it), all saved networks in list order.
 * @return Number of entries written to out, and inRange tells which case it was
 */
auto bootCandidates(const ConfigManager::WifiList& networks, std::array<Candidate, ConfigManager::MAX_WIFI>& out,
                    bool& inRange) -> size_t {
    constexpr int32_t NOT_SEEN = INT32_MIN;
    std::array<int32_t, ConfigManager::MAX_WIFI> best{};
    best.fill(NOT_SEEN);

    const int8_t found = WiFi.scanNetworks();
    for (int i = 0; i < found; ++i) {
        const String seen = WiFi.SSID(i);
        for (size_t slot = 0; slot < networks.size(); ++slot) {
            if (!networks[slot].ssid.empty() && seen == networks[slot].ssid.c_str()) {
                best[slot] = std::max(best[slot], WiFi.RSSI(i));  // NOLINT(readability-misplaced-array-index)
            }
        }
    }
    WiFi.scanDelete();

    size_t count = 0;
    for (size_t slot = 0; slot < networks.size(); ++slot) {
        if (best[slot] != NOT_SEEN) {
            out[count++] = {slot, best[slot]};
        }
    }
    std::sort(out.begin(), out.begin() + count, [](const Candidate& a, const Candidate& b) { return a.rssi > b.rssi; });

    inRange = count > 0;
    if (!inRange) {
        for (size_t slot = 0; slot < networks.size(); ++slot) {
            if (!networks[slot].ssid.empty()) {
                out[count++] = {slot, NOT_SEEN};
            }
        }
    }
    return count;
}

auto waitForConnection(uint32_t timeoutMs) -> bool {
    uint32_t start = millis();

    while (WiFi.status() != WL_CONNECTED && (millis() - start) < timeoutMs) {
        delay(CONNECTION_DELAY_MS);
    }

    return WiFi.status() == WL_CONNECTED;
}
}  // namespace

/**
 * @brief WifiManager constructor
 *
 * @param staSsid The SSID for the WiFi station mode
 * @param staPass The password for the WiFi station mode
 * @param apSsid The SSID for the WiFi access point mode
 * @param apPass The password for the WiFi access point mode
 */
WiFiManager::WiFiManager(const ConfigManager::WifiList& networks, const char* apSsid, const char* apPass)
    : _networks(networks), _apSsid(apSsid), _apPass(apPass) {}

auto WiFiManager::begin() -> void {
    if (!startStationMode()) {
        startAccessPointMode();
    }

    Logger::info("Wifi active", "WiFiManager");
    Logger::info(String("Mode : " + String(_apMode ? "AP" : "STA")).c_str(), "WiFiManager");
    Logger::info(String("SSID : " + (_apMode ? String(_apSsid) : WiFi.SSID())).c_str(), "WiFiManager");
    Logger::info(String("IP   : " + getIP().toString()).c_str(), "WiFiManager");
}

/**
 * @brief Attempts to connect the device to a WiFi network in station mode
 *
 * @return true if the device successfully connects to the WiFi network false otherwise
 */
auto WiFiManager::startStationMode() -> bool {
    if (_networks[0].ssid.empty()) {
        return false;
    }

    Logger::info("Connecting to WiFi...", "WiFiManager");

    // Some access points (seen with a FRITZ!Repeater 1200) answer this chip's 802.11n auth frames unreliably
    // (disconnect reason 2/4), so try several rounds, 802.11g first. While waiting, the SDK retries on its own.
    // Each round scans again and starts with the strongest saved network in range.
    for (int round = 0; round < BOOT_CONNECT_ROUNDS; ++round) {
        prepareStation(WIFI_PHY_MODE_11G);
        std::array<Candidate, ConfigManager::MAX_WIFI> candidates{};
        bool inRange = false;
        const size_t count = bootCandidates(_networks, candidates, inRange);
        if (!inRange) {
            Logger::warn("No saved Wi-Fi in range, trying all", "WiFiManager");
        }
        // Blind attempts at networks the scan did not see get less time, so the setup AP comes up sooner
        const uint32_t timeoutMs = inRange ? BOOT_CONNECT_TIMEOUT_MS : BOOT_CONNECT_TIMEOUT_MS / 2;

        for (size_t i = 0; i < count; ++i) {
            const ConfigManager::WifiNetwork& network = _networks[candidates[i].slot];
            for (WiFiPhyMode_t phyMode : {WIFI_PHY_MODE_11G, WIFI_PHY_MODE_11N}) {
                prepareStation(phyMode);
                WiFi.begin(network.ssid.c_str(), network.password.c_str());

                if (waitForConnection(timeoutMs)) {
                    _apMode = false;
                    return true;
                }

                Logger::warn(String("Boot connect to " + String(network.ssid.c_str()) + " failed, round " +
                                    String(round + 1) + ", phy mode " + String(static_cast<int>(phyMode)))
                                 .c_str(),
                             "WiFiManager");
            }
        }
    }

    return false;
}

void WiFiManager::scanNetworks(JsonArray& out) {
    Logger::info("Scanning WiFi networks...", "WiFiManager");

    // Scanning needs the station interface; in setup AP mode turn it on next to the access point
    if (WiFi.getMode() == WIFI_AP) {
        WiFi.mode(WIFI_AP_STA);
    }

    int8_t networks = WiFi.scanNetworks();

    Logger::info(String("Found networks: " + String(networks)).c_str(), "WiFiManager");

    // A router with repeaters shows up once per access point; list each SSID once with its best signal.
    // Hidden networks (empty SSID) are skipped.
    for (int i = 0; i < networks; ++i) {
        const String ssid = WiFi.SSID(i);  // NOLINT(readability-misplaced-array-index)
        auto rssiVal = static_cast<int>(WiFi.RSSI(i));  // NOLINT(readability-misplaced-array-index)
        if (ssid.length() == 0) {
            continue;
        }

        JsonObject existing;
        for (JsonObject seen : out) {
            if (ssid == seen["ssid"].as<const char*>()) {
                existing = seen;
                break;
            }
        }
        if (!existing.isNull()) {
            if (rssiVal > existing["rssi"].as<int>()) {
                existing["rssi"] = rssiVal;
            }
            continue;
        }

        JsonObject obj = out.add<JsonObject>();
        obj["ssid"] = ssid;
        obj["rssi"] = rssiVal;
        obj["enc"] = static_cast<int>(WiFi.encryptionType(i));  // NOLINT(readability-misplaced-array-index)
    }
    WiFi.scanDelete();
}

auto WiFiManager::connectToNetwork(const char* ssid, const char* pass, uint32_t timeoutMs) -> bool {
    Logger::info(String("Connecting to " + String(ssid)).c_str(), "WiFiManager");

    constexpr int total_steps = 2;
    int step = 0;

    DisplayManager::clearScreen();
    DisplayManager::drawTextWrapped(LOADING_BAR_TEXT_X, LOADING_BAR_TEXT_Y, "Wifi connecting...", 2, LCD_WHITE,
                                    LCD_BLACK, true);
    DisplayManager::drawLoadingBar(static_cast<float>(step) / static_cast<float>(total_steps), LOADING_BAR_Y);

    for (WiFiPhyMode_t phyMode : {WIFI_PHY_MODE_11G, WIFI_PHY_MODE_11N}) {
        prepareStation(phyMode);
        WiFi.begin(ssid, pass);

        if (waitForConnection(timeoutMs)) {
            break;
        }

        Logger::warn(String("Connect failed, phy mode " + String(static_cast<int>(phyMode)) +
                            ", status " + String(static_cast<int>(WiFi.status())))
                         .c_str(),
                     "WiFiManager");
        DisplayManager::drawLoadingBar(0.5F, LOADING_BAR_Y);
    }

    step++;

    if (WiFi.status() == WL_CONNECTED) {
        _apMode = false;

        Logger::info(String("Connected: " + WiFi.localIP().toString()).c_str(), "WiFiManager");
        DisplayManager::drawTextWrapped(LOADING_BAR_TEXT_X, LOADING_BAR_TEXT_Y, "Connected !", 2, LCD_WHITE, LCD_BLACK,
                                        true);
        DisplayManager::drawTextWrapped(LOADING_BAR_TEXT_X, LOADING_BAR_TEXT_Y + ONE_LINE_SPACE,
                                        "IP: " + WiFi.localIP().toString(), 2, LCD_WHITE, LCD_BLACK, true);

        DisplayManager::drawLoadingBar(1.0F, LOADING_BAR_Y);

        return true;
    }

    DisplayManager::drawTextWrapped(LOADING_BAR_TEXT_X, LOADING_BAR_TEXT_Y, "Failed to connect!", 2, LCD_WHITE,
                                    LCD_BLACK, true);
    Logger::warn("Failed to connect to WiFi", "WiFiManager");

    DisplayManager::drawLoadingBar(1.0F, LOADING_BAR_Y);

    startAccessPointMode();

    return false;
}

auto WiFiManager::isConnected() -> bool { return WiFi.status() == WL_CONNECTED; }

auto WiFiManager::getConnectedSSID() -> String { return WiFi.SSID(); }

/**
 * @brief Starts the WiFi Access Point (AP) mode
 *
 * @return true Always returns true to indicate the AP mode was started
 */
auto WiFiManager::startAccessPointMode() -> bool {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(_apSsid, _apPass);

    _apMode = true;

    return true;
}

auto WiFiManager::isApMode() const -> bool { return _apMode; }

auto WiFiManager::getIP() const -> IPAddress { return _apMode ? WiFi.softAPIP() : WiFi.localIP(); }
