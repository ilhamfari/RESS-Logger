#include "web_server.h"
#include "config.h"
#include "device_name.h"
#include "ntp_time.h"
#include "mqtt_client.h"
#include "stm32_uart.h"
#include "gateway_wifi.h"
#include "eth_netif.h"
#include "net_link.h"
#include "ota_manager.h"
#include "ec200.h"
#include "ec200_parse.h"
#include "modbus_config.h"
#include "restore.h"
#include "template_store.h"
#include "web_ui.h"   /* generated from web/index.html by tools/embed_web.py */
#include <WebServer.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <nvs.h>

/* The browser draws every page. This file only serves the gzipped app from
 * flash and exchanges small JSON documents, so no HTML is built in RAM. */

static WebServer s_server(80);
static SystemConfig *s_pcfg = nullptr;
static ModbusSystemConfig *s_mcfg = nullptr;
static IoSystemConfig *s_iocfg = nullptr;
static WebRelayToggleCallback s_relay_cb = nullptr;
static char s_ota_csrf[17] = {0};
static bool s_ota_upload_allowed = false;

/* The table is about 20 KB.  These buffers must not be local: HTTP handlers
 * execute on Arduino's loopTask stack. */
static ModbusSystemConfig s_modbus_edit_buffer;
static ModbusDeviceDraft s_draft;

static bool validOtaCsrf() {
    return s_server.hasArg("csrf") && s_server.arg("csrf") == s_ota_csrf;
}

static void sendJson(const JsonDocument &doc) {
    String out;
    serializeJson(doc, out);
    s_server.send(200, "application/json", out);
}

void WebServerManager::setOnRelayToggle(WebRelayToggleCallback cb) {
    s_relay_cb = cb;
}

void WebServerManager::init(SystemConfig &cfg, ModbusSystemConfig &modbusCfg, IoSystemConfig &ioCfg) {
    s_pcfg = &cfg;
    s_mcfg = &modbusCfg;
    s_iocfg = &ioCfg;
    snprintf(s_ota_csrf, sizeof(s_ota_csrf), "%08lx%08lx",
             static_cast<unsigned long>(esp_random()),
             static_cast<unsigned long>(esp_random()));

    s_server.on("/", HTTP_GET, handleApp);
    s_server.on("/settings", HTTP_GET, handleApp);
    s_server.on("/modbus", HTTP_GET, handleApp);
    s_server.on("/update", HTTP_GET, handleApp);
    s_server.on("/settings", HTTP_POST, handleSaveSettings);
    s_server.on("/api/lte", HTTP_POST, handleSaveLte);
    s_server.on("/api/wifi", HTTP_POST, handleSaveWifiSwitch);
    s_server.on("/api/ethernet", HTTP_GET, handleApiEthernet);
    s_server.on("/api/ethernet", HTTP_POST, handleSaveEthernet);
    s_server.on("/api/ethesp", HTTP_POST, handleSaveEthEsp);
    s_server.on("/api/link4g", HTTP_POST, handleSaveLink4g);
    s_server.on("/api/wifisave", HTTP_POST, handleSaveWifi);
    s_server.on("/api/linkorder", HTTP_POST, handleSaveLinkOrder);
    s_server.on("/modbus", HTTP_POST, handleSaveModbus);
    s_server.on("/relay", HTTP_POST, handleRelayToggle);
    s_server.on("/restart", HTTP_POST, handleRestart);
    s_server.on("/api/config", HTTP_GET, handleApiConfig);
    s_server.on("/api/status", HTTP_GET, handleApiStatus);
    s_server.on("/api/modbus", HTTP_GET, handleApiModbus);
    s_server.on("/api/modbus/template", HTTP_GET, handleApiTemplate);
    s_server.on("/api/templates", HTTP_GET, handleApiTemplates);
    s_server.on("/api/templates", HTTP_POST, handleSaveTemplate);
    s_server.on("/api/templates/file", HTTP_GET, handleApiTemplateFile);
    s_server.on("/api/templates/delete", HTTP_POST, handleDeleteTemplate);
    s_server.on("/api/modbus/test", HTTP_POST, handleModbusTest);
    s_server.on("/api/io", HTTP_GET, handleApiIo);
    s_server.on("/api/io", HTTP_POST, handleSaveIo);
    s_server.on("/api/io/counter", HTTP_POST, handleIoCounter);
    s_server.on("/api/wifi-scan", HTTP_GET, handleWifiScan);
    s_server.on("/api/ntp-sync", HTTP_POST, handleNtpSync);
    s_server.on("/api/ota/upload", HTTP_POST, handleOtaUploadComplete, handleOtaUploadData);
    s_server.on("/api/ota/status", HTTP_GET, handleOtaStatus);
    s_server.onNotFound(handleNotFound);

    s_server.begin();
    Serial.println("[WEB] HTTP Server started on port 80");
}

void WebServerManager::process() {
    s_server.handleClient();
}

void WebServerManager::handleApp() {
    s_server.sendHeader("Content-Encoding", "gzip");
    s_server.sendHeader("Cache-Control", "no-cache");
    s_server.send_P(200, "text/html; charset=utf-8",
                    reinterpret_cast<PGM_P>(WEB_UI_GZ), WEB_UI_GZ_LEN);
}

/* ---------- gateway settings ---------- */

/* The address of the link that carries the data: Ethernet, else Wi-Fi, else the setup Wi-Fi. */
static String activeIp() {
    const EthNet::Info e = EthNet::info();
    switch (NetLink::via()) {
    case NetLink::Via::ETHERNET: return String(e.ip);
    case NetLink::Via::WIFI: return WiFi.localIP().toString();
    default: return WiFi.softAPIP().toString();
    }
}

