#include "nvs_config.h"
#include "config.h"
#include <Preferences.h>

static Preferences s_prefs;
static const char *PREF_NAMESPACE = "ress_cfg";
static bool s_created = false;

void NVSConfigManager::updateDerivedTopics(SystemConfig &cfg) {
    if (strlen(cfg.topic_telemetry) == 0) {
        snprintf(cfg.topic_telemetry, sizeof(cfg.topic_telemetry), "ress/%s/telemetry", cfg.board_id);
    }
    if (strlen(cfg.topic_status) == 0) {
        snprintf(cfg.topic_status, sizeof(cfg.topic_status), "ress/%s/status", cfg.board_id);
    }
    if (strlen(cfg.topic_cmd) == 0) {
        snprintf(cfg.topic_cmd, sizeof(cfg.topic_cmd), "ress/%s/cmd", cfg.board_id);
    }
}

void NVSConfigManager::resetDefaults(SystemConfig &cfg) {
    memset(&cfg, 0, sizeof(SystemConfig));
    strlcpy(cfg.wifi_ssid, DEFAULT_WIFI_SSID, sizeof(cfg.wifi_ssid));
    strlcpy(cfg.wifi_pass, DEFAULT_WIFI_PASS, sizeof(cfg.wifi_pass));
    cfg.wifi_enabled = true;

    strlcpy(cfg.mqtt_server, DEFAULT_MQTT_SERVER, sizeof(cfg.mqtt_server));
    cfg.mqtt_port = DEFAULT_MQTT_PORT;
    strlcpy(cfg.board_id, DEFAULT_BOARD_ID, sizeof(cfg.board_id));
    strlcpy(cfg.mqtt_user, DEFAULT_MQTT_USER, sizeof(cfg.mqtt_user));
    strlcpy(cfg.mqtt_pass, DEFAULT_MQTT_PASS, sizeof(cfg.mqtt_pass));

    cfg.send_interval_min = DEFAULT_INTERVAL_MIN;
    cfg.goodwe_enabled = true;
    cfg.tz_minutes = DEFAULT_TZ_MINUTES;
    strlcpy(cfg.ota_manifest_url, DEFAULT_OTA_MANIFEST_URL, sizeof(cfg.ota_manifest_url));
    cfg.link_mode = DEFAULT_LINK_MODE;
    cfg.apn_auto = true;
    cfg.apn_auth = APN_AUTH_NONE;
    updateDerivedTopics(cfg);
}

void NVSConfigManager::init() {
    s_prefs.begin(PREF_NAMESPACE, false);
}

bool NVSConfigManager::loadConfig(SystemConfig &cfg) {
    init();
    if (!s_prefs.isKey("initialized")) {
        resetDefaults(cfg);
        saveConfig(cfg);
        s_created = true;
        return true;
    }

    s_prefs.getString("w_ssid", cfg.wifi_ssid, sizeof(cfg.wifi_ssid));
    s_prefs.getString("w_pass", cfg.wifi_pass, sizeof(cfg.wifi_pass));
    cfg.wifi_enabled = s_prefs.getBool("wifi_on", true);   // not there before: on
    cfg.eth_mode = s_prefs.getUChar("e_mode", 0);           // not there before: DHCP
    s_prefs.getString("e_ip", cfg.eth_ip, sizeof(cfg.eth_ip));
    s_prefs.getString("e_mask", cfg.eth_mask, sizeof(cfg.eth_mask));
    s_prefs.getString("e_gw", cfg.eth_gw, sizeof(cfg.eth_gw));
    s_prefs.getString("e_dns", cfg.eth_dns, sizeof(cfg.eth_dns));

    s_prefs.getString("m_srv", cfg.mqtt_server, sizeof(cfg.mqtt_server));
    cfg.mqtt_port = s_prefs.getUShort("m_port", DEFAULT_MQTT_PORT);
    s_prefs.getString("m_bid", cfg.board_id, sizeof(cfg.board_id));
    s_prefs.getString("m_usr", cfg.mqtt_user, sizeof(cfg.mqtt_user));
    s_prefs.getString("m_pwd", cfg.mqtt_pass, sizeof(cfg.mqtt_pass));

    cfg.send_interval_min = s_prefs.getUShort("interval", DEFAULT_INTERVAL_MIN);
    cfg.goodwe_enabled = s_prefs.getBool("gw_enable", true);
    cfg.tz_minutes = s_prefs.getShort("tz", DEFAULT_TZ_MINUTES);
    if (cfg.send_interval_min == 0) {
        cfg.send_interval_min = 1;
    }

    s_prefs.getString("t_tele", cfg.topic_telemetry, sizeof(cfg.topic_telemetry));
    s_prefs.getString("t_stat", cfg.topic_status, sizeof(cfg.topic_status));
    s_prefs.getString("t_cmd", cfg.topic_cmd, sizeof(cfg.topic_cmd));

    s_prefs.getString("ota_manifest", cfg.ota_manifest_url, sizeof(cfg.ota_manifest_url));

    /* A board updated from older firmware has none of these keys: defaults apply. */
    cfg.link_mode = s_prefs.getUChar("lk_mode", DEFAULT_LINK_MODE);
    if (cfg.link_mode > LINK_LTE_ONLY) cfg.link_mode = DEFAULT_LINK_MODE;
    cfg.apn_auto = s_prefs.getBool("apn_auto", true);
    cfg.apn_auth = s_prefs.getUChar("apn_auth", APN_AUTH_NONE);
    if (cfg.apn_auth > APN_AUTH_CHAP) cfg.apn_auth = APN_AUTH_NONE;
    s_prefs.getString("apn", cfg.apn, sizeof(cfg.apn));
    s_prefs.getString("apn_usr", cfg.apn_user, sizeof(cfg.apn_user));
    s_prefs.getString("apn_pwd", cfg.apn_pass, sizeof(cfg.apn_pass));

    if (strlen(cfg.wifi_ssid) == 0) strlcpy(cfg.wifi_ssid, DEFAULT_WIFI_SSID, sizeof(cfg.wifi_ssid));
    if (strlen(cfg.wifi_pass) == 0) strlcpy(cfg.wifi_pass, DEFAULT_WIFI_PASS, sizeof(cfg.wifi_pass));
    if (strlen(cfg.mqtt_server) == 0) strlcpy(cfg.mqtt_server, DEFAULT_MQTT_SERVER, sizeof(cfg.mqtt_server));
    if (cfg.mqtt_port == 0) cfg.mqtt_port = DEFAULT_MQTT_PORT;
    if (strlen(cfg.board_id) == 0) strlcpy(cfg.board_id, DEFAULT_BOARD_ID, sizeof(cfg.board_id));
    if (strlen(cfg.mqtt_user) == 0) strlcpy(cfg.mqtt_user, DEFAULT_MQTT_USER, sizeof(cfg.mqtt_user));
    if (strlen(cfg.mqtt_pass) == 0) strlcpy(cfg.mqtt_pass, DEFAULT_MQTT_PASS, sizeof(cfg.mqtt_pass));

    /* Firmware from before the backup has no revision key. Its settings were
     * made by the user, so they count as saved once. */
    cfg.revision = s_prefs.isKey("s_rev") ? s_prefs.getUInt("s_rev", 0) : 1;

    updateDerivedTopics(cfg);
    return true;
}

