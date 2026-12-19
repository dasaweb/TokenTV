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

#include <array>
#include <EEPROM.h>
#include <Logger.h>
#include <ESP8266WiFi.h>
#include <user_interface.h>
#include <BearSSLHelpers.h>
#include <LittleFS.h>
#include <algorithm>
#include <memory>

#include "config/SecureStorage.h"

static const std::array<uint8_t, 4> NVS_MAGIC = {{'N', 'V', 'S', '1'}};
static constexpr uint8_t LEN_SHIFT = 8;
static constexpr uint8_t LEN_HIGH_IDX = 4;
static constexpr uint8_t LEN_LOW_IDX = 5;
static constexpr uint8_t LEN_MASK = 0xFF;
static constexpr size_t KEY_LEN = 32;
static constexpr size_t HEADER_SIZE = 6;  // 4 bytes magic + 2 bytes length
static constexpr const char* BACKUP_PATH = "/secure.bak";
static constexpr const char* BACKUP_TMP_PATH = "/secure.tmp";

static String kvSalt;

/**
 * @brief Keeps the EEPROM RAM mirror allocated only while it is used (frees 2 KB heap otherwise)
 */
class EepromSession {
   public:
    explicit EepromSession(size_t size) { EEPROM.begin(static_cast<int>(size)); }
    ~EepromSession() { EEPROM.end(); }
    EepromSession(const EepromSession&) = delete;
    auto operator=(const EepromSession&) -> EepromSession& = delete;
};

/**
 * @brief Set the public salt used in key derivation
 *
 * @param salt The public salt string
 */
void SecureStorage::setSalt(const String& salt) { kvSalt = salt; }

/**
 * @brief Derive the obfuscation key from device-unique parameters and public salt
 *
 * @param out32 Output buffer for the 32-byte derived key
 *
 * @returns void
 */
static void deriveKey(uint8_t* out32) {
    String mac = WiFi.macAddress();
    uint32_t chip = system_get_chip_id();

    String input = mac + String(chip) + kvSalt;

    br_sha256_context ctx;
    br_sha256_init(&ctx);
    br_sha256_update(&ctx, (const unsigned char*)input.c_str(), input.length());
    br_sha256_out(&ctx, out32);
}

SecureStorage::SecureStorage(size_t eepromSize) : _eepromSize(eepromSize), _doc() {}

/**
 * @brief Initialize the EEPROM-backed NVS and load any existing data
 *
 * EEPROM is one flash sector that is erased and rewritten on every put. A power cut in between leaves it empty, so
 * every successful write is mirrored to a LittleFS file. If the EEPROM is unreadable at boot, the mirror restores it.
 *
 * @return true on success false on failure
 */
auto SecureStorage::begin() -> bool {
    Logger::info("EEPROM init start", "SecureStorage");

    if (loadToMemory()) {
        _ready = true;

        // Create the mirror on devices that predate it, and repair it after a power cut between EEPROM and file write
        String payload;
        if (buildImage(payload) && !backupMatches(payload)) {
            writeBackup(payload);
        }

        return true;
    }

    if (loadFromBackup()) {
        Logger::warn("EEPROM data lost, restored from LittleFS backup", "SecureStorage");
        _ready = true;
        flushToEEPROM();

        return true;
    }

    Logger::warn("No existing NVS data found, initializing new storage", "SecureStorage");
    _doc.clear();

    if (!flushToEEPROM()) {
        Logger::error("Failed to initialize NVS in EEPROM", "SecureStorage");
        _ready = false;

        return false;
    }

    _ready = true;

    return true;
}

/**
 * @brief Check the header of an NVS image (EEPROM or backup file)
 *
 * The layout is:
 *
 * - bytes 0..3: magic ('N','V','S','x'), x represents version
 *
 * - bytes 4..5: payload length (big-endian)
 *
 * - bytes 6..(6+len-1): obfuscated JSON payload
 *
 * @return true and the payload length if the header is valid
 */
static auto checkHeader(const std::array<uint8_t, HEADER_SIZE>& header, size_t payloadMax, uint16_t& len) -> bool {
    for (size_t i = 0; i < NVS_MAGIC.size(); ++i) {
        if (header[i] != NVS_MAGIC[i]) {
            return false;
        }
    }

    len = (static_cast<uint16_t>(header[LEN_HIGH_IDX]) << LEN_SHIFT) | static_cast<uint16_t>(header[LEN_LOW_IDX]);

    return len != 0 && len <= payloadMax;
}

