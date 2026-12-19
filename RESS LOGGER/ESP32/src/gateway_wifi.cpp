#include "gateway_wifi.h"
#include "device_name.h"

#include <WiFi.h>

#include "config.h"
#include "restore.h"

namespace {

enum class StationState : uint8_t {
    IDLE,
    CONNECTING,
    CONNECTED,
    RETRY_WAIT,
};

constexpr uint32_t CONNECT_TIMEOUT_MS = 15000UL;
constexpr uint32_t INITIAL_RETRY_MS = 15000UL;
constexpr uint32_t MAX_RETRY_MS = 300000UL;
constexpr uint32_t LOST_CONNECTION_RETRY_MS = 5000UL;
constexpr uint32_t AP_RETRY_MS = 5000UL;

const SystemConfig *s_cfg = nullptr;
StationState s_state = StationState::IDLE;
uint32_t s_attempt_started_ms = 0;
uint32_t s_next_retry_ms = 0;
uint32_t s_retry_delay_ms = INITIAL_RETRY_MS;
uint32_t s_last_ap_attempt_ms = 0;
bool s_ap_started = false;
bool s_suspended = false;
bool s_station_enabled = true;

bool deadlineReached(uint32_t now, uint32_t deadline) {
    return static_cast<int32_t>(now - deadline) >= 0;
}

bool startAccessPoint() {
    s_last_ap_attempt_ms = millis();
    s_ap_started = WiFi.softAP(DeviceName::apSsid(), DEFAULT_AP_PASS, 1, false, 4);

    Serial.printf("[AP] Start=%s, SSID=%s, IP=%s, requested_channel=1\r\n",
                  s_ap_started ? "OK" : "FAILED",
                  DeviceName::apSsid(),
                  WiFi.softAPIP().toString().c_str());
    return s_ap_started;
}

void startStationAttempt() {
    if (!s_station_enabled) {
        s_state = StationState::IDLE;
        return;
    }
    if (!s_cfg || s_cfg->wifi_ssid[0] == '\0') {
        Serial.println("[WIFI] No station SSID configured; AP remains active");
        s_state = StationState::IDLE;
        return;
    }

    Serial.printf("[WIFI] Connecting to '%s' (AP remains active)...\r\n",
                  s_cfg->wifi_ssid);
    WiFi.begin(s_cfg->wifi_ssid, s_cfg->wifi_pass);
    s_attempt_started_ms = millis();
    s_state = StationState::CONNECTING;
}

void scheduleRetry(uint32_t delay_ms) {
    s_next_retry_ms = millis() + delay_ms;
    s_state = StationState::RETRY_WAIT;
}

} // namespace

void GatewayWiFi::init(const SystemConfig &cfg) {
    s_cfg = &cfg;
    s_station_enabled = cfg.wifi_enabled;

    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.setSleep(false);
    WiFi.setHostname(DeviceName::host());       // the name the router shows for this gateway
    WiFi.mode(WIFI_AP_STA);
    delay(100);

    startAccessPoint();
    if (!s_station_enabled) Serial.println("[WIFI] Switched off: not connecting to a router (AP stays active)");
    startStationAttempt();
}

void GatewayWiFi::setStationEnabled(bool enabled) {
    if (enabled == s_station_enabled) return;
    s_station_enabled = enabled;
    s_retry_delay_ms = INITIAL_RETRY_MS;
    if (enabled) {
        Serial.println("[WIFI] Switched on");
        startStationAttempt();
    } else {
        Serial.println("[WIFI] Switched off: disconnecting from the router (AP stays active)");
        WiFi.disconnect(false, false);
        s_state = StationState::IDLE;
    }
}

void GatewayWiFi::reconnect() {
    s_retry_delay_ms = INITIAL_RETRY_MS;
    if (!s_station_enabled) return;                  // switched off: the new values are used when it is switched on
    WiFi.disconnect(false, false);
    startStationAttempt();
}

bool GatewayWiFi::switchStation(SystemConfig &cfg, bool enabled) {
    if (cfg.wifi_enabled == enabled) return true;
    cfg.wifi_enabled = enabled;
    ++cfg.revision;                       // newer than the backup in the STM32
    const bool stored = NVSConfigManager::saveConfig(cfg);
    Restore::settingsChanged();
    setStationEnabled(enabled);
    return stored;
}

bool GatewayWiFi::stationEnabled() { return s_station_enabled; }

bool GatewayWiFi::isConnected() { return s_station_enabled && WiFi.status() == WL_CONNECTED; }