void WebServerManager::handleApiConfig() {
    const bool is_sta = (WiFi.status() == WL_CONNECTED);
    JsonDocument doc;
    doc["fw"] = FIRMWARE_VERSION;
    doc["ip"] = activeIp();
    doc["rssi"] = is_sta ? WiFi.RSSI() : 0;
    doc["mode"] = is_sta ? "AP + Station (Connected)"
                         : (GatewayWiFi::isConnecting() ? "AP + Station (Connecting)"
                                                        : "AP + Station (Retry Wait)");
    doc["wifi_ssid"] = s_pcfg->wifi_ssid;
    doc["wifi_on"] = GatewayWiFi::stationEnabled();
    doc["mqtt_server"] = s_pcfg->mqtt_server;
    doc["mqtt_port"] = s_pcfg->mqtt_port;
    doc["board_id"] = s_pcfg->board_id;
    doc["mqtt_user"] = s_pcfg->mqtt_user;
    doc["send_interval"] = s_pcfg->send_interval_min;
    doc["tz"] = s_pcfg->tz_minutes;
    doc["topic_telemetry"] = s_pcfg->topic_telemetry;
    doc["topic_status"] = s_pcfg->topic_status;
    doc["topic_cmd"] = s_pcfg->topic_cmd;
    doc["ota_manifest_url"] = s_pcfg->ota_manifest_url;
    doc["link_mode"] = s_pcfg->link_mode;
    doc["apn_auto"] = s_pcfg->apn_auto;
    doc["apn"] = s_pcfg->apn;
    doc["apn_user"] = s_pcfg->apn_user;
    doc["apn_auth"] = s_pcfg->apn_auth;
    doc["apn_pass_set"] = s_pcfg->apn_pass[0] != '\0';
    /* Passwords are never sent to the browser, only whether one is stored. */
    doc["wifi_pass_set"] = s_pcfg->wifi_pass[0] != '\0';
    doc["mqtt_pass_set"] = s_pcfg->mqtt_pass[0] != '\0';
    doc["csrf"] = s_ota_csrf;
    nvs_stats_t nvs = {};
    if (nvs_get_stats(nullptr, &nvs) == ESP_OK) doc["nvs_free"] = nvs.free_entries;
    sendJson(doc);
}

static void copyArg(const char *name, char *dst, size_t size) {
    if (s_server.hasArg(name)) strlcpy(dst, s_server.arg(name).c_str(), size);
}

/* An empty password box means "keep it". For a different network or user an
 * empty box means "no password". */
static void copyPassword(const char *name, char *dst, size_t size, bool owner_changed) {
    if (!s_server.hasArg(name)) return;
    const String value = s_server.arg(name);
    if (value.length() > 0 || owner_changed) strlcpy(dst, value.c_str(), size);
}

void WebServerManager::handleSaveSettings() {
    const bool new_ssid = s_server.hasArg("wifi_ssid") && s_server.arg("wifi_ssid") != s_pcfg->wifi_ssid;
    const bool new_user = s_server.hasArg("mqtt_user") && s_server.arg("mqtt_user") != s_pcfg->mqtt_user;

    copyArg("wifi_ssid", s_pcfg->wifi_ssid, sizeof(s_pcfg->wifi_ssid));
    copyPassword("wifi_pass", s_pcfg->wifi_pass, sizeof(s_pcfg->wifi_pass), new_ssid);
    copyArg("mqtt_server", s_pcfg->mqtt_server, sizeof(s_pcfg->mqtt_server));
    if (s_server.hasArg("mqtt_port")) s_pcfg->mqtt_port = (uint16_t)s_server.arg("mqtt_port").toInt();
    copyArg("board_id", s_pcfg->board_id, sizeof(s_pcfg->board_id));
    copyArg("mqtt_user", s_pcfg->mqtt_user, sizeof(s_pcfg->mqtt_user));
    copyPassword("mqtt_pass", s_pcfg->mqtt_pass, sizeof(s_pcfg->mqtt_pass), new_user);
    if (s_server.hasArg("send_interval")) {
        s_pcfg->send_interval_min = (uint16_t)s_server.arg("send_interval").toInt();
        if (s_pcfg->send_interval_min == 0) s_pcfg->send_interval_min = 1;
    }
    if (s_server.hasArg("tz")) {
        const long tz = s_server.arg("tz").toInt();
        if (tz >= -720 && tz <= 840) s_pcfg->tz_minutes = static_cast<int16_t>(tz);
    }
    copyArg("topic_telemetry", s_pcfg->topic_telemetry, sizeof(s_pcfg->topic_telemetry));
    copyArg("topic_status", s_pcfg->topic_status, sizeof(s_pcfg->topic_status));
    copyArg("topic_cmd", s_pcfg->topic_cmd, sizeof(s_pcfg->topic_cmd));
    copyArg("ota_manifest_url", s_pcfg->ota_manifest_url, sizeof(s_pcfg->ota_manifest_url));

    ++s_pcfg->revision;               // newer than the backup in the STM32
    if (!NVSConfigManager::saveConfig(*s_pcfg)) {
        s_server.send(500, "text/plain", "Could not store the settings");
        return;
    }
    Restore::settingsChanged();       // backup in the STM32 EEPROM
    s_server.send(200, "text/plain", "Saved. Restarting.");
    delay(1000);
    ESP.restart();
}

/* APN text goes into an AT command later, so only plain characters are allowed. */
static bool plainText(const String &s, size_t max_len, bool allow_space_like) {
    if (s.length() > max_len) return false;
    for (size_t i = 0; i < s.length(); ++i) {
        const char c = s[i];
        if (c < 0x21 || c > 0x7E || c == '"' || c == '\\') {
            if (!(allow_space_like && c == ' ')) return false;
        }
    }
    return true;
}

/* 4G / LTE settings. They apply without a restart. */
void WebServerManager::handleSaveLte() {
    // The link switches moved to the Links page: this form only brings the APN. A missing link_mode keeps the switch.
    const long mode = s_server.hasArg("link_mode") ? s_server.arg("link_mode").toInt() : s_pcfg->link_mode;
    if (mode < LINK_WIFI_ONLY || mode > LINK_LTE_ONLY) {
        s_server.send(400, "text/plain", "Unknown link mode");
        return;
    }
    const bool apn_auto = s_server.arg("apn_auto") != "0";
    const long auth = s_server.hasArg("apn_auth") ? s_server.arg("apn_auth").toInt() : APN_AUTH_NONE;
    const String apn = s_server.arg("apn"), user = s_server.arg("apn_user"), pass = s_server.arg("apn_pass");
    if (auth < APN_AUTH_NONE || auth > APN_AUTH_CHAP) {
        s_server.send(400, "text/plain", "Unknown login type");
        return;
    }
    if (!plainText(apn, sizeof(s_pcfg->apn) - 1U, false) || !plainText(user, sizeof(s_pcfg->apn_user) - 1U, false) ||
        !plainText(pass, sizeof(s_pcfg->apn_pass) - 1U, false)) {
        s_server.send(400, "text/plain", "APN, user and password: plain characters only, no spaces or quotes");
        return;
    }
    if (!apn_auto && apn.length() == 0) {
        s_server.send(400, "text/plain", "Type the APN, or choose Auto");
        return;
    }
    /* An empty password box means "keep it", unless the user name changed. */
    const bool new_user = user != s_pcfg->apn_user;
    s_pcfg->link_mode = static_cast<uint8_t>(mode);
    s_pcfg->apn_auto = apn_auto;
    s_pcfg->apn_auth = static_cast<uint8_t>(auth);
    strlcpy(s_pcfg->apn, apn.c_str(), sizeof(s_pcfg->apn));
    strlcpy(s_pcfg->apn_user, user.c_str(), sizeof(s_pcfg->apn_user));
    if (pass.length() > 0 || new_user) strlcpy(s_pcfg->apn_pass, pass.c_str(), sizeof(s_pcfg->apn_pass));
    ++s_pcfg->revision;               // newer than the backup in the STM32
    if (!NVSConfigManager::saveConfig(*s_pcfg)) {
        s_server.send(500, "text/plain", "Could not store the settings");
        return;
    }
    Restore::settingsChanged();       // backup in the STM32 EEPROM
    s_server.send(200, "application/json", "{\"ok\":true}");
    EC200::setLinkMode(s_pcfg->link_mode);  /* may take a moment when the module is switched off */
}

