#include "mqtt_client.h"
#include "config.h"
#include "ntp_time.h"
#include "ota_manager.h"
#include "inv_control.h"
#include "net_link.h"
#include <WiFi.h>
#include <MQTT.h>
#include <ArduinoJson.h>

static WiFiClient s_wifi_client;
static MQTTClient s_mqtt(16384);
static SystemConfig s_cfg;
/* Kept out of loopTask's stack. A local 8192-byte buffer exhausted the
 * Arduino loop task and triggered FreeRTOS's stack-overflow hook. */
static char s_json_buffer[16384];

static RelayCmdReceivedCallback s_relay_cmd_cb = nullptr;
static TelemetryDeliveredCallback s_delivered_cb = nullptr;

static uint32_t s_last_reconnect_attempt = 0;
static uint32_t s_last_wait_log = 0;
static bool s_status_publish_suppressed = false;
static const uint32_t MQTT_RECONNECT_INTERVAL_MS = 15000UL;
static const uint32_t MQTT_CONNECT_TIMEOUT_MS = 1500UL;
static const uint32_t MQTT_ACK_TIMEOUT_MS = 5000UL;

static constexpr size_t CMD_ID_CAPACITY = 65;
static constexpr uint32_t CMD_ACK_TIMEOUT_MS = 10000U;
static constexpr size_t RECENT_CMD_COUNT = 8;

struct PendingRelayCommand {
    bool active;
    char id[CMD_ID_CAPACITY];
    uint8_t channel;
    uint8_t state;
    uint32_t started_ms;
};

struct RecentRelayCommand {
    bool valid;
    char id[CMD_ID_CAPACITY];
    uint8_t channel;
    uint8_t state;
};

static PendingRelayCommand s_pending_relays[2] = {};
static RecentRelayCommand s_recent_commands[RECENT_CMD_COUNT] = {};
static size_t s_recent_command_next = 0;

static bool publishCommandAck(const char *id, const char *result, const char *reason,
                              const char *work_mode = nullptr,
                              const char *modbus_exc = nullptr) {
    if (!s_mqtt.connected() || !id || id[0] == '\0') return false;

    JsonDocument doc;
    doc["v"] = CONTRACT_VERSION;
    doc["id"] = id;
    doc["boardId"] = s_cfg.board_id;
    doc["result"] = result;
    if (reason) {
        doc["reason"] = reason;
    } else {
        // The web command contract explicitly requires JSON null on success.
        doc["reason"] = nullptr;
    }
    // Optional inverter details (only present for deviceId "inv_gw" commands).
    if (work_mode) doc["workMode"] = work_mode;
    if (modbus_exc) doc["modbusException"] = modbus_exc;
    doc["ts"] = NTPTimeManager::getEpochSeconds();

    char payload[384];
    size_t len = serializeJson(doc, payload, sizeof(payload));
    if (len == 0 || len >= sizeof(payload)) {
        Serial.println("[MQTT-CMD] ACK serialization failed");
        return false;
    }

    String ack_topic = String(s_cfg.topic_cmd) + "/ack";
    bool ok = s_mqtt.publish(ack_topic, payload, false, 1);
    Serial.printf("[MQTT-CMD] ACK %s to %s: %s\r\n",
                  ok ? "published" : "failed", ack_topic.c_str(), payload);
    return ok;
}

static PendingRelayCommand *findPendingById(const char *id) {
    for (PendingRelayCommand &pending : s_pending_relays) {
        if (pending.active && strcmp(pending.id, id) == 0) return &pending;
    }
    return nullptr;
}

static const RecentRelayCommand *findRecentById(const char *id) {
    for (const RecentRelayCommand &recent : s_recent_commands) {
        if (recent.valid && strcmp(recent.id, id) == 0) return &recent;
    }
    return nullptr;
}

static void rememberCompletedCommand(const PendingRelayCommand &pending) {
    RecentRelayCommand &recent = s_recent_commands[s_recent_command_next];
    recent.valid = true;
    strlcpy(recent.id, pending.id, sizeof(recent.id));
    recent.channel = pending.channel;
    recent.state = pending.state;
    s_recent_command_next = (s_recent_command_next + 1U) % RECENT_CMD_COUNT;
}