void GatewayWiFi::process() {
    if (s_suspended) return;

    const uint32_t now = millis();

    if (!s_ap_started && now - s_last_ap_attempt_ms >= AP_RETRY_MS) {
        Serial.println("[AP] Retrying access point startup...");
        startAccessPoint();
    }

    // Self-heal: if the AP interface was lost, bring it back immediately.
    if (s_ap_started && (WiFi.getMode() & WIFI_AP) == 0) {
        Serial.println("[AP] Interface lost; restoring WIFI_AP_STA");
        WiFi.mode(WIFI_AP_STA);
        startAccessPoint();
    }

    // An active scan owns the single radio briefly. The AP remains configured,
    // and station retries resume after the scan completes.
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) {
        return;
    }

    // While someone is using the configuration AP, do not let background
    // station attempts hop channels (this drops the AP link and makes the
    // config page / scan unusable). Resume 5 s after the last client leaves.
    if (s_state != StationState::CONNECTED && s_ap_started &&
        WiFi.softAPgetStationNum() > 0) {
        if (s_state == StationState::CONNECTING) {
            WiFi.disconnect(false, false);
            Serial.println("[WIFI] AP client active; station attempts paused");
        }
        s_retry_delay_ms = INITIAL_RETRY_MS;
        s_next_retry_ms = now + LOST_CONNECTION_RETRY_MS;
        s_state = StationState::RETRY_WAIT;
        return;
    }

    if (!s_station_enabled) {          // nothing to maintain but the access point
        s_state = StationState::IDLE;
        return;
    }

    switch (s_state) {
    case StationState::CONNECTING:
        if (WiFi.status() == WL_CONNECTED) {
            Serial.printf("[WIFI] Connected to '%s', IP=%s, channel=%d, RSSI=%d dBm\r\n",
                          WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(),
                          WiFi.channel(), WiFi.RSSI());
            s_retry_delay_ms = INITIAL_RETRY_MS;
            s_state = StationState::CONNECTED;
        } else if (now - s_attempt_started_ms >= CONNECT_TIMEOUT_MS) {
            WiFi.disconnect(false, false);
            Serial.printf("[WIFI] Connection failed; retrying in %lu s (AP stays active)\r\n",
                          static_cast<unsigned long>(s_retry_delay_ms / 1000UL));
            scheduleRetry(s_retry_delay_ms);
            const uint32_t doubled_delay = s_retry_delay_ms * 2U;
            s_retry_delay_ms = (doubled_delay < MAX_RETRY_MS)
                                   ? doubled_delay
                                   : MAX_RETRY_MS;
        }
        break;

    case StationState::CONNECTED:
        if (WiFi.status() != WL_CONNECTED) {
            Serial.printf("[WIFI] Connection lost; retrying in %lu s\r\n",
                          static_cast<unsigned long>(LOST_CONNECTION_RETRY_MS / 1000UL));
            scheduleRetry(LOST_CONNECTION_RETRY_MS);
        }
        break;

    case StationState::RETRY_WAIT:
        if (deadlineReached(now, s_next_retry_ms)) {
            startStationAttempt();
        }
        break;

    case StationState::IDLE:
        break;
    }
}

bool GatewayWiFi::requestScan() {
    if (!s_station_enabled) {
        Serial.println("[WIFI] Scan rejected: Wi-Fi is switched off");
        return false;
    }
    if (s_suspended) {
        Serial.println("[WIFI] Scan rejected while OTA is active");
        return false;
    }

    int16_t result = WiFi.scanComplete();
    if (result == WIFI_SCAN_RUNNING) {
        return true;
    }

    if (s_state == StationState::CONNECTING) {
        WiFi.disconnect(false, false);
        scheduleRetry(LOST_CONNECTION_RETRY_MS);
        Serial.println("[WIFI] Station attempt paused for requested AP scan");
    }

    WiFi.scanDelete();
    // 100 ms/channel (default is 300) keeps the AP off-channel for ~1.3 s
    // instead of ~4 s, so connected clients do not time out.
    result = WiFi.scanNetworks(true, true, false, 100);
    if (result == WIFI_SCAN_RUNNING || result >= 0) {
        Serial.println("[WIFI] Asynchronous network scan started");
        return true;
    }

    Serial.printf("[WIFI] Unable to start network scan (code=%d)\r\n", result);
    return false;
}

int16_t GatewayWiFi::scanComplete() {
    return WiFi.scanComplete();
}

void GatewayWiFi::deleteScanResults() {
    WiFi.scanDelete();
}

bool GatewayWiFi::isConnecting() {
    return s_state == StationState::CONNECTING;
}

bool GatewayWiFi::isAccessPointStarted() {
    return s_ap_started;
}

void GatewayWiFi::setSuspended(bool suspended) {
    s_suspended = suspended;
    Serial.printf("[WIFI] Connection state machine %s for OTA\r\n",
                  suspended ? "suspended" : "resumed");
}