/**
 * @brief De-obfuscate a payload in place and parse it into the in-memory JSON document
 *
 * @return true on success false on failure
 */
auto SecureStorage::parsePayload(char* buf, uint16_t len) -> bool {
    std::array<uint8_t, KEY_LEN> key;
    deriveKey(key.data());
    for (uint16_t i = 0; i < len; ++i) {
        buf[i] ^= key[static_cast<size_t>(i) % KEY_LEN];
    }

    DeserializationError err = deserializeJson(_doc, buf, len);

    if (err) {
        Logger::warn(String("Failed to parse NVS JSON: " + String(err.c_str())).c_str(), "SecureStorage");
        _doc.clear();

        return false;
    }

    return true;
}

/**
 * @brief Load existing NVS data from EEPROM into the in-memory JSON document
 *
 * @return true on success false on failure
 */
auto SecureStorage::loadToMemory() -> bool {
    if (_eepromSize <= HEADER_SIZE) {
        return false;
    }

    const EepromSession session(_eepromSize);

    std::array<uint8_t, HEADER_SIZE> header{};
    for (size_t i = 0; i < HEADER_SIZE; ++i) {
        header[i] = EEPROM.read(static_cast<int>(i));
    }

    uint16_t len = 0;
    if (!checkHeader(header, _eepromSize - HEADER_SIZE, len)) {
        Logger::warn("No valid NVS data in EEPROM", "SecureStorage");

        return false;
    }

    std::unique_ptr<char[]> buf(new char[len + 1]);
    for (uint16_t i = 0; i < len; ++i) {
        buf[i] = static_cast<char>(EEPROM.read(static_cast<int>(HEADER_SIZE + i)));
    }
    buf[len] = '\0';

    if (!parsePayload(buf.get(), len)) {
        return false;
    }

    Logger::info("NVS data loaded from EEPROM", "SecureStorage");

    return true;
}

/**
 * @brief Load NVS data from the LittleFS mirror into the in-memory JSON document
 *
 * @return true on success false on failure
 */
auto SecureStorage::loadFromBackup() -> bool {
    File file = LittleFS.open(BACKUP_PATH, "r");
    if (!file) {
        return false;
    }

    std::array<uint8_t, HEADER_SIZE> header{};
    uint16_t len = 0;
    if (file.read(header.data(), HEADER_SIZE) != HEADER_SIZE || !checkHeader(header, _eepromSize - HEADER_SIZE, len)) {
        Logger::warn("LittleFS NVS backup is invalid", "SecureStorage");
        file.close();

        return false;
    }

    std::unique_ptr<char[]> buf(new char[len + 1]);
    const size_t got = file.read(reinterpret_cast<uint8_t*>(buf.get()), len);
    file.close();
    buf[len] = '\0';

    if (got != len) {
        Logger::warn("LittleFS NVS backup is truncated", "SecureStorage");

        return false;
    }

    return parsePayload(buf.get(), len);
}

/**
 * @brief Serialize and obfuscate the in-memory JSON document
 *
 * @param payload Receives the obfuscated bytes (may contain NUL bytes, use length())
 *
 * @return true on success false if the document does not fit
 */
auto SecureStorage::buildImage(String& payload) -> bool {
    const size_t payloadMax = _eepromSize - HEADER_SIZE;
    payload.reserve(static_cast<unsigned int>(payloadMax));
    const size_t written = serializeJson(_doc, payload);

    if (written == 0 || written > payloadMax) {
        Logger::error("Serialized NVS too large for EEPROM", "SecureStorage");

        return false;
    }

    std::array<uint8_t, KEY_LEN> key;
    deriveKey(key.data());
    char* bytes = payload.begin();
    for (size_t i = 0; i < written; ++i) {
        bytes[i] = static_cast<char>(static_cast<uint8_t>(bytes[i]) ^ key[i % KEY_LEN]);
    }

    return true;
}

static auto makeHeader(size_t len) -> std::array<uint8_t, HEADER_SIZE> {
    std::array<uint8_t, HEADER_SIZE> header{};
    std::copy(NVS_MAGIC.begin(), NVS_MAGIC.end(), header.begin());
    header[LEN_HIGH_IDX] = static_cast<uint8_t>((len >> LEN_SHIFT) & LEN_MASK);
    header[LEN_LOW_IDX] = static_cast<uint8_t>(len & LEN_MASK);

    return header;
}

/**
 * @brief Write an obfuscated payload to the LittleFS mirror (temp file + rename, so a power cut keeps the old one)
 *
 * @return true on success false on failure (e.g. no LittleFS)
 */