static bool parseRelayDeviceId(const char *device_id, uint8_t &channel) {
    if (!device_id || strncmp(device_id, "relay", 5) != 0 || device_id[6] != '\0') {
        return false;
    }
    if (device_id[5] < '1' || device_id[5] > '2') return false; /* HW v2: two relays */
    channel = static_cast<uint8_t>(device_id[5] - '0');
    return true;
}

static const char *returnCodeText(int rc) {
    switch (rc) {
    case 0: return "accepted";
    case 1: return "unacceptable protocol version";
    case 2: return "client id rejected";
    case 3: return "server unavailable";
    case 4: return "BAD USERNAME OR PASSWORD";
    case 5: return "NOT AUTHORIZED (user/client id/ACL)";
    default: return "unknown";
    }
}

static const char *lastErrorText(lwmqtt_err_t e) {
    switch (e) {
    case LWMQTT_SUCCESS: return "none";
    case LWMQTT_BUFFER_TOO_SHORT: return "MQTT packet buffer too short";
    case LWMQTT_VARNUM_OVERFLOW: return "MQTT variable number overflow";
    case LWMQTT_NETWORK_FAILED_CONNECT: return "TCP connect failed (host/port/firewall)";
    case LWMQTT_NETWORK_TIMEOUT: return "network timeout (no CONNACK)";
    case LWMQTT_NETWORK_FAILED_READ: return "network read failed (broker closed connection)";
    case LWMQTT_NETWORK_FAILED_WRITE: return "network write failed";
    case LWMQTT_REMAINING_LENGTH_OVERFLOW: return "MQTT remaining length overflow";
    case LWMQTT_REMAINING_LENGTH_MISMATCH: return "MQTT remaining length mismatch";
    case LWMQTT_MISSING_OR_WRONG_PACKET: return "missing or unexpected MQTT ACK packet";
    case LWMQTT_CONNECTION_DENIED: return "connection denied by broker";
    case LWMQTT_FAILED_SUBSCRIPTION: return "broker rejected subscription (ACL)";
    case LWMQTT_SUBACK_ARRAY_OVERFLOW: return "SUBACK array overflow";
    case LWMQTT_PONG_TIMEOUT: return "PING response timeout";
    default: return "other";
    }
}

namespace {
struct DataAdder {
    JsonArray &data;
    explicit DataAdder(JsonArray &a) : data(a) {}

    template <typename T>
    void operator()(const char *key, const T &val) const {
        JsonObject item = data.add<JsonObject>();
        item["k"] = key;
        item["v"] = val;
    }
};
} // namespace

static bool addGenericBatches(JsonArray &batch, const TelemetrySnapshot &snap, uint32_t epoch_ts) {
    bool generic = snap.config_revision != 0U;
    for (uint8_t slot = 0; slot < GENERIC_SLOTS; ++slot) {
        const GenericDeviceTelemetry &d = snap.modbus.devices[slot];
        if (!d.enabled) continue;
        generic = true;
        JsonObject device = batch.add<JsonObject>();
        device["d"] = d.device_key;
        device["ts"] = epoch_ts;
        JsonArray data = device["data"].to<JsonArray>();
        DataAdder add(data);
        for (uint8_t i = 0; i < d.point_count; ++i) {
            const GenericPointTelemetry &p = snap.modbus.points[d.first_point + i];
            if (!p.valid || p.key[0] == '\0') continue;
            switch (p.type) {
            case GenericValueType::U32: add(p.key, p.value.u32); break;
            case GenericValueType::I32: add(p.key, p.value.i32); break;
            case GenericValueType::FLOAT: add(p.key, p.value.real); break;
            case GenericValueType::TEXT: add(p.key, p.value.text); break;
            case GenericValueType::FIXED: add(p.key, p.value.number); break;
            default: break;
            }
        }
        if (data.size() == 0U) batch.remove(batch.size() - 1U);
    }
    return generic;
}

bool MQTTManager::publishCommandResult(const char *id, const char *result, const char *reason,
                                        const char *work_mode, const char *modbus_exc) {
    return publishCommandAck(id, result, reason, work_mode, modbus_exc);
}