/* Connect to the router or not. The setup access point stays on either way. */
void WebServerManager::handleSaveWifiSwitch() {
    if (!s_server.hasArg("on") || (s_server.arg("on") != "0" && s_server.arg("on") != "1")) {
        s_server.send(400, "text/plain", "Unknown value");
        return;
    }
    if (!GatewayWiFi::switchStation(*s_pcfg, s_server.arg("on") == "1")) {
        s_server.send(500, "text/plain", "Could not store the setting");
        return;
    }
    s_server.send(200, "application/json", "{\"ok\":true}");
}

/* The Ethernet setting lives in the STM32 EEPROM: read and written through it. */
void WebServerManager::handleApiEthernet() {
    STM32UARTBridge::EthernetStatus e;
    JsonDocument doc;
    {   // the gateway's own address (stored here and in the STM32 backup), not the STM32 chip's
        JsonObject esp = doc["esp"].to<JsonObject>();
        esp["mode"] = s_pcfg->eth_mode;
        esp["ip"] = s_pcfg->eth_ip;
        esp["mask"] = s_pcfg->eth_mask;
        esp["gw"] = s_pcfg->eth_gw;
        esp["dns"] = s_pcfg->eth_dns;
    }
    if (!STM32UARTBridge::ethernetGet(e)) {
        doc["ok"] = false;
        sendJson(doc);
        return;
    }
    doc["ok"] = true;
    doc["st"] = e.state;
    doc["link"] = e.link;
    doc["fallback"] = e.fallback;
    doc["mode"] = e.mode;
    doc["ip"] = e.ip;
    doc["mask"] = e.mask;
    doc["gw"] = e.gw;
    doc["dns"] = e.dns;
    doc["set_ip"] = e.set_ip;
    doc["set_mask"] = e.set_mask;
    doc["set_gw"] = e.set_gw;
    doc["set_dns"] = e.set_dns;
    doc["mac"] = e.mac;
    sendJson(doc);
}

/* Only digits and dots, at most 15 characters: the STM32 checks the rest. */
static bool ipText(const String &s) {
    if (s.length() > 15) return false;
    for (size_t i = 0; i < s.length(); ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) return false;
    return true;
}

void WebServerManager::handleSaveEthernet() {
    const long mode = s_server.hasArg("mode") ? s_server.arg("mode").toInt() : -1;
    const String ip = s_server.arg("ip"), mask = s_server.arg("mask"), gw = s_server.arg("gw"), dns = s_server.arg("dns");
    if (mode < 0 || mode > 1 || !ipText(ip) || !ipText(mask) || !ipText(gw) || !ipText(dns)) {
        s_server.send(400, "text/plain", "Use addresses like 192.168.1.50");
        return;
    }
    String reason;
    if (!STM32UARTBridge::ethernetSet(static_cast<uint8_t>(mode), ip.c_str(), mask.c_str(), gw.c_str(),
                                      dns.c_str(), reason)) {
        s_server.send(400, "text/plain", reason);
        return;
    }
    s_server.send(200, "application/json", "{\"ok\":true}");
}

/* The gateway's own Ethernet address (the web page and MQTT). Stored in NVS and in the STM32 backup. */
void WebServerManager::handleSaveEthEsp() {
    const long mode = s_server.hasArg("mode") ? s_server.arg("mode").toInt() : -1;
    const String ip = s_server.arg("ip"), mask = s_server.arg("mask"), gw = s_server.arg("gw"), dns = s_server.arg("dns");
    if (mode < 0 || mode > 1 || !ipText(ip) || !ipText(mask) || !ipText(gw) || !ipText(dns)) {
        s_server.send(400, "text/plain", "Use addresses like 192.168.1.50");
        return;
    }
    const char *why = "";
    if (!EthNet::setConfig(*s_pcfg, static_cast<uint8_t>(mode), ip.c_str(), mask.c_str(), gw.c_str(), dns.c_str(), &why)) {
        s_server.send(400, "text/plain", why);
        return;
    }
    s_server.send(200, "application/json", "{\"ok\":true}");
}

/* The 4G switch of the Links page. Ethernet has none (always on); Wi-Fi has /api/wifi. */
void WebServerManager::handleSaveLink4g() {
    if (!s_server.hasArg("on") || (s_server.arg("on") != "0" && s_server.arg("on") != "1")) {
        s_server.send(400, "text/plain", "Unknown value");
        return;
    }
    if (!NetLink::switchLte(*s_pcfg, s_server.arg("on") == "1")) {
        s_server.send(500, "text/plain", "Could not store the setting");
        return;
    }
    s_server.send(200, "application/json", "{\"ok\":true}");
}

/* Wi-Fi to the router: SSID and password, applied at once (no restart). An empty password box keeps the
 * stored one, unless the network is a different one. */
