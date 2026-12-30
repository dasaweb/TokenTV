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

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ArduinoJson.h>
#include <Logger.h>
#include <Updater.h>
#include <LittleFS.h>

#include "boot/RescueMode.h"
#include "project_version.h"
#include "config/ConfigManager.h"
#include "display/DisplayManager.h"
#include "web/Webserver.h"

extern ConfigManager configManager;

bool RescueMode::_active = false;

// RTC memory layout: 4-byte aligned struct stored at user RTC offset 0
// ESP8266 RTC user memory starts at offset 64 (256 bytes user area = 64 uint32_t slots)
static constexpr uint32_t RTC_MAGIC = 0x524D4246;  // "RMBF" – Rescue Mode Boot Flag
static constexpr int RTC_OFFSET = 0;               // First user-accessible RTC slot (byte offset)

struct RtcBootData {
    uint32_t magic;
    uint32_t crashCount;
};

static_assert(sizeof(RtcBootData) % 4 == 0, "RTC data must be 4-byte aligned");

extern const char* AP_SSID;
extern const char* AP_PASSWORD;
static constexpr uint16_t RESCUE_PORT = 80;

static constexpr int16_t DBG_PADDING = 5;
static constexpr int16_t DBG_Y_START = 5;
static constexpr int16_t DBG_LINE_HEIGHT = 16;
static constexpr uint8_t DBG_FONT_SIZE = 1;
static constexpr size_t LOG_BUF_SIZE = 96;
static constexpr int RESCUE_AP_DELAY_MS = 100;
static constexpr int REBOOT_DELAY_MS = 500;
static constexpr uint32_t FLASH_KB_DIV = 1024;
static constexpr uint32_t OTA_OFFSET = 0x1000;
static constexpr uint32_t OTA_MASK = 0xFFFFF000;

static Webserver* rescueWebserver = nullptr;

namespace {
// The boot counter is written twice on every boot. It lives in LittleFS, which keeps either the old or the new
// file when power is cut mid-write. In SecureStorage (one EEPROM sector, erased and rewritten on every put) a power
// cut during boot used to wipe the Wi-Fi list, the API token and the Claude login together.
constexpr const char* BOOT_STATE_PATH = "/boot_state";
constexpr const char* LEGACY_COUNT_KEY = "rescue_persistent_crash_count";
constexpr const char* LEGACY_CLEAN_KEY = "rescue_last_boot_clean";

struct BootState {
    uint32_t crashes = 0;
    uint32_t powerCycles = 0;
    bool clean = true;
};

auto readBootState() -> BootState {
    BootState state;
    File file = LittleFS.open(BOOT_STATE_PATH, "r");
    if (!file) {
        return state;
    }
    const String line = file.readStringUntil('\n');
    file.close();

    // Older firmware wrote two fields and counted every boot alike: such a file starts over at zero
    unsigned int crashes = 0;
    unsigned int powerCycles = 0;
    unsigned int clean = 1;
    if (sscanf(line.c_str(), "%u %u %u", &crashes, &powerCycles, &clean) == 3) {  // NOLINT(cert-err34-c)
        state.crashes = crashes;
        state.powerCycles = powerCycles;
        state.clean = clean != 0;
    }
    return state;
}

auto writeBootState(const BootState& state) -> bool {
    File file = LittleFS.open(BOOT_STATE_PATH, "w");
    if (!file) {
        Logger::warn("Failed to write boot state to LittleFS", "RescueMode");
        return false;
    }
    file.printf("%u %u %u\n", static_cast<unsigned int>(state.crashes),
                static_cast<unsigned int>(state.powerCycles), state.clean ? 1U : 0U);
    file.close();
    return true;
}

// Power-on or external reset, as opposed to a crash, watchdog or software restart
auto isPowerCycle() -> bool {
    const uint32_t reason = ESP.getResetInfoPtr()->reason;  // NOLINT(readability-static-accessed-through-instance)
    return reason == REASON_DEFAULT_RST || reason == REASON_EXT_SYS_RST;
}

// Firmware up to v1.6.0 kept the counter in SecureStorage: drop those keys once so it is never written again
void dropLegacyBootKeys() {
    if (configManager.secure.get(LEGACY_COUNT_KEY, "").length() != 0) {
        configManager.secure.remove(LEGACY_COUNT_KEY);
    }
    if (configManager.secure.get(LEGACY_CLEAN_KEY, "").length() != 0) {
        configManager.secure.remove(LEGACY_CLEAN_KEY);
    }
}
}  // namespace