void MQTTManager::setOnRelayCmd(RelayCmdReceivedCallback cb) {
    s_relay_cmd_cb = cb;
}

void MQTTManager::setOnTelemetryDelivered(TelemetryDeliveredCallback cb) {
    s_delivered_cb = cb;
}

void MQTTManager::reloadConfig(const SystemConfig &cfg) {
    s_cfg = cfg;
    if (s_mqtt.connected()) {
        s_mqtt.disconnect();
    }
    s_mqtt.begin(s_cfg.mqtt_server, s_cfg.mqtt_port, s_wifi_client);
    s_last_reconnect_attempt = 0;
    s_status_publish_suppressed = false;
}

void MQTTManager::init(const SystemConfig &cfg) {
    s_cfg = cfg;
    s_mqtt.begin(s_cfg.mqtt_server, s_cfg.mqtt_port, s_wifi_client);
    s_mqtt.onMessage(onMqttMessage);
    // Keep failed broker attempts short because MQTT and HTTP share loopTask.
    s_mqtt.setOptions(60, true, MQTT_CONNECT_TIMEOUT_MS);
}

bool MQTTManager::isConnected() {
    return s_mqtt.connected();
}

bool MQTTManager::publishOtaResponse(const String &message) {
    if (!s_mqtt.connected() || message.length() == 0) return false;
    Serial.printf("[MQTT-TX] OTA response to %s: %s\r\n",
                  s_cfg.topic_cmd, message.c_str());
    return s_mqtt.publish(s_cfg.topic_cmd, message, false, 1);
}

void MQTTManager::connect() {
    if (!NetLink::online()) return;

    // Contract: every "ts" must be a real UTC time (>= 2026-01-01). Like the
    // reference sketch, do not connect/publish before the clock is valid.
    if (!NTPTimeManager::isTimeSynchronized()) {
        uint32_t now = millis();
        if (now - s_last_wait_log >= 10000) {
            s_last_wait_log = now;
            Serial.println("[MQTT] Waiting for a valid clock (NTP) before connecting...");
        }
        return;
    }

    Serial.printf("[MQTT] Connecting to %s:%u as %s...\r\n",
                  s_cfg.mqtt_server, s_cfg.mqtt_port, s_cfg.board_id);

    // Bound TCP/CONNACK waits so an offline broker cannot stall the web UI.
    s_mqtt.setTimeout(MQTT_CONNECT_TIMEOUT_MS);

    // 1. Prepare LWT Payload
    char will_payload[128];
    snprintf(will_payload, sizeof(will_payload),
             "{\"v\":%d,\"boardId\":\"%s\",\"online\":false}",
             CONTRACT_VERSION, s_cfg.board_id);

    // 2. Set LWT before connect(): QoS 1, Retain = true
    s_mqtt.setWill(s_cfg.topic_status, will_payload, true, 1);

    // 3. Connect: ClientID == BoardID, User, Pass
    const char *user = strlen(s_cfg.mqtt_user) > 0 ? s_cfg.mqtt_user : s_cfg.board_id;
    const char *pass = strlen(s_cfg.mqtt_pass) > 0 ? s_cfg.mqtt_pass : s_cfg.board_id;

    bool connected = s_mqtt.connect(s_cfg.board_id, user, pass);

    if (connected) {
        Serial.println("[MQTT] Connected successfully!");

        // QoS 1 publish/subscribe operations need enough time for PUBACK and
        // SUBACK, especially across a WAN. This does not lengthen TCP retries;
        // connect() resets the shorter timeout before every new attempt.
        s_mqtt.setTimeout(MQTT_ACK_TIMEOUT_MS);

        // Subscribe before publishing status. Some broker ACLs allow the
        // command topic but close the connection when status is published.
        // In that case the next reconnect can keep command reception alive by
        // suppressing only the optional online-status publish.
        bool sub_ok = s_mqtt.subscribe(s_cfg.topic_cmd, 1);
        Serial.printf("[MQTT] Subscribed to %s (%s)\r\n",
                      s_cfg.topic_cmd, sub_ok ? "OK" : "FAILED");
        if (!sub_ok) {
            lwmqtt_err_t error = s_mqtt.lastError();
            Serial.printf("[MQTT] Subscribe error=%d (%s)\r\n",
                          (int)error, lastErrorText(error));
            return;
        }

        if (s_status_publish_suppressed) {
            Serial.println("[MQTT] Online status publish skipped after previous broker rejection");
            return;
        }

        // Publish Online Status: Retained = true, QoS = 1
        uint32_t ts = NTPTimeManager::getEpochSeconds();
        char online_payload[256];
        snprintf(online_payload, sizeof(online_payload),
                 "{\"v\":%d,\"boardId\":\"%s\",\"online\":true,\"ts\":%lu,\"fw\":\"%s\"}",
                 CONTRACT_VERSION, s_cfg.board_id, (unsigned long)ts, FIRMWARE_VERSION);

        bool status_ok = s_mqtt.publish(s_cfg.topic_status, online_payload, true, 1);
        Serial.printf("[MQTT] Status publish %s to %s\r\n",
                      status_ok ? "OK" : "FAILED", s_cfg.topic_status);
        if (!status_ok) {
            lwmqtt_err_t error = s_mqtt.lastError();
            s_status_publish_suppressed = true;
            Serial.printf("[MQTT] Status publish error=%d (%s); will reconnect without status publish\r\n",
                          (int)error, lastErrorText(error));
            return;
        }
    } else {
        int rc = (int)s_mqtt.returnCode();
        lwmqtt_err_t le = s_mqtt.lastError();
        Serial.printf("[MQTT] Failed to connect: returnCode=%d (%s), lastError=%d (%s)\r\n",
                      rc, returnCodeText(rc), (int)le, lastErrorText(le));
        Serial.printf("[MQTT] used host=%s port=%u clientId=%s user=%s\r\n", s_cfg.mqtt_server,
                      s_cfg.mqtt_port, s_cfg.board_id, user);
    }
}