auto SecureStorage::writeBackup(const String& payload) -> bool {
    File file = LittleFS.open(BACKUP_TMP_PATH, "w");
    if (!file) {
        Logger::warn("Cannot write LittleFS NVS backup", "SecureStorage");

        return false;
    }

    const auto header = makeHeader(payload.length());
    const bool ok = file.write(header.data(), HEADER_SIZE) == HEADER_SIZE &&
                    file.write(reinterpret_cast<const uint8_t*>(payload.c_str()), payload.length()) == payload.length();
    file.close();

    if (!ok || !LittleFS.rename(BACKUP_TMP_PATH, BACKUP_PATH)) {
        Logger::warn("Failed to write LittleFS NVS backup", "SecureStorage");
        LittleFS.remove(BACKUP_TMP_PATH);

        return false;
    }

    return true;
}

/**
 * @brief Check whether the LittleFS mirror holds exactly this payload
 */
auto SecureStorage::backupMatches(const String& payload) -> bool {
    File file = LittleFS.open(BACKUP_PATH, "r");
    if (!file) {
        return false;
    }

    bool same = file.size() == HEADER_SIZE + payload.length();
    if (same) {
        std::array<uint8_t, HEADER_SIZE> header{};
        same = file.read(header.data(), HEADER_SIZE) == HEADER_SIZE && header == makeHeader(payload.length());
    }

    const auto* expected = reinterpret_cast<const uint8_t*>(payload.c_str());
    std::array<uint8_t, KEY_LEN> chunk{};
    size_t pos = 0;
    while (same && pos < payload.length()) {
        const size_t want = std::min(chunk.size(), static_cast<size_t>(payload.length()) - pos);
        same = file.read(chunk.data(), want) == want && memcmp(chunk.data(), expected + pos, want) == 0;
        pos += want;
    }
    file.close();

    return same;
}

/**
 * @brief Flush the in-memory JSON document to EEPROM and its LittleFS mirror
 *
 * @return true on success false on failure
 */
auto SecureStorage::flushToEEPROM() -> bool {
    String payload;
    if (!buildImage(payload)) {
        return false;
    }

    {
        const EepromSession session(_eepromSize);

        const auto header = makeHeader(payload.length());
        for (size_t i = 0; i < HEADER_SIZE; ++i) {
            EEPROM.write(static_cast<int>(i), header[i]);
        }

        const auto* bytes = reinterpret_cast<const uint8_t*>(payload.c_str());
        for (size_t i = 0; i < payload.length(); ++i) {
            EEPROM.write(static_cast<int>(HEADER_SIZE + i), bytes[i]);
        }

        if (!EEPROM.commit()) {
            Logger::error("EEPROM commit failed", "SecureStorage");

            return false;
        }
    }

    // EEPROM first: a power cut between both writes leaves a valid EEPROM, and begin() repairs the mirror
    writeBackup(payload);

    Logger::info(("NVS commit success size " + String(payload.length())).c_str(), "SecureStorage");

    return true;
}

/**
 * @brief Store a key/value pair in the secure NVS
 *
 * @param key The key to set
 * @param value The string value to store
 * @return true on success false otherwise
 */
auto SecureStorage::put(const char* key, const char* value) -> bool {
    if (!_ready) {
        if (!begin()) {
            Logger::error("SecureStorage not initialized", "SecureStorage");
            return false;
        };
    }

    _doc[key] = value;

    return flushToEEPROM();
}

/**
 * @brief Remove a key from the NVS store
 *
 * @param key The key to remove
 *
 * @return true on success false otherwise
 */
auto SecureStorage::remove(const char* key) -> bool {
    if (!_ready) {
        if (!begin()) {
            return false;
        }
    }

    _doc.remove(key);

    return flushToEEPROM();
}

/**
 * @brief Retrieve a string value from NVS
 *
 * @param key The key to read
 * @param defaultValue Value to return if key missing (optional)
 *
 * @return String containing the stored value or default
 */
auto SecureStorage::get(const char* key, const char* defaultValue) -> String {
    if (!_ready) {
        if (!begin()) {
            return defaultValue != nullptr ? String(defaultValue) : String();
        }
    }

    if (_doc[key].isNull()) {
        return defaultValue != nullptr ? String(defaultValue) : String();
    }

    const char* valuePtr = _doc[key];

    return valuePtr != nullptr ? String(valuePtr) : (defaultValue != nullptr ? String(defaultValue) : String());
}