void WebServerManager::handleSaveWifi() {
    if (!s_server.hasArg("wifi_ssid") || s_server.arg("wifi_ssid").length() == 0 || s_server.arg("wifi_ssid").length() > 63) {
        s_server.send(400, "text/plain", "The Wi-Fi name (SSID) must be 1 to 63 characters");
        return;
    }
    const String pass = s_server.hasArg("wifi_pass") ? s_server.arg("wifi_pass") : String();
    if (pass.length() > 63 || (pass.length() > 0 && pass.length() < 8)) {
        s_server.send(400, "text/plain", "The Wi-Fi password must be 8 to 63 characters");
        return;
    }
    const bool new_ssid = s_server.arg("wifi_ssid") != s_pcfg->wifi_ssid;
    copyArg("wifi_ssid", s_pcfg->wifi_ssid, sizeof(s_pcfg->wifi_ssid));
    copyPassword("wifi_pass", s_pcfg->wifi_pass, sizeof(s_pcfg->wifi_pass), new_ssid);
    ++s_pcfg->revision;               // newer than the backup in the STM32
    const bool stored = NVSConfigManager::saveConfig(*s_pcfg);
    Restore::settingsChanged();
    s_server.send(stored ? 200 : 500, stored ? "application/json" : "text/plain",
                  stored ? "{\"ok\":true}" : "Could not store the setting");
    GatewayWiFi::reconnect();         // after the answer: this page may be reached over that Wi-Fi
}

void WebServerManager::handleSaveLinkOrder() {
    if (!s_server.hasArg("lte_first") || (s_server.arg("lte_first") != "0" && s_server.arg("lte_first") != "1")) {
        s_server.send(400, "text/plain", "Unknown value");
        return;
    }
    if (!NetLink::lteEnabled(*s_pcfg)) {
        s_server.send(409, "text/plain", "Switch 4G on first");
        return;
    }
    if (!NetLink::setLteFirst(*s_pcfg, s_server.arg("lte_first") == "1")) {
        s_server.send(500, "text/plain", "Could not store the setting");
        return;
    }
    s_server.send(200, "application/json", "{\"ok\":true}");
}

void WebServerManager::handleRestart() {
    s_server.send(200, "text/plain", "Restarting.");
    delay(1000);
    ESP.restart();
}

/* ---------- live status ---------- */

static void setValue(JsonObject metric, const GenericPointTelemetry &point) {
    switch (point.type) {
    case GenericValueType::U32: metric["v"] = point.value.u32; break;
    case GenericValueType::I32: metric["v"] = point.value.i32; break;
    case GenericValueType::FLOAT: metric["v"] = point.value.real; break;
    case GenericValueType::FIXED: metric["v"] = point.value.number; break;
    default: metric["v"] = point.value.text; break;
    }
}

/* Every input in use, with "v" only if the logger has a value for it. */
static void addInputs(JsonArray out, const GenericTable &table) {
    const GenericDeviceTelemetry &tele = table.devices[GENERIC_IO_SLOT];
    for (uint8_t ch = 0; ch < IO_COUNT; ++ch) {
        const IoChannelConfig &c = s_iocfg->channel[ch];
        if (c.mode == IO_MODE_OFF) continue;
        JsonObject item = out.add<JsonObject>();
        item["c"] = ch;
        item["k"] = c.key;
        item["n"] = c.label;
        item["u"] = c.unit;
        for (uint8_t i = 0; i < tele.point_count; ++i) {
            const GenericPointTelemetry &point = table.points[tele.first_point + i];
            if (point.valid && point.type != GenericValueType::NONE && strcmp(point.key, c.key) == 0)
                setValue(item, point);
        }
    }
}

void WebServerManager::handleApiStatus() {
    const TelemetrySnapshot &snap = STM32UARTBridge::getLatestSnapshot();
    const RelayState &relays = STM32UARTBridge::getLatestRelay();
    const bool is_sta = (WiFi.status() == WL_CONNECTED);

    JsonDocument doc;
    JsonObject sys = doc["sys"].to<JsonObject>();
    sys["fw"] = FIRMWARE_VERSION;
    sys["board_id"] = s_pcfg->board_id;
    sys["wifi_ssid"] = is_sta ? String(s_pcfg->wifi_ssid) : (String("AP: ") + DeviceName::apSsid());
    sys["rssi"] = is_sta ? WiFi.RSSI() : 0;
    sys["ip"] = activeIp();
    sys["host"] = String(DeviceName::host()) + ".local";
    sys["ap_ssid"] = DeviceName::apSsid();
    sys["via"] = NetLink::viaName();                     // "Ethernet", "Wi-Fi" or "none"
    {
        const EthNet::Info e = EthNet::info();           // the ESP32's own Ethernet address (web, MQTT)
        sys["eth_up"] = EthNet::usable();
        sys["eth_ip"] = e.has_ip ? e.ip : "";
        sys["eth_dhcp"] = e.dhcp;
        sys["eth_hold"] = e.hold_s;                      // seconds Ethernet is paused; 0 = not paused
        sys["eth_why"] = e.hold_why;                     // 1 gateway silent, 2 no internet through the cable
        sys["lte_on"] = NetLink::lteEnabled(*s_pcfg);    // the 4G switch
        sys["lte_first"] = NetLink::lteFirst(*s_pcfg);   // order of Wi-Fi and 4G (Ethernet is always first)
    }
    sys["wifi_on"] = GatewayWiFi::stationEnabled();      // false: switched off by the user
    sys["wifi_up"] = GatewayWiFi::isConnected();
    sys["wifi_ip"] = GatewayWiFi::isConnected() ? WiFi.localIP().toString() : String("");
    sys["ap_ip"] = WiFi.softAPIP().toString();
    sys["ap_clients"] = WiFi.softAPgetStationNum();
    sys["mqtt"] = MQTTManager::isConnected();
    char server[160];
    snprintf(server, sizeof(server), "%s:%u", s_pcfg->mqtt_server, s_pcfg->mqtt_port);
    sys["mqtt_srv"] = server;
    sys["ntp"] = NTPTimeManager::getFormattedTime();
    sys["seq"] = snap.seq;
    sys["epoch"] = snap.epoch;
    sys["stm_age"] = STM32UARTBridge::secondsSinceLastFrame();
    /* The page asks for status only while it is open and visible, so this is
     * what drives the live reading; the answer is there on the next request. */
    STM32UARTBridge::requestLive();
    const GenericTable *live = STM32UARTBridge::getLiveDevices();
    sys["live"] = live != nullptr;

    JsonObject lte = doc["lte"].to<JsonObject>();
    lte["st"] = EC200::stateName(EC200::state());
    if (EC200::state() == EC200::State::READY) {
        const EC200::Info &in = EC200::info();
        lte["bars"] = in.bars;
        if (in.rssi != ec200parse::kNone) lte["rssi"] = in.rssi;
        if (in.rsrp != ec200parse::kNone) lte["rsrp"] = in.rsrp;
        if (in.rsrq != ec200parse::kNone) lte["rsrq"] = in.rsrq;
        if (in.reg != ec200parse::kNone) lte["reg"] = in.reg;
        lte["ok"] = ec200parse::registered(in.reg);
        lte["op"] = in.op;
        lte["tech"] = in.tech;
        lte["band"] = in.band;
        lte["sim"] = in.sim;
        lte["plmn"] = in.plmn;
        lte["rev"] = in.rev;
        lte["read"] = in.updated_ms != 0;
    }

    /* The cable is on the STM32; its state and its own (W5500) address come with every heartbeat answer. */
    uint8_t eth_state = 0;
    char eth_ip[16];
    if (STM32UARTBridge::ethernetLive(eth_state, eth_ip)) {
        JsonObject eth = doc["eth"].to<JsonObject>();
        eth["st"] = eth_state;
        eth["ip"] = eth_ip;
    }

    JsonObject rel = doc["relays"].to<JsonObject>();
    rel["r1"] = relays.r1;
    rel["r2"] = relays.r2;

    const GenericTable &table = live ? *live : snap.modbus;
    addInputs(doc["io"].to<JsonArray>(), table);

    JsonArray modbus = doc["modbus"].to<JsonArray>();
    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) {
        const GenericDeviceTelemetry &tele = table.devices[slot];
        const ModbusDeviceConfig &cfg = s_mcfg->devices[slot];
        JsonObject item = modbus.add<JsonObject>();
        item["name"] = cfg.display_name;
        item["key"] = cfg.device_key;
        item["enabled"] = cfg.enabled;
        item["online"] = tele.online;
        JsonArray metrics = item["metrics"].to<JsonArray>();
        for (uint8_t i = 0; i < tele.point_count; ++i) {
            const GenericPointTelemetry &point = table.points[tele.first_point + i];
            if (!point.valid || point.type == GenericValueType::NONE) continue;
            JsonObject metric = metrics.add<JsonObject>();
            metric["k"] = point.key;
            setValue(metric, point);
        }
    }
    sendJson(doc);
}

