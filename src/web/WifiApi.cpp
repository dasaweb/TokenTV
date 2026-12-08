// SPDX-License-Identifier: GPL-3.0-or-later
#include "web/WifiApi.h"

#include <ArduinoJson.h>
#include <cstring>

#include "config/ConfigManager.h"
#include "web/Api.h"
#include "web/WifiPage.h"
#include "wireless/WiFiManager.h"

extern ConfigManager configManager;

namespace {
constexpr size_t MAX_SSID_LEN = 32;
constexpr size_t MIN_PASSWORD_LEN = 8;
constexpr size_t MAX_PASSWORD_LEN = 64;

void sendJson(Webserver* webserver, int code, const JsonDocument& doc) {
    String json;
    serializeJson(doc, json);
    setCorsHeaders(webserver);
    webserver->raw().send(code, "application/json", json);
}

void sendError(Webserver* webserver, int code, const char* message) {
    JsonDocument doc;
    doc["status"] = "error";
    doc["message"] = message;
    sendJson(webserver, code, doc);
}

auto parseBody(Webserver* webserver, JsonDocument& doc) -> bool {
    if (!webserver->raw().hasArg("plain")) {
        return false;
    }
    return !deserializeJson(doc, webserver->raw().arg("plain"));
}

// Saved networks without passwords, plus the one the device is connected to
void putSaved(JsonDocument& doc) {
    JsonArray list = doc["networks"].to<JsonArray>();
    for (const auto& entry : configManager.wifiNetworks()) {
        if (entry.ssid.empty()) {
            continue;
        }
        JsonObject obj = list.add<JsonObject>();
        obj["ssid"] = entry.ssid.c_str();
        obj["open"] = entry.password.empty();
    }
    doc["max"] = ConfigManager::MAX_WIFI;
    doc["connected"] = WiFiManager::isConnected() ? WiFiManager::getConnectedSSID() : String();
}

void handleWifiPage(Webserver* webserver) { webserver->raw().send_P(HTTP_CODE_OK, "text/html", WIFI_PAGE_HTML); }

void handleSavedGet(Webserver* webserver) {
    if (!requireBearerToken(webserver)) {
        return;
    }
    JsonDocument doc;
    doc["status"] = "ok";
    putSaved(doc);
    sendJson(webserver, HTTP_CODE_OK, doc);
}

// Adds a network (or updates its password) without connecting, e.g. for a place the device moves to later
void handleSavedAdd(Webserver* webserver) {
    if (!requireBearerToken(webserver)) {
        return;
    }
    JsonDocument body;
    if (!parseBody(webserver, body) || !body["ssid"].is<const char*>()) {
        sendError(webserver, HTTP_CODE_BAD_REQUEST, "missing ssid");
        return;
    }
    const char* ssid = body["ssid"];
    const char* password = body["password"] | "";
    const size_t ssidLen = strlen(ssid);
    const size_t passLen = strlen(password);
    if (ssidLen == 0 || ssidLen > MAX_SSID_LEN) {
        sendError(webserver, HTTP_CODE_BAD_REQUEST, "ssid must be 1..32 bytes");
        return;
    }
    if (passLen != 0 && (passLen < MIN_PASSWORD_LEN || passLen > MAX_PASSWORD_LEN)) {
        sendError(webserver, HTTP_CODE_BAD_REQUEST, "password must be empty or 8..64 characters");
        return;
    }
    if (!configManager.rememberWifi(ssid, password)) {
        sendError(webserver, HTTP_CODE_BAD_REQUEST, "saved network list full");
        return;
    }
    if (!configManager.save()) {
        sendError(webserver, HTTP_CODE_INTERNAL_ERROR, "Failed to save config");
        return;
    }
    JsonDocument doc;
    doc["status"] = "ok";
    putSaved(doc);
    sendJson(webserver, HTTP_CODE_OK, doc);
}

// Removes a saved network. The current connection stays up until the next reboot.
void handleSavedForget(Webserver* webserver) {
    if (!requireBearerToken(webserver)) {
        return;
    }
    JsonDocument body;
    if (!parseBody(webserver, body) || !body["ssid"].is<const char*>()) {
        sendError(webserver, HTTP_CODE_BAD_REQUEST, "missing ssid");
        return;
    }
    if (!configManager.forgetWifi(body["ssid"].as<const char*>())) {
        sendError(webserver, HTTP_CODE_NOT_FOUND, "network not saved");
        return;
    }
    if (!configManager.save()) {
        sendError(webserver, HTTP_CODE_INTERNAL_ERROR, "Failed to save config");
        return;
    }
    JsonDocument doc;
    doc["status"] = "ok";
    putSaved(doc);
    sendJson(webserver, HTTP_CODE_OK, doc);
}
}  // namespace

/**
 * @brief Register the Wi-Fi page and the saved network endpoints
 * @param webserver Pointer to the Webserver instance
 *
 * @return void
 */
void registerWifiEndpoints(Webserver* webserver) {
    // Served from flash, like /claude, so it works without a filesystem update
    webserver->raw().on("/wifi.html", HTTP_GET, [webserver]() { handleWifiPage(webserver); });

    // @openapi {get} /wifi/saved version=v1 group=WiFi summary="List saved WiFi networks (up to 3, no passwords)"
    // requiresAuth=true responses=200:application/json,401:application/json
    webserver->raw().on("/api/v1/wifi/saved", HTTP_GET, [webserver]() { handleSavedGet(webserver); });

    // @openapi {post} /wifi/saved version=v1 group=WiFi summary="Save a WiFi network without connecting"
    // requiresAuth=true requestBody=application/json requestBodySchema=ssid:string,password:string
    // example={"ssid":"MyNetwork","password":"secret123"}
    // responses=200:application/json,400:application/json,401:application/json
    webserver->raw().on("/api/v1/wifi/saved", HTTP_POST, [webserver]() { handleSavedAdd(webserver); });

    // @openapi {post} /wifi/forget version=v1 group=WiFi summary="Remove a saved WiFi network" requiresAuth=true
    // requestBody=application/json requestBodySchema=ssid:string example={"ssid":"MyNetwork"}
    // responses=200:application/json,400:application/json,401:application/json,404:application/json
    webserver->raw().on("/api/v1/wifi/forget", HTTP_POST, [webserver]() { handleSavedForget(webserver); });
}