/**
 * @brief Read boot data from RTC memory
 * @param data Reference to RtcBootData struct to fill
 *
 * @return true if read was successful, false on error
 */
static auto readRtcBoot(RtcBootData& data) -> bool {
    return ESP.rtcUserMemoryRead(  // NOLINT(readability-static-accessed-through-instance)
        RTC_OFFSET, reinterpret_cast<uint32_t*>(&data), sizeof(data));
}

/**
 * @brief Write boot data to RTC memory
 * @param data Reference to RtcBootData struct to write
 *
 * @return true if write was successful, false on error
 */
static auto writeRtcBoot(const RtcBootData& data) -> bool {
    return ESP.rtcUserMemoryWrite(RTC_OFFSET,  // NOLINT(readability-static-accessed-through-instance)
                                  const_cast<uint32_t*>(reinterpret_cast<const uint32_t*>(&data)), sizeof(data));
}

/**
 * @brief Increment the crash or power cycle counter, depending on the reset reason.
 *        Returns true if boot loop is detected.
 */
auto RescueMode::checkBootLoop() -> bool {
    RtcBootData data{};

    bool readOk = readRtcBoot(data);
    std::array<char, LOG_BUF_SIZE> logBuf{};
    snprintf(logBuf.data(), logBuf.size(), "RTC read ok=%s magic=0x%08X crashCount=%u", readOk ? "true" : "false",
             data.magic, data.crashCount);
    Logger::info(logBuf.data(), "RescueMode");

    dropLegacyBootKeys();

    const bool powerCycle = isPowerCycle();
    BootState bootState = readBootState();
    if (powerCycle) {
        bootState.powerCycles++;
    } else {
        bootState.crashes++;
    }
    bootState.clean = false;
    if (writeBootState(bootState)) {
        snprintf(logBuf.data(), logBuf.size(), "Unstable boots: crashes=%u powerCycles=%u", bootState.crashes,
                 bootState.powerCycles);
        Logger::info(logBuf.data(), "RescueMode");
    }

    // The RTC copy still counts crashes when LittleFS is broken; it is lost with the power
    if (!readOk || data.magic != RTC_MAGIC) {
        data.magic = RTC_MAGIC;
        data.crashCount = 0;
    }
    if (!powerCycle) {
        data.crashCount++;
    }
    writeRtcBoot(data);

    if (data.crashCount >= BOOT_LOOP_THRESHOLD || bootState.crashes >= BOOT_LOOP_THRESHOLD) {
        _active = true;
        Logger::warn("Boot loop detected (crashes), entering rescue mode", "RescueMode");

        return true;
    }

    if (bootState.powerCycles >= POWER_CYCLE_THRESHOLD) {
        _active = true;
        Logger::warn("Repeated short power cycles, entering rescue mode", "RescueMode");

        return true;
    }

    return false;
}

/**
 * @brief Called once the device has been running stably for BOOT_STABLE_MS.
 *        Resets the crash counter so the device won't enter rescue mode next reboot.
 */
auto RescueMode::markBootStable() -> void {
    RtcBootData data{};
    data.magic = RTC_MAGIC;
    data.crashCount = 0;
    writeRtcBoot(data);

    writeBootState(BootState{});

    Logger::info("Boot stable, crash counter reset (RTC + persistent)", "RescueMode");
}

/**
 * @brief Check if rescue mode is active
 *
 * @return true if rescue mode is active, false otherwise
 */
auto RescueMode::isActive() -> bool { return _active; }

/**
 * @brief Start rescue mode: AP + debug screen + minimal API (no auth)
 */