void WebServerManager::handleRelayToggle() {
    bool ok = false;
    if (s_server.hasArg("ch") && s_server.hasArg("st")) {
        uint8_t ch = (uint8_t)s_server.arg("ch").toInt();
        uint8_t st = (uint8_t)s_server.arg("st").toInt();
        if (s_relay_cb && ch >= 1 && ch <= 2 && st <= 1) {
            s_relay_cb(ch, st);
            ok = true;
        }
    }

    if (s_server.hasArg("ajax") || s_server.header("X-Requested-With") == "XMLHttpRequest") {
        s_server.send(ok ? 200 : 400, "application/json", ok ? "{\"status\":\"ok\"}" : "{\"error\":\"invalid params\"}");
    } else {
        s_server.sendHeader("Location", "/");
        s_server.send(303);
    }
}

void WebServerManager::handleWifiScan() {
    int16_t n = GatewayWiFi::scanComplete();

    if (n == WIFI_SCAN_RUNNING) {
        s_server.send(202, "application/json", "{\"status\":\"scanning\"}");
        return;
    }

    if (n == WIFI_SCAN_FAILED) {
        if (GatewayWiFi::requestScan()) {
            s_server.send(202, "application/json", "{\"status\":\"scanning\"}");
        } else {
            s_server.send(503, "application/json", "{\"status\":\"error\",\"error\":\"scan start failed\"}");
        }
        return;
    }

    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();

    for (int i = 0; i < n; ++i) {
        JsonObject item = arr.add<JsonObject>();
        item["ssid"] = WiFi.SSID(i);
        item["rssi"] = WiFi.RSSI(i);
        item["secure"] = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
        item["channel"] = WiFi.channel(i);
    }
    String response;
    response.reserve(1024);
    serializeJson(doc, response);
    GatewayWiFi::deleteScanResults();
    s_server.send(200, "application/json", response);
}

void WebServerManager::handleNtpSync() {
    bool synced = false;

    if (WiFi.status() == WL_CONNECTED) {
        NTPTimeManager::forceSync();

        // Wait up to 3 seconds for network time
        uint32_t start_w = millis();
        while (millis() - start_w < 3000) {
            if (NTPTimeManager::isTimeSynchronized()) {
                synced = true;
                break;
            }
            delay(100);
        }
    } else {
        synced = NTPTimeManager::isTimeSynchronized();
    }

    // Last resort (no internet / AP mode): use the clock of the browser.
    if (!synced && s_server.hasArg("epoch")) {
        uint32_t epoch = (uint32_t)strtoul(s_server.arg("epoch").c_str(), nullptr, 10);
        synced = NTPTimeManager::setFromEpoch(epoch, "browser");
    }

    if (!synced) {
        s_server.send(504, "application/json", "{\"status\":\"error\",\"error\":\"No time source available (NTP unreachable)\"}");
        return;
    }

    bool stm_ok = NTPTimeManager::syncToSTM32();

    JsonDocument doc;
    doc["status"] = "ok";
    doc["time"] = NTPTimeManager::getFormattedTime();
    doc["epoch"] = NTPTimeManager::getEpochSeconds();
    doc["source"] = NTPTimeManager::getSource();
    doc["stm32_synced"] = stm_ok;
    doc["message"] = stm_ok ? "Synchronized with NTP and dispatched to STM32!"
                            : "NTP time acquired, but STM32 UART link was busy.";

    String out;
    serializeJson(doc, out);
    s_server.send(200, "application/json", out);
}

/* ---------- Modbus table ----------
 * Device: {en,tpl,name,key,slave,ch,baud,fmt,poll,retry,pts:[point...]}
 * Point (array, to keep the transfer small):
 *   [en,pub,key,label,unit,fc,addr,regs,type,scale,offset,dec,transform,aux,param,a,b,c]
 */
static const size_t POINT_FIELDS = 18;
static const size_t MODBUS_BODY_LIMIT = 49152;

/* Collects small pieces and sends them in chunks of about 1 KB. */
static void chunk(String &buffer, const String &piece, bool flush = false) {
    buffer += piece;
    if (buffer.length() > 1024 || (flush && buffer.length() > 0)) {
        s_server.sendContent(buffer);
        buffer = "";
    }
}

