#include "gateway_status.h"

#include <WiFi.h>
#include <esp_system.h>

#include "config.h"
#include "ec200.h"
#include "mqtt_client.h"
#include "ntp_time.h"
#include "ota_manager.h"
#include "restore.h"
#include "stm32_uart.h"

namespace {

constexpr uint32_t HEARTBEAT_MS = 10000UL;
constexpr uint32_t STATUS_LINE_MS = 60000UL;

const SystemConfig *s_cfg = nullptr;
const ModbusSystemConfig *s_modbus = nullptr;
uint32_t s_publish_ms = 0;  // last confirmed publish; 0 = none since boot
uint32_t s_publish_seq = 0;
uint32_t s_publish_failures = 0;

long publishAge() {
    return s_publish_ms == 0 ? -1L : static_cast<long>((millis() - s_publish_ms) / 1000UL);
}

bool wifiUp() { return WiFi.status() == WL_CONNECTED; }

void printReport() {
    uint32_t stm_revision = 0, stm_resets = 0;
    bool stm_waiting = false;
    const bool stm = STM32UARTBridge::getStmStatus(stm_revision, stm_waiting, stm_resets);

    Serial.println("\r\nESP32 STATUS");
    Serial.printf("  uptime       : %lu s (last reset: %s)\r\n",
                  (unsigned long)(millis() / 1000UL), GatewayStatus::resetReasonText());
    Serial.printf("  memory       : heap %u free (lowest %u), PSRAM %u free\r\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                  (unsigned)ESP.getFreePsram());
    if (wifiUp()) {
        Serial.printf("  Wi-Fi        : %s, IP %s, RSSI %d dBm\r\n", WiFi.SSID().c_str(),
                      WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
    } else {
        Serial.println("  Wi-Fi        : NOT CONNECTED");
    }
    Serial.printf("  setup Wi-Fi  : %u client(s)\r\n", (unsigned)WiFi.softAPgetStationNum());
    {
        const EC200::Info &lte = EC200::info();
        if (EC200::state() == EC200::State::READY)
            Serial.printf("  4G module    : %s, %s %s, %d of 4 bars (link mode %u)\r\n",
                          EC200::registered() ? "registered" : "not registered", lte.op, lte.tech, lte.bars,
                          (unsigned)s_cfg->link_mode);
        else
            Serial.printf("  4G module    : %s (link mode %u)\r\n", EC200::stateName(EC200::state()),
                          (unsigned)s_cfg->link_mode);
    }
    Serial.printf("  time (NTP)   : %s\r\n",
                  NTPTimeManager::isTimeSynchronized() ? "synced" : "NOT SYNCED");
    Serial.printf("  MQTT         : %s\r\n", MQTTManager::isConnected() ? "connected" : "DISCONNECTED");
    if (s_publish_ms == 0) {
        Serial.printf("  last publish : none since boot (%lu failed)\r\n",
                      (unsigned long)s_publish_failures);
    } else {
        Serial.printf("  last publish : %ld s ago, seq %lu (%lu failed)\r\n", publishAge(),
                      (unsigned long)s_publish_seq, (unsigned long)s_publish_failures);
    }
    const int32_t age = STM32UARTBridge::secondsSinceLastFrame();
    if (age < 0) {
        Serial.println("  STM32 link   : NOTHING received from the STM32");
    } else {
        Serial.printf("  STM32 link   : last frame %ld s ago\r\n", (long)age);
    }
    if (stm) {
        Serial.printf("  STM32        : setup revision %lu (ESP32 has %lu), %s, ESP32 resets %lu\r\n",
                      (unsigned long)stm_revision,
                      (unsigned long)(s_modbus ? s_modbus->revision : 0U),
                      stm_waiting ? "records waiting" : "nothing waiting",
                      (unsigned long)stm_resets);
    }
}

void readConsole() {
    static char line[96];
    static size_t length = 0;
    while (Serial.available()) {
        const char c = static_cast<char>(Serial.read());
        if (c != '\r' && c != '\n') {
            if (length + 1U < sizeof(line)) line[length++] = c;
            continue;
        }
        if (length == 0) continue;
        line[length] = '\0';
        length = 0;
        if (strcasecmp(line, "ERR") == 0 || strcasecmp(line, "STATUS") == 0) {
            printReport();
        } else if (strncasecmp(line, "LTE", 3) == 0 && (line[3] == '\0' || line[3] == ' ')) {
            EC200::console(line + 3);
        } else {
            Serial.println("Commands: ERR (gateway status), LTE (4G module, see LTE HELP)");
        }
    }
}

// Seen in a serial monitor opened later: alive, since when, and why it restarted.
void logStatusLine() {
    static uint32_t s_last = 0;
    const uint32_t now = millis();
    if (now - s_last < STATUS_LINE_MS) return;
    s_last = now;
    Serial.printf("[SYS] up=%lus reset=%s heap=%u min=%u wifi=%d mqtt=%d pub=%lds stm32=%lds\r\n",
                  (unsigned long)(now / 1000UL), GatewayStatus::resetReasonText(),
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), wifiUp() ? 1 : 0,
                  MQTTManager::isConnected() ? 1 : 0, publishAge(),
                  (long)STM32UARTBridge::secondsSinceLastFrame());
}

}  // namespace

void GatewayStatus::init(const SystemConfig &cfg, const ModbusSystemConfig &modbus) {
    s_cfg = &cfg;
    s_modbus = &modbus;
}

const char *GatewayStatus::resetReasonText() {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_EXT:      return "reset-pin";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    default:               return "other";
    }
}

void GatewayStatus::tick() {
    static uint32_t s_last = 0;
    const uint32_t now = millis();
    if (s_cfg == nullptr || (s_last != 0 && now - s_last < HEARTBEAT_MS)) return;
    s_last = now | 1U;

    /* The STM32 takes the interval and the time zone from here. A new ESP32 that
     * has not yet read its settings back from the STM32 must not give it its
     * defaults: interval 0 and no time zone mean "no change" there. */
    const bool trusted = Restore::settingsTrusted();
    char payload[128];
    int n = snprintf(payload, sizeof(payload), "STAT,ESP,%lu,%s,%u,%d,%u,%u,%u,%lu,%ld,%u,%s",
             (unsigned long)(now / 1000UL), resetReasonText(), wifiUp() ? 1U : 0U,
             wifiUp() ? (int)WiFi.RSSI() : 0, MQTTManager::isConnected() ? 1U : 0U,
             (unsigned)WiFi.softAPgetStationNum(), OTAManager::isBusy() ? 1U : 0U,
             (unsigned long)ESP.getFreeHeap(), publishAge(),
             trusted ? (unsigned)s_cfg->send_interval_min : 0U, FIRMWARE_VERSION);
    if (trusted && n > 0 && (size_t)n < sizeof(payload)) {
        snprintf(payload + n, sizeof(payload) - (size_t)n, ",%d", (int)s_cfg->tz_minutes);
    }
    STM32UARTBridge::sendStatus(payload);
}

void GatewayStatus::notePublish(bool ok, uint32_t seq) {
    if (ok) {
        s_publish_ms = millis() | 1U;
        s_publish_seq = seq;
    } else {
        ++s_publish_failures;
    }
}

void GatewayStatus::process() {
    tick();
    logStatusLine();
    readConsole();
}