auto RescueMode::run() -> void {
    _active = true;

    DisplayManager::begin();

    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    delay(RESCUE_AP_DELAY_MS);

    IPAddress rescueApIp = WiFi.softAPIP();
    Logger::warn((String("Rescue AP started, IP: ") + rescueApIp.toString()).c_str(), "RescueMode");

    drawDebugScreen();

    rescueWebserver = new Webserver(RESCUE_PORT);
    rescueWebserver->begin();

    registerRescueApi();

    Logger::info("Rescue mode ready", "RescueMode");
}

/**
 * @brief Rescue mode main loop – handles web requests and leaves rescue mode when nobody uses it
 */
auto RescueMode::loop() -> void {
    if (rescueWebserver != nullptr) {
        rescueWebserver->handleClient();
    }

    static uint32_t lastClientMs = millis();
    const uint32_t now = millis();
    if (WiFi.softAPgetStationNum() > 0) {
        lastClientMs = now;
    } else if (now - lastClientMs >= RESCUE_IDLE_TIMEOUT_MS) {
        Logger::warn("Rescue mode idle, rebooting normally", "RescueMode");
        markBootStable();
        delay(REBOOT_DELAY_MS);
        ESP.restart();  // NOLINT(readability-static-accessed-through-instance)
    }

    ESP.wdtFeed();  // NOLINT(readability-static-accessed-through-instance)
}

/**
 * @brief Draw rescue mode debug screen with system info
 */
auto RescueMode::drawDebugScreen() -> void {
    DisplayManager::clearScreen();

    auto* gfx = DisplayManager::getGfx();
    if (gfx == nullptr) {
        return;
    }

    int16_t yPos = DBG_Y_START;

    gfx->setTextSize(DBG_FONT_SIZE);
    gfx->setTextColor(LCD_RED, LCD_BLACK);
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("!! RESCUE MODE !!"));
    yPos += DBG_LINE_HEIGHT * 2;

    gfx->setTextColor(LCD_WHITE, LCD_BLACK);

    // Firmware version
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("FW: "));
    gfx->print(PROJECT_VER_STR);
    yPos += DBG_LINE_HEIGHT;

    // Free heap
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("Heap free: "));
    gfx->print(ESP.getFreeHeap());  // NOLINT(readability-static-accessed-through-instance)
    gfx->print(F(" B"));
    yPos += DBG_LINE_HEIGHT;

    // Heap fragmentation
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("Heap frag: "));
    gfx->print(ESP.getHeapFragmentation());  // NOLINT(readability-static-accessed-through-instance)
    gfx->print(F("%"));
    yPos += DBG_LINE_HEIGHT;

    // CPU frequency
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("CPU: "));
    gfx->print(ESP.getCpuFreqMHz());  // NOLINT(readability-static-accessed-through-instance)
    gfx->print(F(" MHz"));
    yPos += DBG_LINE_HEIGHT;

    // Screen dimensions
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("Screen: "));
    gfx->print(gfx->width());
    gfx->print(F("x"));
    gfx->print(gfx->height());
    yPos += DBG_LINE_HEIGHT;

    // Flash size
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("Flash: "));
    gfx->print(ESP.getFlashChipRealSize() / FLASH_KB_DIV);  // NOLINT(readability-static-accessed-through-instance)
    gfx->print(F(" KB"));
    yPos += DBG_LINE_HEIGHT;

    // Reset reason
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("Reset: "));
    gfx->print(ESP.getResetReason());  // NOLINT(readability-static-accessed-through-instance)
    yPos += DBG_LINE_HEIGHT * 2;

    // AP info
    gfx->setTextColor(LCD_GREEN, LCD_BLACK);
    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("AP: "));
    gfx->print(AP_SSID);
    yPos += DBG_LINE_HEIGHT;

    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("IP: "));
    gfx->print(WiFi.softAPIP().toString());
    yPos += DBG_LINE_HEIGHT;

    gfx->setCursor(DBG_PADDING, yPos);
    gfx->print(F("Neustart nach 5 Min. ohne Client"));
}

