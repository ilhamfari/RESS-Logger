#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <esp_task_wdt.h>

#include "config.h"
#include "device_name.h"
#include "nvs_config.h"
#include "ntp_time.h"
#include "stm32_uart.h"
#include "mqtt_client.h"
#include "web_server.h"
#include "display_status.h"
#include "gateway_wifi.h"
#include "ota_manager.h"
#include "inv_control.h"
#include "modbus_config.h"
#include "io_config.h"
#include "gateway_status.h"
#include "ec200.h"
#include "restore.h"
#include "eth_frames.h"
#include "eth_netif.h"
#include "net_link.h"
#include <esp_system.h>

static SystemConfig g_cfg;
static ModbusSystemConfig g_modbus_cfg;
static IoSystemConfig g_io_cfg;
static uint32_t s_last_led_tick = 0;
static bool s_led_state = false;
static bool s_resend_config = false;

/* A frozen loop restarts the gateway. Long blocking work inside loop() must
 * call feedLoopWDT() and GatewayStatus::tick(). */
static const uint32_t LOOP_WDT_TIMEOUT_S = 60U;

/* The STM32 records on its own clock and pushes each queued record here. It
 * keeps the record until it gets the ACK. */
static void onSnapshotReceived(const TelemetrySnapshot &snap) {
    Serial.printf("[MAIN] Record received from STM32 (seq=%lu)\r\n", (unsigned long)snap.seq);

    // Never invent a timestamp: the broker contract rejects ts < 2026-01-01.
    bool published = snap.epoch >= MIN_VALID_EPOCH &&
                     MQTTManager::publishTelemetry(snap, snap.epoch);
    if (!published) {
        Serial.printf("[MAIN] seq=%lu not published; STM32 will resend it\r\n",
                      (unsigned long)snap.seq);
        GatewayStatus::notePublish(false, snap.seq);
        STM32UARTBridge::sendAckTelemetry(snap.seq, false);
    }
}

static void onTelemetryDelivered(uint32_t seq, bool success) {
    if (!success) return;  // reported by onSnapshotReceived
    Serial.printf("[MAIN] Sending ACK to STM32 for seq=%lu\r\n", (unsigned long)seq);
    GatewayStatus::notePublish(true, seq);
    STM32UARTBridge::sendAckTelemetry(seq, true);
}

/* The STM32 stores the setup. Send it again only if it reports another revision
 * (it was off while the setup was saved, or its EEPROM is new). */
static void syncStm32Config(uint32_t now) {
    static uint32_t s_last_try = 0, s_tried_revision = 0;
    static uint8_t s_tries = 0;
    uint32_t revision = 0, resets = 0;
    bool waiting = false;
    if (!STM32UARTBridge::getStmStatus(revision, waiting, resets) ||
        revision == g_modbus_cfg.revision || !Restore::mayPushSetup()) return;
    /* The STM32 holds a newer setup (a replaced ESP32 reads it back at boot, see
     * restore.cpp): sending ours would overwrite it. */
    if (revision > g_modbus_cfg.revision) return;
    if (s_tried_revision != g_modbus_cfg.revision) {
        s_tried_revision = g_modbus_cfg.revision;
        s_tries = 0;
    }
    if (s_tries >= 3U || now - s_last_try < 60000UL) return;
    s_last_try = now;
    ++s_tries;
    s_resend_config = true;
}

static void onRelayCommand(uint8_t channel, uint8_t state) {
    Serial.printf("[MAIN] Relaying command to STM32: Ch %u -> %u\r\n", channel, state);
    NVSConfigManager::saveRelayState(channel, state);
    STM32UARTBridge::sendRelayCommand(channel, state);
}

static void onRelayAck(uint8_t channel, uint8_t state) {
    Serial.printf("[MAIN] STM32 confirmed Relay %u is now %u\r\n", channel, state);
    MQTTManager::handleRelayAck(channel, state);
}