void MQTTManager::onMqttMessage(String &topic, String &payload) {
    Serial.printf("[MQTT-RX] Topic: %s, Payload: %s\r\n", topic.c_str(), payload.c_str());

    String trimmed = payload;
    trimmed.trim();

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, payload);

    bool is_fw_update = trimmed.equalsIgnoreCase("fwupdate");
    String request_id;
    String target;

    if (!err) {
        if (doc.is<const char *>()) {
            const char *command = doc.as<const char *>();
            is_fw_update = command && String(command).equalsIgnoreCase("fwupdate");
        } else if (doc.is<JsonObject>()) {
            String command = doc["cmd"] | "";
            is_fw_update = command.equalsIgnoreCase("fwupdate");
            request_id = String(doc["requestId"] | "");
            target = String(doc["target"] | "");
        }
    }

    if (is_fw_update && topic == s_cfg.topic_cmd) {
        if (target.length() > 0 && target != s_cfg.board_id) {
            Serial.printf("[OTA] Ignoring update targeted at '%s'\r\n", target.c_str());
            return;
        }

        if (OTAManager::requestRemoteUpdate(request_id)) {
            String response = "FW update accepted for " + String(s_cfg.board_id) +
                              "\ncurrent version: " FIRMWARE_VERSION +
                              "\nchecking remote firmware...";
            publishOtaResponse(response);
        } else {
            String response = "FW update rejected for " + String(s_cfg.board_id) +
                              "\nversion: " FIRMWARE_VERSION +
                              "\nreason: " + OTAManager::lastError();
            publishOtaResponse(response);
        }
        return;
    }

    // The broker may echo our response because this device publishes and
    // subscribes to the same command topic. Never parse it as a command.
    if (trimmed.startsWith("FW update ")) return;

    if (err) {
        Serial.printf("[MQTT-RX] JSON parse failed: %s\r\n", err.c_str());
        return;
    }

    // ---- Command contract v3 (see MQTT_RELAY_CONTROL.md) ----
    const char *id = doc["id"] | "";
    if (strlen(id) == 0 || strlen(id) >= CMD_ID_CAPACITY) {
        Serial.println("[MQTT-CMD] Rejected command: missing or oversized id");
        return; // There is no safe correlation id for an ACK.
    }

    auto reject = [id](const char *reason) {
        Serial.printf("[MQTT-CMD] Rejected id=%s: %s\r\n", id, reason);
        publishCommandAck(id, "rejected", reason);
    };

    if (!doc["v"].is<int>() || doc["v"].as<int>() != CONTRACT_VERSION) {
        reject("unsupported_version");
        return;
    }
    if (!doc["deviceId"].is<const char *>() ||
        !doc["cmd"].is<const char *>() ||
        !doc["val"].is<int>() ||
        !doc["ts"].is<uint32_t>() ||
        !doc["exp"].is<uint32_t>()) {
        reject("invalid_payload");
        return;
    }

    const bool is_inverter = strcmp(doc["deviceId"].as<const char *>(), "inv_gw") == 0;

    uint8_t channel = 0;
    if (!is_inverter && !parseRelayDeviceId(doc["deviceId"].as<const char *>(), channel)) {
        reject("unknown_device");
        return;
    }
    if (strcmp(doc["cmd"].as<const char *>(), "set") != 0) {
        reject("unsupported_command");
        return;
    }

    int requested_state = doc["val"].as<int>();
    // Relays: 0/1. Inverter (inv_gw): 0 = power off, 1 = power on, 2 = restart.
    if (requested_state < 0 || requested_state > (is_inverter ? 2 : 1)) {
        reject("invalid_value");
        return;
    }

    uint32_t issued_at = doc["ts"].as<uint32_t>();
    uint32_t expires_at = doc["exp"].as<uint32_t>();
    uint32_t now_epoch = NTPTimeManager::getEpochSeconds();
    if (expires_at < issued_at || now_epoch > expires_at) {
        reject("expired");
        return;
    }

    if (is_inverter) {
        if (InverterControl::isPendingId(id)) {
            Serial.printf("[MQTT-CMD] Duplicate pending inverter command ignored: %s\r\n", id);
            return;
        }
        if (InverterControl::republishIfCompleted(id)) {
            return; // QoS 1 redelivery: same result again, no second inverter action.
        }
        const char *why = InverterControl::start(id, (uint8_t)requested_state, "mqtt");
        if (why) reject(why);
        return; // The result is published by InverterControl when the STM32 answers.
    }

    if (findPendingById(id)) {
        // QoS 1 may redeliver while the original command is still executing.
        Serial.printf("[MQTT-CMD] Duplicate pending command ignored: %s\r\n", id);
        return;
    }
    if (findRecentById(id)) {
        // Re-publish the previous successful result without operating the relay again.
        publishCommandAck(id, "done", nullptr);
        return;
    }

    PendingRelayCommand &pending = s_pending_relays[channel - 1U];
    if (pending.active) {
        reject("device_busy");
        return;
    }
    if (!s_relay_cmd_cb) {
        reject("device_unavailable");
        return;
    }

    pending.active = true;
    strlcpy(pending.id, id, sizeof(pending.id));
    pending.channel = channel;
    pending.state = static_cast<uint8_t>(requested_state);
    pending.started_ms = millis();

    Serial.printf("[MQTT-CMD] Executing id=%s: Relay %u -> %u\r\n",
                  pending.id, pending.channel, pending.state);
    s_relay_cmd_cb(pending.channel, pending.state);
}