/**
 * @brief Set CORS headers for rescue API responses
 */
static void rescueCors() {
    rescueWebserver->raw().sendHeader("Access-Control-Allow-Origin", "*");
    rescueWebserver->raw().sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    rescueWebserver->raw().sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

/**
 * @brief Handle GET /api/v1/rescue/status – return JSON with system info
 */
static void handleRescueStatus() {
    JsonDocument doc;

    doc["status"] = "rescue";
    doc["firmware"] = PROJECT_VER_STR;
    doc["free_heap"] = ESP.getFreeHeap();                    // NOLINT(readability-static-accessed-through-instance)
    doc["heap_fragmentation"] = ESP.getHeapFragmentation();  // NOLINT(readability-static-accessed-through-instance)
    doc["cpu_mhz"] = ESP.getCpuFreqMHz();                    // NOLINT(readability-static-accessed-through-instance)

    auto* gfx = DisplayManager::getGfx();

    if (gfx != nullptr) {
        doc["screen_width"] = gfx->width();
        doc["screen_height"] = gfx->height();
    }

    doc["flash_size"] = ESP.getFlashChipRealSize();  // NOLINT(readability-static-accessed-through-instance)
    doc["reset_reason"] = ESP.getResetReason();      // NOLINT(readability-static-accessed-through-instance)

    RtcBootData data{};
    const uint32_t rtcBootCounter = (readRtcBoot(data) && data.magic == RTC_MAGIC) ? data.crashCount : 0;
    doc["boot_counter_rtc"] = rtcBootCounter;

    const BootState bootState = readBootState();
    doc["boot_counter_persistent"] = bootState.crashes;
    doc["power_cycle_counter"] = bootState.powerCycles;
    doc["last_boot_clean"] = bootState.clean ? "1" : "0";

    String json;
    serializeJson(doc, json);

    rescueCors();
    rescueWebserver->raw().send(HTTP_CODE_OK, "application/json", json);
}

/**
 * @brief Handle POST /api/v1/rescue/token – reset API token
 *        Expects JSON body: { "token": "newtoken" }
 */
static void handleRescueTokenReset() {
    if (!rescueWebserver->raw().hasArg("plain") || rescueWebserver->raw().arg("plain").length() == 0) {
        JsonDocument doc;

        doc["status"] = "error";
        doc["message"] = "Missing JSON body";

        String json;
        serializeJson(doc, json);

        rescueCors();
        rescueWebserver->raw().send(HTTP_CODE_BAD_REQUEST, "application/json", json);

        return;
    }

    String body = rescueWebserver->raw().arg("plain");
    JsonDocument ddoc;
    DeserializationError err = deserializeJson(ddoc, body);

    if (err) {
        JsonDocument doc;

        doc["status"] = "error";
        doc["message"] = "Invalid JSON";

        String json;
        serializeJson(doc, json);

        rescueCors();
        rescueWebserver->raw().send(HTTP_CODE_BAD_REQUEST, "application/json", json);

        return;
    }

    const char* newToken = ddoc["token"] | "";

    if (strlen(newToken) == 0) {
        JsonDocument doc;

        doc["status"] = "error";
        doc["message"] = "token field is required";

        String json;
        serializeJson(doc, json);

        rescueCors();
        rescueWebserver->raw().send(HTTP_CODE_BAD_REQUEST, "application/json", json);

        return;
    }

    configManager.setApiToken(newToken);
    configManager.save();

    JsonDocument doc;
    doc["status"] = "ok";
    doc["message"] = "Token reset successfully";

    String json;
    serializeJson(doc, json);

    rescueCors();
    rescueWebserver->raw().send(HTTP_CODE_OK, "application/json", json);

    Logger::info("API token reset via rescue mode", "RescueMode");
}

/**
 * @brief Handle POST /api/v1/rescue/reboot – reboot device immediately
 */
static void handleRescueReboot() {
    JsonDocument doc;

    doc["status"] = "ok";
    doc["message"] = "Rebooting...";

    String json;
    serializeJson(doc, json);

    RescueMode::markBootStable();

    rescueCors();
    rescueWebserver->raw().send(HTTP_CODE_OK, "application/json", json);

    delay(REBOOT_DELAY_MS);
    ESP.restart();  // NOLINT(readability-static-accessed-through-instance)
}

/**
 * @brief Handle POST /api/v1/rescue/ota – firmware upload
 *        Expects multipart/form-data with file field "firmware"
 */
static void handleRescueOtaUpload() {
    HTTPUpload& upload = rescueWebserver->raw().upload();

    if (upload.status == UPLOAD_FILE_START) {
        uint32_t maxSize =
            (ESP.getFreeSketchSpace() - OTA_OFFSET) & OTA_MASK;  // NOLINT(readability-static-accessed-through-instance)
        Logger::info("Rescue OTA upload started", "RescueMode");
        Update.begin(maxSize, U_FLASH);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        Update.write(upload.buf, upload.currentSize);
    } else if (upload.status == UPLOAD_FILE_END) {
        Update.end(true);
        Logger::info("Rescue OTA upload finished", "RescueMode");
    }
}

/**
 * @brief Handle POST /api/v1/rescue/ota – send JSON response and reboot if successful
 */
static void handleRescueOtaFinished() {
    JsonDocument doc;

    doc["status"] = "ok";
    doc["message"] = "OTA update successful, rebooting...";

    if (Update.hasError()) {
        doc["status"] = "error";
        doc["message"] = "OTA update failed";
    }

    String json;
    serializeJson(doc, json);

    rescueCors();
    rescueWebserver->raw().send(HTTP_CODE_OK, "application/json", json);

    if (!Update.hasError()) {
        delay(REBOOT_DELAY_MS);
        ESP.restart();  // NOLINT(readability-static-accessed-through-instance)
    }
}

/**
 * @brief Handle POST /api/v1/rescue/reset – reset rescue counters (RTC + persistent)
 */
static void handleRescueReset() {
    JsonDocument doc;

    // Reset RTC
    RtcBootData data{};
    data.magic = RTC_MAGIC;
    data.crashCount = 0;
    writeRtcBoot(data);

    // Reset persistent counter
    writeBootState(BootState{});

    doc["status"] = "ok";
    doc["message"] = "Rescue counters reset";

    String json;
    serializeJson(doc, json);

    rescueCors();
    rescueWebserver->raw().send(HTTP_CODE_OK, "application/json", json);

    Logger::info("Rescue counters reset via rescue API", "RescueMode");
}

/**
 * @brief Register rescue API endpoints (no auth)
 */
auto RescueMode::registerRescueApi() -> void {
    // GET /api/v1/rescue/status — debug info (no auth)
    rescueWebserver->raw().on("/api/v1/rescue/status", HTTP_GET, handleRescueStatus);

    // POST /api/v1/rescue/token — reset API token (no auth)
    rescueWebserver->raw().on("/api/v1/rescue/token", HTTP_POST, handleRescueTokenReset);

    // POST /api/v1/rescue/reboot — reboot device (no auth)
    rescueWebserver->raw().on("/api/v1/rescue/reboot", HTTP_POST, handleRescueReboot);

    // POST /api/v1/rescue/reset — reset rescue counters (no auth)
    rescueWebserver->raw().on("/api/v1/rescue/reset", HTTP_POST, handleRescueReset);

    // POST /api/v1/rescue/ota — firmware upload (no auth)
    rescueWebserver->raw().on("/api/v1/rescue/ota", HTTP_POST, handleRescueOtaFinished, handleRescueOtaUpload);

    // CORS preflight
    rescueWebserver->raw().onNotFound([]() {
        if (rescueWebserver->raw().method() == HTTP_OPTIONS) {
            rescueCors();
            rescueWebserver->raw().send(HTTP_CODE_OK);
        } else {
            rescueWebserver->raw().send(HTTP_CODE_NOT_FOUND, "text/plain", "Not found");
        }
    });

    Logger::info("Rescue API endpoints registered", "RescueMode");
}