static void streamDevice(String &buffer, const ModbusDeviceConfig &d,
                         const ModbusPointConfig *points) {
    JsonDocument doc;
    doc["en"] = d.enabled ? 1 : 0;
    doc["tpl"] = d.template_name;
    doc["name"] = d.display_name;
    doc["key"] = d.device_key;
    doc["slave"] = d.slave_id;
    doc["ch"] = d.channel;
    doc["baud"] = d.baud_rate;
    doc["fmt"] = d.serial_format;
    doc["poll"] = d.poll_interval_ms;
    doc["retry"] = d.offline_retry_ms;
    String piece;
    serializeJson(doc, piece);
    piece.remove(piece.length() - 1);   /* reopen the object for "pts" */
    piece += ",\"pts\":[";
    chunk(buffer, piece);

    for (uint8_t i = 0; i < d.point_count; ++i) {
        const ModbusPointConfig &p = points[i];
        doc.clear();
        JsonArray a = doc.to<JsonArray>();
        a.add(p.enabled ? 1 : 0);   a.add(p.publish ? 1 : 0);
        a.add(p.key);               a.add(p.label);             a.add(p.unit);
        a.add(p.function_code);     a.add(p.address);           a.add(p.register_count);
        a.add(static_cast<uint8_t>(p.data_type));
        a.add(p.scale);             a.add(p.offset);            a.add(p.decimals);
        a.add(static_cast<uint8_t>(p.transform));
        a.add(p.auxiliary_address); a.add(p.transform_parameter);
        a.add(p.source_a);          a.add(p.source_b);          a.add(p.source_c);
        String row;
        serializeJson(doc, row);
        if (i > 0) chunk(buffer, ",");
        chunk(buffer, row);
    }
    chunk(buffer, "]}");
}

static void beginJsonStream() {
    s_server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    s_server.send(200, "application/json", "");
}

void WebServerManager::handleApiModbus() {
    JsonDocument doc;
    doc["rev"] = s_mcfg->revision;
    doc["max"] = MODBUS_MAX_POINTS;
    doc["total"] = MODBUS_TOTAL_POINTS;
    JsonArray types = doc["types"].to<JsonArray>();
    for (uint8_t i = 0; i < static_cast<uint8_t>(ModbusDataType::COUNT); ++i)
        types.add(ModbusConfigManager::dataTypeName(static_cast<ModbusDataType>(i)));
    JsonArray calc = doc["calc"].to<JsonArray>();
    for (uint8_t i = 0; i <= static_cast<uint8_t>(ModbusTransform::LARKIN_SIGNED); ++i)
        calc.add(ModbusConfigManager::transformName(static_cast<ModbusTransform>(i)));

    String piece;
    serializeJson(doc, piece);
    piece.remove(piece.length() - 1);
    piece += ",\"devices\":[";

    beginJsonStream();
    String buffer;
    buffer.reserve(1536);
    chunk(buffer, piece);
    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) {
        if (slot > 0) chunk(buffer, ",");
        const ModbusDeviceConfig &d = s_mcfg->devices[slot];
        streamDevice(buffer, d, &s_mcfg->points[d.first_point]);
    }
    chunk(buffer, "]}", true);
    s_server.sendContent("");
}

void WebServerManager::handleApiTemplate() {
    if (!ModbusConfigManager::applyTemplate(s_draft, s_server.arg("name"))) {
        s_server.send(400, "text/plain", "Invalid template");
        return;
    }
    beginJsonStream();
    String buffer;
    buffer.reserve(1536);
    streamDevice(buffer, s_draft.device, s_draft.points);
    chunk(buffer, "", true);
    s_server.sendContent("");
}

/* ---------- uploaded templates ---------- */

void WebServerManager::handleApiTemplates() {
    s_server.send(200, "application/json", TemplateStore::list());
}

void WebServerManager::handleApiTemplateFile() {
    File file = TemplateStore::open(s_server.hasArg("id") ? s_server.arg("id").toInt() : -1);
    if (!file) {
        s_server.send(404, "text/plain", "No such template");
        return;
    }
    s_server.streamFile(file, "application/json");
    file.close();
}

void WebServerManager::handleSaveTemplate() {
    uint8_t id = 0;
    const char *error = TemplateStore::save(s_server.arg("plain"), id);
    if (error != nullptr) {
        s_server.send(400, "text/plain", error);
        return;
    }
    s_server.send(200, "application/json", "{\"id\":" + String(id) + "}");
}

void WebServerManager::handleDeleteTemplate() {
    if (!TemplateStore::remove(s_server.hasArg("id") ? s_server.arg("id").toInt() : -1)) {
        s_server.send(404, "text/plain", "No such template");
        return;
    }
    s_server.send(200, "text/plain", "Deleted");
}

/* Reads an integer and refuses values that would wrap in the target type. */
static bool readInt(JsonVariantConst value, long low, long high, long &out) {
    if (!value.is<long>()) return false;
    out = value.as<long>();
    return out >= low && out <= high;
}

static bool readPoint(JsonArrayConst a, ModbusPointConfig &p) {
    if (a.size() != POINT_FIELDS) return false;
    long en, pub, fc, addr, regs, type, dec, transform, aux, param, sa, sb, sc;
    if (!readInt(a[0], 0, 1, en) || !readInt(a[1], 0, 1, pub) ||
        !readInt(a[5], 0, 255, fc) || !readInt(a[6], 0, 65535, addr) ||
        !readInt(a[7], 0, 64, regs) ||
        !readInt(a[8], 0, static_cast<long>(ModbusDataType::COUNT) - 1, type) ||
        !a[9].is<float>() || !a[10].is<float>() || !readInt(a[11], 0, 6, dec) ||
        !readInt(a[12], 0, static_cast<long>(ModbusTransform::LARKIN_SIGNED), transform) ||
        !readInt(a[13], 0, 65535, aux) || !readInt(a[14], -128, 127, param) ||
        !readInt(a[15], -1, MODBUS_MAX_POINTS - 1, sa) ||
        !readInt(a[16], -1, MODBUS_MAX_POINTS - 1, sb) ||
        !readInt(a[17], -1, MODBUS_MAX_POINTS - 1, sc)) {
        return false;
    }
    memset(&p, 0, sizeof(p));
    p.enabled = en != 0;
    p.publish = pub != 0;
    strlcpy(p.key, a[2] | "", sizeof(p.key));
    strlcpy(p.label, a[3] | "", sizeof(p.label));
    strlcpy(p.unit, a[4] | "", sizeof(p.unit));
    p.function_code = static_cast<uint8_t>(fc);
    p.address = static_cast<uint16_t>(addr);
    p.register_count = static_cast<uint8_t>(regs);
    p.data_type = static_cast<ModbusDataType>(type);
    p.scale = a[9].as<float>();
    p.offset = a[10].as<float>();
    p.decimals = static_cast<uint8_t>(dec);
    p.transform = static_cast<ModbusTransform>(transform);
    p.auxiliary_address = static_cast<uint16_t>(aux);
    p.transform_parameter = static_cast<int8_t>(param);
    p.source_a = static_cast<int8_t>(sa);
    p.source_b = static_cast<int8_t>(sb);
    p.source_c = static_cast<int8_t>(sc);
    return true;
}