void MQTTManager::handleRelayAck(uint8_t channel, uint8_t state) {
    if (channel < 1 || channel > 2) return;
    PendingRelayCommand &pending = s_pending_relays[channel - 1U];
    if (!pending.active) return; // Web UI/local relay operation, not an MQTT command.

    if (state != pending.state) {
        publishCommandAck(pending.id, "failed", "state_mismatch");
        pending.active = false;
        return;
    }

    publishCommandAck(pending.id, "done", nullptr);
    rememberCompletedCommand(pending);
    pending.active = false;
}

void MQTTManager::process() {
    // The link changed (Ethernet came or went): the old connection runs over the other interface and
    // would only notice after the keep-alive. Start again at once over the new one.
    static NetLink::Via s_last_via = NetLink::Via::NONE;
    const NetLink::Via via = NetLink::via();
    NetLink::report(s_mqtt.connected());      // failover: Ethernet without internet is paused
    if (via != s_last_via) {
        if (s_mqtt.connected()) {
            Serial.printf("[MQTT] Link changed from %s to %s: reconnecting\r\n", NetLink::viaName(s_last_via),
                          NetLink::viaName(via));
            s_mqtt.disconnect();
            s_last_reconnect_attempt = millis() - MQTT_RECONNECT_INTERVAL_MS;   // try again now
        }
        s_last_via = via;
    }
    if (via == NetLink::Via::NONE) {
        return;
    }

    // Maintain MQTT event loop (keep-alive, incoming messages, puback)
    s_mqtt.loop();

    if (!s_mqtt.connected()) {
        uint32_t now = millis();
        if (now - s_last_reconnect_attempt >= MQTT_RECONNECT_INTERVAL_MS) {
            s_last_reconnect_attempt = now;
            connect();
        }
    }

    uint32_t cmd_now = millis();
    for (PendingRelayCommand &pending : s_pending_relays) {
        if (pending.active && cmd_now - pending.started_ms >= CMD_ACK_TIMEOUT_MS) {
            publishCommandAck(pending.id, "failed", "stm32_timeout");
            pending.active = false;
        }
    }

    if (s_mqtt.connected()) {
        String ota_message;
        if (OTAManager::peekMqttMessage(ota_message) && publishOtaResponse(ota_message)) {
            OTAManager::acknowledgeMqttMessage();
        }
    }
}