void setup() {
    Serial.begin(115200);
    delay(1000);
    Serial.println("\r\n========================================");
    Serial.printf("RESS Logger ESP32-S3 Gateway v%s\r\n", FIRMWARE_VERSION);
    Serial.println("========================================");
    Serial.printf("[SYS] Last reset: %s\r\n", GatewayStatus::resetReasonText());

    const uint32_t flash_mb = ESP.getFlashChipSize() / (1024UL * 1024UL);
    const bool psram_ok = psramFound();
    const uint32_t psram_mb = psram_ok ? ESP.getPsramSize() / (1024UL * 1024UL) : 0U;
    Serial.printf("[HW] Flash: %lu MB, PSRAM: %lu MB (%s)\r\n",
                  static_cast<unsigned long>(flash_mb),
                  static_cast<unsigned long>(psram_mb),
                  psram_ok ? "OK" : "NOT FOUND");
    if (flash_mb < 16U || psram_mb < 8U) {
        Serial.println("[HW] WARNING: Expected ESP32-S3-WROOM-1-N16R8 hardware");
    }

    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);

    EC200::init();

    DisplayStatus::init();

    // 1. Load Configurations from Flash
    NVSConfigManager::loadConfig(g_cfg);
    /* The link to the STM32 first: a new ESP32 takes its settings back from it
     * before Wi-Fi, MQTT and the time zone are set up. */
    {
        /* The address this ESP32 will use on the cable of the STM32 (bridge stage 2). */
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_ETH);
        EthFrames::setMac(mac);
    }
    STM32UARTBridge::init();
    STM32UARTBridge::setKeepAlive(GatewayStatus::tick);   // long transfers must not silence the heartbeat
    Restore::syncSettings(g_cfg);
    NTPTimeManager::setTimezone(g_cfg.tz_minutes);
    EC200::begin(g_cfg.link_mode);  // Wi-Fi only keeps the 4G module off
    /* The inputs first: a table without Modbus devices is valid with them. */
    IoConfigManager::load(g_io_cfg);
    ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(g_io_cfg));
    ModbusConfigManager::load(g_modbus_cfg);
    STM32UARTBridge::setInputs(&g_io_cfg);
    /* Sends the setup to the STM32, or (a new ESP32) takes the STM32's back. */
    Restore::syncSetup(g_modbus_cfg, g_io_cfg);
    /* Device 1 is owned by the Modbus table; mirror it into the legacy field. */
    g_cfg.goodwe_enabled = g_modbus_cfg.devices[0].enabled;
    Serial.printf("[CFG] Board ID : %s\r\n", g_cfg.board_id);
    Serial.printf("[CFG] Target AP: %s\r\n", g_cfg.wifi_ssid);
    Serial.printf("[CFG] MQTT Srv : %s:%u\r\n", g_cfg.mqtt_server, g_cfg.mqtt_port);
    Serial.printf("[CFG] Interval : %u min\r\n", g_cfg.send_interval_min);
    Serial.printf("[CFG] Device 1: %s\r\n", g_cfg.goodwe_enabled ? "ENABLED" : "DISABLED");
    Serial.printf("[CFG] Modbus revision %lu:", (unsigned long)g_modbus_cfg.revision);
    for (uint8_t i = 0; i < MODBUS_DEVICE_SLOTS; ++i) {
        if (g_modbus_cfg.devices[i].enabled)
            Serial.printf(" D%u=%s", i + 1U, g_modbus_cfg.devices[i].device_key);
    }
    Serial.println();

    // 2. STM32 UART bridge: callbacks (the link itself is open since step 1)
    STM32UARTBridge::setOnSnapshotReceived(onSnapshotReceived);
    STM32UARTBridge::setOnRelayAck(onRelayAck);
    STM32UARTBridge::setOnTimeRequest([]() { NTPTimeManager::syncToSTM32(); s_resend_config = true; });

    // Restore last saved relay states to STM32 from NVS. A new ESP32 has none:
    // the STM32 keeps the states in its own EEPROM, and "all off" from an empty
    // NVS would switch the user's relays off.
    if (NVSConfigManager::hasRelayStates()) {
        uint8_t r1 = 0, r2 = 0, r3 = 0, r4 = 0;
        NVSConfigManager::loadRelayStates(r1, r2, r3, r4);
        Serial.printf("[MAIN] Restoring relay states from NVS: R1=%u, R2=%u, R3=%u, R4=%u\r\n", r1, r2, r3, r4);
        delay(50);
        STM32UARTBridge::sendRelayCommand(1, r1);
        delay(30);
        STM32UARTBridge::sendRelayCommand(2, r2);
        delay(30);
        STM32UARTBridge::sendRelayCommand(3, r3);
        delay(30);
        STM32UARTBridge::sendRelayCommand(4, r4);
        delay(30);
        delay(100);
    } else {
        Serial.println("[MAIN] No saved relay state on this ESP32: the STM32 keeps its own");
    }

    // 3. Keep the configuration AP available while the station connects in
    // the background with bounded attempts and exponential retry backoff.
    DeviceName::init(g_cfg.board_id);   // host name and setup Wi-Fi name from the board ID
    GatewayWiFi::init(g_cfg);

    // 4. Start mDNS
    if (MDNS.begin(DeviceName::host())) {
        MDNS.setInstanceName(g_cfg.board_id);
        MDNS.addService("http", "tcp", 80);       // lets a scanner list every gateway on the network
        Serial.printf("[MDNS] Responder started: http://%s.local\r\n", DeviceName::host());
    }

    // 5. Setup background NTP synchronization
    NTPTimeManager::init();
    InverterControl::init();
    OTAManager::init(g_cfg);

    // 6. Setup MQTT
    MQTTManager::init(g_cfg);
    MQTTManager::setOnRelayCmd(onRelayCommand);
    MQTTManager::setOnTelemetryDelivered(onTelemetryDelivered);

    // 7. Setup Web Server
    WebServerManager::init(g_cfg, g_modbus_cfg, g_io_cfg);
    WebServerManager::setOnRelayToggle(onRelayCommand);

    GatewayStatus::init(g_cfg, g_modbus_cfg);

    EthNet::begin(g_cfg);   // own network interface on the cable of the STM32 (comes up when the STM32 has a cable)

    esp_task_wdt_init(LOOP_WDT_TIMEOUT_S, true);
    enableLoopWDT();
}

void loop() {
    // Serve HTTP first. Network maintenance below may occasionally wait on a
    // socket, so prioritizing the web server keeps the UI responsive.
    STM32UARTBridge::process();
    EthNet::tick();
    WebServerManager::process();
    GatewayWiFi::process();
    MQTTManager::process();
    InverterControl::process();
    OTAManager::process();
    NTPTimeManager::process();
    EC200::process();
    DisplayStatus::process();

    uint32_t now = millis();
    GatewayStatus::process();
    syncStm32Config(now);
    Restore::process();

    if (s_resend_config && Restore::mayPushSetup()) {
        s_resend_config = false;
        if (!STM32UARTBridge::sendModbusConfig(g_modbus_cfg)) {
            Serial.println("[CFG] Failed to send Modbus configuration to STM32");
        }
    }

    // Status LED blink
    if (now - s_last_led_tick >= 1000) {
        s_last_led_tick = now;
        s_led_state = !s_led_state;
        if (NetLink::online()) {
            // Steady ON with short blink
            digitalWrite(LED_PIN, s_led_state ? HIGH : LOW);
        } else {
            // Fast toggle in AP mode
            digitalWrite(LED_PIN, s_led_state);
        }
    }
}
