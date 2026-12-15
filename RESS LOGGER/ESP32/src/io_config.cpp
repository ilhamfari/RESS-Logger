#include "io_config.h"
#include <LittleFS.h>

namespace {
constexpr uint32_t STORAGE_MAGIC = 0x494F4331UL;  // IOC1
constexpr char CONFIG_FILE[] = "/io1.bin";
constexpr char TEMP_FILE[] = "/io1.tmp";

struct StoredIo {
    uint32_t magic;
    uint16_t size;
    IoSystemConfig config;
    uint32_t checksum;
};

uint32_t checksumBytes(const uint8_t *data, size_t size) {
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 16777619UL;
    return h;
}

bool keyValid(const char *s) {
    const size_t n = strnlen(s, MODBUS_KEY_LENGTH);
    if (n == 0 || n >= MODBUS_KEY_LENGTH || s[0] < 'a' || s[0] > 'z') return false;
    for (size_t i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return false;
    return true;
}

/* False for NaN and infinity too. */
bool inRange(float v, float low, float high) { return v >= low && v <= high; }
}  // namespace

void IoConfigManager::resetDefaults(IoSystemConfig &cfg) {
    static const char *const keys[IO_COUNT] = {"ai1", "ai2", "ai3", "ai4", "di1", "di2"};
    static const char *const labels[IO_COUNT] = {"Analog input 1", "Analog input 2", "Analog input 3",
                                                 "Analog input 4", "Digital input 1", "Digital input 2"};
    memset(&cfg, 0, sizeof(cfg));
    for (uint8_t i = 0; i < IO_COUNT; ++i) {
        IoChannelConfig &c = cfg.channel[i];
        const bool analog = i < IO_AI_COUNT;
        strlcpy(c.key, keys[i], sizeof(c.key));
        strlcpy(c.label, labels[i], sizeof(c.label));
        c.high = analog ? 10.0f : 0.0f;
        c.decimals = analog ? 2 : 0;
        c.param = analog ? 250.0f : 1.0f;
    }
}

bool IoConfigManager::anyEnabled(const IoSystemConfig &cfg) {
    for (const IoChannelConfig &c : cfg.channel)
        if (c.mode != IO_MODE_OFF) return true;
    return false;
}

bool IoConfigManager::validate(const IoSystemConfig &cfg, String &reason) {
    for (uint8_t i = 0; i < IO_COUNT; ++i) {
        const IoChannelConfig &c = cfg.channel[i];
        if (c.mode == IO_MODE_OFF) continue;
        const bool analog = i < IO_AI_COUNT;
        const String name = analog ? "AI" + String(i + 1) + ": " : "DI" + String(i - IO_AI_COUNT + 1) + ": ";
        if (c.mode > 2 || c.invert > 1) { reason = name + "invalid mode"; return false; }
        if (!keyValid(c.key)) { reason = name + "key must be a-z, 0-9 or _, starting with a letter"; return false; }
        for (uint8_t j = 0; j < i; ++j) {
            if (cfg.channel[j].mode != IO_MODE_OFF && strcmp(cfg.channel[j].key, c.key) == 0) {
                reason = name + "the key is used twice";
                return false;
            }
        }
        if (analog) {
            if (c.decimals > 4) { reason = name + "decimals must be 0..4"; return false; }
            if (!inRange(c.low, -1.0e9f, 1.0e9f) || !inRange(c.high, -1.0e9f, 1.0e9f)) {
                reason = name + "check the low and high values";
                return false;
            }
            if (c.mode == IO_MODE_CURRENT && !inRange(c.param, 10.0f, 1000.0f)) {
                reason = name + "the shunt must be 10..1000 ohm";
                return false;
            }
        } else if (c.mode == IO_MODE_COUNTER) {
            if (c.decimals > 3) { reason = name + "decimals must be 0..3"; return false; }
            if (!inRange(c.param, 0.001f, 1.0e6f)) {
                reason = name + "pulses per unit must be 0.001..1000000";
                return false;
            }
        }
    }
    reason = "OK";
    return true;
}

void IoConfigManager::load(IoSystemConfig &cfg) {
    static StoredIo stored;
    String reason;
    memset(&stored, 0, sizeof(stored));
    if (LittleFS.begin(true) && LittleFS.exists(CONFIG_FILE)) {
        File file = LittleFS.open(CONFIG_FILE, "r");
        const bool read = file && file.read(reinterpret_cast<uint8_t *>(&stored), sizeof(stored)) == sizeof(stored);
        if (file) file.close();
        if (read && stored.magic == STORAGE_MAGIC && stored.size == sizeof(stored) &&
            stored.checksum == checksumBytes(reinterpret_cast<const uint8_t *>(&stored.config),
                                             sizeof(stored.config)) &&
            validate(stored.config, reason)) {
            cfg = stored.config;
            return;
        }
        Serial.println("[IO-CFG] Stored input setup is damaged: all inputs off");
    }
    resetDefaults(cfg);
}

bool IoConfigManager::save(const IoSystemConfig &cfg) {
    static StoredIo stored;
    String reason;
    if (!validate(cfg, reason) || !LittleFS.begin(true)) return false;
    memset(&stored, 0, sizeof(stored));
    stored.magic = STORAGE_MAGIC;
    stored.size = sizeof(stored);
    stored.config = cfg;
    stored.checksum = checksumBytes(reinterpret_cast<const uint8_t *>(&stored.config), sizeof(stored.config));

    /* Write beside the old file, then swap: a power cut keeps the old one. */
    File file = LittleFS.open(TEMP_FILE, "w");
    if (!file) return false;
    const size_t n = file.write(reinterpret_cast<const uint8_t *>(&stored), sizeof(stored));
    file.close();
    return n == sizeof(stored) && LittleFS.rename(TEMP_FILE, CONFIG_FILE);
}