static bool readDevice(JsonObjectConst o, ModbusDeviceDraft &draft, String &reason) {
    ModbusDeviceConfig &d = draft.device;
    long en, slave, channel, baud, format, poll, retry;
    if (!readInt(o["en"], 0, 1, en) || !readInt(o["slave"], 1, 247, slave) ||
        !readInt(o["ch"], 0, 2, channel) || !readInt(o["baud"], 1200, 115200, baud) ||
        !readInt(o["fmt"], 0, 2, format) || !readInt(o["poll"], 100, 86400000L, poll) ||
        !readInt(o["retry"], 100, 86400000L, retry)) {
        reason = "Check slave ID (1..247), baud, poll and retry (at least 100 ms)";
        return false;
    }
    JsonArrayConst points = o["pts"];
    if (points.isNull() || points.size() > MODBUS_MAX_POINTS) {
        reason = "Too many points";
        return false;
    }
    memset(&draft, 0, sizeof(draft));
    d.enabled = en != 0;
    strlcpy(d.template_name, o["tpl"] | "custom", sizeof(d.template_name));
    strlcpy(d.display_name, o["name"] | "", sizeof(d.display_name));
    strlcpy(d.device_key, o["key"] | "", sizeof(d.device_key));
    d.slave_id = static_cast<uint8_t>(slave);
    d.channel = static_cast<uint8_t>(channel);
    d.baud_rate = static_cast<uint32_t>(baud);
    d.serial_format = static_cast<uint8_t>(format);
    d.poll_interval_ms = static_cast<uint32_t>(poll);
    d.offline_retry_ms = static_cast<uint32_t>(retry);
    for (JsonVariantConst row : points) {
        if (!readPoint(row.as<JsonArrayConst>(), draft.points[d.point_count])) {
            reason = "Invalid value in point " + String(d.point_count + 1);
            return false;
        }
        d.point_count++;
    }
    return true;
}

void WebServerManager::handleSaveModbus() {
    const String body = s_server.arg("plain");
    if (body.length() == 0 || body.length() > MODBUS_BODY_LIMIT) {
        s_server.send(400, "text/plain", "Configuration is empty or too large");
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, body)) {
        s_server.send(400, "text/plain", "Invalid configuration data");
        return;
    }
    JsonArrayConst devices = doc["devices"];
    if (devices.size() != MODBUS_DEVICE_SLOTS) {
        s_server.send(400, "text/plain", "Wrong number of devices");
        return;
    }

    s_modbus_edit_buffer = *s_mcfg;
    ModbusSystemConfig &candidate = s_modbus_edit_buffer;
    String reason;
    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) {
        if (!readDevice(devices[slot].as<JsonObjectConst>(), s_draft, reason)) {
            s_server.send(400, "text/plain", "Device " + String(slot + 1) + ": " + reason);
            return;
        }
        if (!ModbusConfigManager::putDevice(candidate, slot, s_draft)) {
            s_server.send(400, "text/plain", "Too many points: at most 256 in total");
            return;
        }
    }
    if (!ModbusConfigManager::validate(candidate, reason)) {
        s_server.send(400, "text/plain", "Rejected: " + reason);
        return;
    }
    if (!ModbusConfigManager::save(candidate)) {
        s_server.send(500, "text/plain", "Could not store configuration");
        return;
    }
    *s_mcfg = candidate;
    s_pcfg->goodwe_enabled = s_mcfg->devices[0].enabled;
    NVSConfigManager::saveConfig(*s_pcfg);
    const bool sent = STM32UARTBridge::sendModbusConfig(*s_mcfg);
    Restore::setupSaved(sent);
    Serial.printf("[WEB] Modbus revision %lu saved; STM32 transfer %s\r\n",
                  (unsigned long)s_mcfg->revision, sent ? "started" : "failed");
    if (!sent) {
        s_server.send(503, "text/plain", "Saved on the gateway, but the STM32 did not acknowledge. Save again or reboot.");
        return;
    }
    s_server.send(200, "text/plain", "Saved and applied");
}

/* ---------- board inputs ----------
 * {"ch":[{mode,invert,dec,key,label,unit,low,high,param} x 6]}: AI1..AI4, DI1, DI2. */
void WebServerManager::handleApiIo() {
    JsonDocument doc;
    JsonArray list = doc["ch"].to<JsonArray>();
    for (const IoChannelConfig &c : s_iocfg->channel) {
        JsonObject o = list.add<JsonObject>();
        o["mode"] = c.mode;
        o["invert"] = c.invert;
        o["dec"] = c.decimals;
        o["key"] = c.key;
        o["label"] = c.label;
        o["unit"] = c.unit;
        o["low"] = c.low;
        o["high"] = c.high;
        o["param"] = c.param;
    }
    sendJson(doc);
}

static bool readChannel(JsonObjectConst o, IoChannelConfig &c) {
    long mode, invert, decimals;
    if (!readInt(o["mode"], 0, 2, mode) || !readInt(o["invert"], 0, 1, invert) ||
        !readInt(o["dec"], 0, 6, decimals) || !o["low"].is<float>() || !o["high"].is<float>() ||
        !o["param"].is<float>()) {
        return false;
    }
    memset(&c, 0, sizeof(c));
    c.mode = static_cast<uint8_t>(mode);
    c.invert = static_cast<uint8_t>(invert);
    c.decimals = static_cast<uint8_t>(decimals);
    strlcpy(c.key, o["key"] | "", sizeof(c.key));
    strlcpy(c.label, o["label"] | "", sizeof(c.label));
    strlcpy(c.unit, o["unit"] | "", sizeof(c.unit));
    c.low = o["low"].as<float>();
    c.high = o["high"].as<float>();
    c.param = o["param"].as<float>();
    return true;
}