bool MQTTManager::publishTelemetry(const TelemetrySnapshot &snap, uint32_t epoch_ts) {
    if (!s_mqtt.connected()) {
        Serial.println("[MQTT] Cannot publish telemetry: MQTT disconnected");
        return false;
    }
    if ((uint64_t)epoch_ts < MIN_VALID_EPOCH) {
        Serial.printf("[MQTT] Refusing to publish: ts=%lu is not a valid UTC time\r\n", (unsigned long)epoch_ts);
        return false;
    }

    JsonDocument doc;
    doc["v"] = CONTRACT_VERSION;
    doc["boardId"] = s_cfg.board_id;
    char seq_text[16];
    snprintf(seq_text, sizeof(seq_text), "%lu", (unsigned long)snap.seq);
    doc["seq"] = seq_text;

    JsonArray batch = doc["batch"].to<JsonArray>();
    bool generic = addGenericBatches(batch, snap, epoch_ts);

    if (!generic) {
        JsonObject inverter = batch.add<JsonObject>();
        inverter["d"] = "inv_gw";
        inverter["ts"] = epoch_ts;
        JsonArray inverter_data = inverter["data"].to<JsonArray>();
        DataAdder addInverter(inverter_data);

        const GoodWeTelemetry &g = snap.goodwe;
#define ADD_VAL(flag,key,value) do { if (flag) addInverter(key,value); } while(0)
    ADD_VAL(g.has_device_serial,"serial",g.device_serial);
    ADD_VAL(g.has_device_type,"model",g.device_type);
    ADD_VAL(g.has_error_code,"err_code",g.error_code);
    ADD_VAL(g.has_operating_hours,"run_hours",g.operating_hours_total);
    ADD_VAL(g.has_working_status,"inv_status",g.working_status);
    ADD_VAL(g.has_grid_connection_status,"grid_status",g.grid_connection_status);
    ADD_VAL(g.has_inverter_temperature,"t_int",g.inverter_temperature);
    ADD_VAL(g.has_mppt1_voltage,"mppt1_v",g.mppt1_voltage);
    ADD_VAL(g.has_mppt1_current,"mppt1_i",g.mppt1_current);
    ADD_VAL(g.has_mppt1_power,"mppt1_p",g.mppt1_power);
    ADD_VAL(g.has_mppt2_voltage,"mppt2_v",g.mppt2_voltage);
    ADD_VAL(g.has_mppt2_current,"mppt2_i",g.mppt2_current);
    ADD_VAL(g.has_mppt2_power,"mppt2_p",g.mppt2_power);
    ADD_VAL(g.has_pv_power_total,"pv_p",g.pv_power_total);
    ADD_VAL(g.has_active_power,"inv_p_out",g.active_power);
    ADD_VAL(g.has_power_factor,"pf",g.power_factor);
    ADD_VAL(g.has_phase_a_voltage,"v_a",g.phase_a_voltage);
    ADD_VAL(g.has_phase_b_voltage,"v_b",g.phase_b_voltage);
    ADD_VAL(g.has_phase_c_voltage,"v_c",g.phase_c_voltage);
    ADD_VAL(g.has_phase_a_current,"i_a",g.phase_a_current);
    ADD_VAL(g.has_phase_b_current,"i_b",g.phase_b_current);
    ADD_VAL(g.has_phase_c_current,"i_c",g.phase_c_current);
    ADD_VAL(g.has_phase_a_frequency,"f_a",g.phase_a_frequency);
    ADD_VAL(g.has_phase_b_frequency,"f_b",g.phase_b_frequency);
    ADD_VAL(g.has_phase_c_frequency,"f_c",g.phase_c_frequency);
    ADD_VAL(g.has_grid_frequency,"f",g.grid_frequency);
    ADD_VAL(g.has_line_ab_voltage,"v_ab",g.line_ab_voltage);
    ADD_VAL(g.has_line_bc_voltage,"v_bc",g.line_bc_voltage);
    ADD_VAL(g.has_line_ca_voltage,"v_ca",g.line_ca_voltage);
    ADD_VAL(g.has_energy_total,"pv_e",g.energy_total);
    ADD_VAL(g.has_energy_today,"e_today",g.energy_today);
#undef ADD_VAL

        if (inverter_data.size() == 0U) {
            batch.remove(batch.size() - 1U);
        }
    }

    if (snap.gateway.valid) {
        JsonObject gateway = batch.add<JsonObject>();
        gateway["d"] = "gw";
        gateway["ts"] = epoch_ts;
        JsonArray gateway_data = gateway["data"].to<JsonArray>();
        DataAdder addGateway(gateway_data);
        addGateway("rssi", snap.gateway.rssi);
        addGateway("uptime", snap.gateway.uptime);
        if (snap.gateway.fw_version[0] != '\0') {
            addGateway("fw", snap.gateway.fw_version);
        }
    }

    /* A completely invalid snapshot contains nothing useful for the website.
     * Treat it as processed so one empty SD row cannot block replay forever. */
    if (batch.size() == 0U) {
        Serial.printf("[MQTT] seq=%lu has no valid values; MQTT publish skipped\r\n",
                      (unsigned long)snap.seq);
        if (s_delivered_cb) s_delivered_cb(snap.seq, true);
        return true;
    }

    // Serialize
    size_t required = measureJson(doc);
    if (required + 1U > sizeof(s_json_buffer)) {
        Serial.printf("[MQTT] Telemetry JSON needs %u bytes; buffer is %u bytes\r\n",
                      (unsigned)(required + 1U), (unsigned)sizeof(s_json_buffer));
        return false;
    }
    size_t len = serializeJson(doc, s_json_buffer, sizeof(s_json_buffer));

    if (len == 0 || len >= sizeof(s_json_buffer)) {
        Serial.println("[MQTT] Telemetry JSON serialize overflow!");
        return false;
    }

    Serial.printf("[MQTT-TX] Topic: %s (%u bytes)\r\n", s_cfg.topic_telemetry, (unsigned)len);
    // Publish telemetry contract: Retain = false, QoS = 1
    Serial.printf("[MQTT] loopTask stack high-water mark: %u bytes\r\n",
                  (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    bool pub_ok = s_mqtt.publish(s_cfg.topic_telemetry, s_json_buffer, false, 1);

    if (pub_ok) {
        Serial.printf("[MQTT] Batch telemetry successfully published (seq=%lu)!\r\n",
                      (unsigned long)snap.seq);
        if (s_delivered_cb) {
            s_delivered_cb(snap.seq, true);
        }
        return true;
    } else {
        Serial.println("[MQTT] Telemetry publish failed!");
        if (s_delivered_cb) {
            s_delivered_cb(snap.seq, false);
        }
        return false;
    }
}
