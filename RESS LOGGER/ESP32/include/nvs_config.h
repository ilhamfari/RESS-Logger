#pragma once

#include <Arduino.h>

struct SystemConfig {
    char wifi_ssid[64];
    char wifi_pass[64];
    bool wifi_enabled;     // false: do not connect to the router (the setup access point stays on)

    char mqtt_server[128];
    uint16_t mqtt_port;
    char board_id[32];
    char mqtt_user[64];
    char mqtt_pass[64];

    uint16_t send_interval_min;
    bool goodwe_enabled;
    int16_t tz_minutes;

    char topic_telemetry[128];
    char topic_status[128];
    char topic_cmd[128];

    char ota_manifest_url[384];

    /* 4G / LTE (EC200) */
    uint8_t link_mode;     // LINK_* in config.h
    bool apn_auto;
    uint8_t apn_auth;      // APN_AUTH_*
    char apn[48];
    char apn_user[32];
    char apn_pass[32];

    /* The gateway's own address on the Ethernet cable (the web page and MQTT use it). Not the address of
     * the STM32's Ethernet chip, which is stored in the STM32. */
    uint8_t eth_mode;      // 0 = DHCP, 1 = fixed address
    char eth_ip[16];
    char eth_mask[16];
    char eth_gw[16];
    char eth_dns[16];

    /* Counts the saves the user made on the web page. 0 = never saved, never
     * restored: the factory defaults. It decides which copy is newer, this one
     * or the backup in the STM32 EEPROM (see restore.h). Not in the web page. */
    uint32_t revision;
};

class NVSConfigManager {
public:
    static void init();
    static bool loadConfig(SystemConfig &cfg);
    static bool saveConfig(const SystemConfig &cfg);
    static void resetDefaults(SystemConfig &cfg);
    static void updateDerivedTopics(SystemConfig &cfg);

    /* True if the last loadConfig() found an empty NVS (a new ESP32). */
    static bool createdDefaults();
    /* False for an ESP32 that never switched a relay: it must not tell the STM32
     * "all off" at boot. */
    static bool hasRelayStates();

    /* Small yes/no marks kept in NVS (a key of at most 15 characters). */
    static bool getFlag(const char *key);
    static void setFlag(const char *key, bool value);

    static void saveRelayState(uint8_t ch, uint8_t state);
    static void loadRelayStates(uint8_t &r1, uint8_t &r2, uint8_t &r3, uint8_t &r4);
    static uint8_t getRelayState(uint8_t ch);
};