bool NVSConfigManager::createdDefaults() { return s_created; }

bool NVSConfigManager::hasRelayStates() {
    init();
    return s_prefs.isKey("r1") || s_prefs.isKey("r2") || s_prefs.isKey("r3") || s_prefs.isKey("r4");
}

bool NVSConfigManager::getFlag(const char *key) {
    init();
    return s_prefs.getBool(key, false);
}

void NVSConfigManager::setFlag(const char *key, bool value) {
    init();
    if (s_prefs.getBool(key, false) != value) s_prefs.putBool(key, value);
}

bool NVSConfigManager::saveConfig(const SystemConfig &cfg) {
    init();
    s_prefs.putBool("initialized", true);
    s_prefs.putString("w_ssid", cfg.wifi_ssid);
    s_prefs.putString("w_pass", cfg.wifi_pass);
    s_prefs.putBool("wifi_on", cfg.wifi_enabled);
    s_prefs.putUChar("e_mode", cfg.eth_mode);
    s_prefs.putString("e_ip", cfg.eth_ip);
    s_prefs.putString("e_mask", cfg.eth_mask);
    s_prefs.putString("e_gw", cfg.eth_gw);
    s_prefs.putString("e_dns", cfg.eth_dns);

    s_prefs.putString("m_srv", cfg.mqtt_server);
    s_prefs.putUShort("m_port", cfg.mqtt_port);
    s_prefs.putString("m_bid", cfg.board_id);
    s_prefs.putString("m_usr", cfg.mqtt_user);
    s_prefs.putString("m_pwd", cfg.mqtt_pass);

    const bool stored = s_prefs.putUShort("interval", cfg.send_interval_min) == sizeof(uint16_t);
    s_prefs.putBool("gw_enable", cfg.goodwe_enabled);
    s_prefs.putShort("tz", cfg.tz_minutes);

    s_prefs.putString("t_tele", cfg.topic_telemetry);
    s_prefs.putString("t_stat", cfg.topic_status);
    s_prefs.putString("t_cmd", cfg.topic_cmd);

    s_prefs.putString("ota_manifest", cfg.ota_manifest_url);

    s_prefs.putUChar("lk_mode", cfg.link_mode);
    s_prefs.putBool("apn_auto", cfg.apn_auto);
    s_prefs.putUChar("apn_auth", cfg.apn_auth);
    s_prefs.putString("apn", cfg.apn);
    s_prefs.putString("apn_usr", cfg.apn_user);
    s_prefs.putString("apn_pwd", cfg.apn_pass);
    s_prefs.putUInt("s_rev", cfg.revision);

    return stored;
}

void NVSConfigManager::saveRelayState(uint8_t ch, uint8_t state) {
    if (ch < 1 || ch > 4) return;
    init();
    char key[4];
    snprintf(key, sizeof(key), "r%u", ch);
    s_prefs.putUChar(key, state ? 1 : 0);
    Serial.printf("[NVS] Saved relay %u state: %u\r\n", ch, state ? 1 : 0);
}

void NVSConfigManager::loadRelayStates(uint8_t &r1, uint8_t &r2, uint8_t &r3, uint8_t &r4) {
    init();
    r1 = s_prefs.getUChar("r1", 0);
    r2 = s_prefs.getUChar("r2", 0);
    r3 = s_prefs.getUChar("r3", 0);
    r4 = s_prefs.getUChar("r4", 0);
}

uint8_t NVSConfigManager::getRelayState(uint8_t ch) {
    if (ch < 1 || ch > 4) return 0;
    init();
    char key[4];
    snprintf(key, sizeof(key), "r%u", ch);
    return s_prefs.getUChar(key, 0);
}