void WebServerManager::handleSaveIo() {
    const String body = s_server.arg("plain");
    JsonDocument doc;
    if (body.length() == 0 || body.length() > 4096 || deserializeJson(doc, body)) {
        s_server.send(400, "text/plain", "Invalid input setup");
        return;
    }
    JsonArrayConst list = doc["ch"];
    static IoSystemConfig candidate;
    bool ok = list.size() == IO_COUNT;
    for (uint8_t i = 0; ok && i < IO_COUNT; ++i) {
        ok = readChannel(list[i].as<JsonObjectConst>(), candidate.channel[i]);
    }
    if (!ok) {
        s_server.send(400, "text/plain", "A field is empty or not a number");
        return;
    }
    String reason;
    if (!IoConfigManager::validate(candidate, reason)) {
        s_server.send(400, "text/plain", "Rejected: " + reason);
        return;
    }
    /* The Modbus table must still be valid with these inputs. */
    ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(candidate));
    if (!ModbusConfigManager::validate(*s_mcfg, reason)) {
        ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(*s_iocfg));
        s_server.send(400, "text/plain", "Rejected: " + reason);
        return;
    }
    if (!IoConfigManager::save(candidate)) {
        ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(*s_iocfg));
        s_server.send(500, "text/plain", "Could not store the input setup");
        return;
    }
    *s_iocfg = candidate;
    /* A new revision, so the STM32 takes the setup even if this transfer fails. */
    if (!ModbusConfigManager::save(*s_mcfg)) {
        s_server.send(500, "text/plain", "Could not store configuration");
        return;
    }
    const bool sent = STM32UARTBridge::sendModbusConfig(*s_mcfg);
    Restore::setupSaved(sent);
    if (!sent) {
        s_server.send(503, "text/plain", "Saved on the gateway, but the STM32 did not acknowledge. Is its firmware up to date?");
        return;
    }
    s_server.send(200, "application/json", "{\"rev\":" + String(s_mcfg->revision) + "}");
}

void WebServerManager::handleIoCounter() {
    const long channel = s_server.arg("ch").toInt();
    const String text = s_server.arg("value");
    char *end = nullptr;
    const double total = strtod(text.c_str(), &end);
    if (channel < IO_AI_COUNT || channel >= IO_COUNT || s_iocfg->channel[channel].mode != IO_MODE_COUNTER ||
        text.length() == 0 || *end != '\0' || !(total >= 0.0 && total < 1.0e13)) {
        s_server.send(400, "text/plain", "Enter a number of 0 or more for a saved counter input");
        return;
    }
    if (!STM32UARTBridge::setCounter(static_cast<uint8_t>(channel), total)) {
        s_server.send(502, "text/plain", "The logger did not accept the value");
        return;
    }
    s_server.send(200, "text/plain", "Counter set");
}

/* Sends one read request to the STM32 and returns the raw response. */
void WebServerManager::handleModbusTest() {
    const long channel = s_server.arg("ch").toInt();
    const long baud = s_server.arg("baud").toInt();
    const long format = s_server.arg("fmt").toInt();
    const String hex = s_server.arg("hex");

    /* The text goes into a UART frame, so nothing but hex and spaces may pass.
     * The STM32 checks the content (read functions only). */
    bool clean = hex.length() > 0 && hex.length() <= 32;
    for (size_t i = 0; clean && i < hex.length(); ++i) {
        clean = isxdigit(static_cast<unsigned char>(hex[i])) || hex[i] == ' ';
    }
    if (!clean || channel < 0 || channel > 2 || baud < 1200 || baud > 115200 ||
        format < 0 || format > 2) {
        s_server.send(400, "text/plain", "Invalid request");
        return;
    }

    bool ok = false;
    String result;
    if (!STM32UARTBridge::rawRequest(channel, baud, format, hex.c_str(), ok, result)) {
        s_server.send(504, "text/plain", "No reply from the STM32. Is its firmware up to date?");
        return;
    }
    if (!ok) {
        s_server.send(502, "text/plain",
                      result == "TIMEOUT" ? "No response from the device"
                                          : "The STM32 rejected the request (" + result + ")");
        return;
    }
    s_server.send(200, "application/json", "{\"rx\":\"" + result + "\"}");
}

void WebServerManager::handleNotFound() {
    s_server.send(404, "text/plain", "Page Not Found");
}

void WebServerManager::handleOtaUploadData() {
    HTTPUpload &upload = s_server.upload();

    if (upload.status == UPLOAD_FILE_START) {
        s_ota_upload_allowed = s_pcfg && validOtaCsrf();
        if (!s_ota_upload_allowed) return;
        Serial.printf("[WEB] OTA upload started: %s\r\n", upload.filename.c_str());
        OTAManager::beginLocalUpload(upload.filename);
    } else if (!s_ota_upload_allowed) {
        return;
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        OTAManager::writeLocalUpload(upload.buf, upload.currentSize);
    } else if (upload.status == UPLOAD_FILE_END) {
        if (OTAManager::state() == OTAState::UPLOADING) {
            OTAManager::finishLocalUpload();
        }
        Serial.printf("[WEB] OTA upload finished: %u bytes\r\n",
                      static_cast<unsigned>(upload.totalSize));
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        OTAManager::abortLocalUpload("browser upload aborted");
    }
}

void WebServerManager::handleOtaUploadComplete() {
    if (!validOtaCsrf()) {
        s_server.send(403, "application/json", "{\"status\":\"error\",\"error\":\"invalid CSRF token\"}");
        return;
    }

    bool success = OTAManager::state() == OTAState::REBOOT_PENDING;
    JsonDocument doc;
    doc["status"] = success ? "ok" : "error";
    if (success) {
        doc["message"] = "Firmware accepted. Gateway will reboot into the new image.";
    } else {
        doc["error"] = OTAManager::lastError();
    }
    String response;
    serializeJson(doc, response);
    s_server.send(success ? 200 : 400, "application/json", response);
    s_ota_upload_allowed = false;
}

void WebServerManager::handleOtaStatus() {
    JsonDocument doc;
    doc["state"] = OTAManager::stateText();
    doc["progress"] = static_cast<uint32_t>(OTAManager::progress());
    doc["total"] = static_cast<uint32_t>(OTAManager::total());
    doc["error"] = OTAManager::lastError();
    doc["version"] = FIRMWARE_VERSION;
    String response;
    serializeJson(doc, response);
    s_server.send(200, "application/json", response);
}
