#include "stm32_uart.h"
#include "inv_control.h"
#include "config.h"
#include "backup_blob.h"
#include "eth_frames.h"

static TelemetrySnapshot s_current_snap;
static TelemetrySnapshot s_latest_snap;
static RelayState s_latest_relay;

static SnapshotCallback s_snapshot_cb = nullptr;
static RelayAckCallback s_relay_ack_cb = nullptr;
static void (*s_time_req_cb)() = nullptr;
static bool s_time_acked = false;
static uint32_t s_last_frame_ms = 0;
static uint32_t s_config_ack_counter = 0;
static bool s_config_ack_ok = false;
static char s_config_ack_name[16] = {0};
static uint32_t s_raw_id = 0;      /* request we are waiting for */
static bool s_raw_done = false;
static bool s_raw_ok = false;
static String s_raw_result;
static const IoSystemConfig *s_inputs = nullptr;
static uint8_t s_ioset_channel = 0xFF;  /* counter we are waiting for */
static bool s_ioset_done = false;
static bool s_ioset_ok = false;

static uint32_t s_stm_revision = 0;
static uint32_t s_stm_resets = 0;
static bool s_stm_waiting = false;
static uint32_t s_stm_status_ms = 0;  /* last $ACK,STAT; 0 = never */

static GenericTable s_live;
static uint32_t s_live_ms = 0;       /* when s_live was filled; 0 = never */
static uint32_t s_live_req_ms = 0;
static bool s_in_live = false;       /* between DATA,LIVE and DATA,LIVEEND */

/* Reading the UART from the STM32.
 * On the ESP32 a task of its own reads the UART (rxByte). Ethernet frames ($NETF,RX) go from there
 * straight to lwIP; every other line is queued for process(), which runs in the loop as before.
 * Reason: MQTT, DNS and the web server block the loop while they wait for an answer. When that answer
 * comes over Ethernet it arrives as a $NETF,RX line, so it must never wait for the loop.
 * On the PC (tests) there is no task: process() reads the bytes and each line is handled at once. */
static char s_rd_buf[3200];          // line being read; a whole Ethernet frame as hex text (3 KB) fits
static size_t s_rd_len = 0;
static bool s_rd_in = false;
static uint8_t s_net_in[1514];       // a decoded Ethernet frame from the STM32
static char s_rx_buf[512];           // a queued line, handled in the loop
static volatile uint32_t s_lines_lost = 0;
static void startReader();

/* Answers to the backup and read-back requests (see the end of this file). */
static uint32_t s_reply_seq = 0;      // counts every ACK/ERR/BKI/BKD, to wake a waiter
static struct { bool ok; char what[8]; uint8_t id; uint32_t arg; } s_bk;
static struct { uint8_t id; uint16_t length; uint32_t crc; uint32_t stamp; uint32_t counter; } s_bki;
static struct { uint8_t id; uint16_t offset; uint16_t size; uint8_t data[96]; uint32_t counter; } s_bkd;
static struct { uint32_t revision; uint16_t points; uint32_t counter; } s_cfg_info;
static struct {
    bool active;
    bool bad;                         // a frame did not fit: read the slot again
    ModbusSystemConfig *cfg;
    IoSystemConfig *io;
    uint8_t slot;                     // the slot being read
    uint8_t points_seen;
    uint8_t end_slot, end_count;
    uint32_t end_counter, io_end_counter;
    uint8_t io_seen;                  // bit per channel
} s_rd;
static bool s_names_ok = true;
static struct { uint32_t counter; STM32UARTBridge::EthernetStatus status; } s_eth;
static struct { uint32_t counter; bool ok; char reason[48]; } s_eth_set;
static struct { bool valid; uint8_t state; char ip[16]; } s_eth_live;   // from $ACK,STAT
static uint32_t s_names_block_until = 0;   // an STM32 without backup support: ask again later

uint8_t STM32UARTBridge::calcChecksum(const char *payload) {
    uint8_t xor_sum = 0;
    while (*payload) {
        xor_sum ^= (uint8_t)(*payload++);
    }
    return xor_sum;
}

static bool sendFrame(const char *payload, bool echo = true) {
    uint8_t chk = STM32UARTBridge::calcChecksum(payload);
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "$%s*%02X\r\n", payload, chk);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        Serial1.write((const uint8_t *)buf, n);
        if (echo) Serial.printf("[STM32-TX] %s", buf);
        return true;
    }
    return false;
}

static bool sendConfigFrameAndWait(const char *payload, const char *expectedAck) {
    /* Stop-and-wait flow control keeps an active Modbus poll from causing the
     * STM32's UART ring to overflow during a large update. */
    STM32UARTBridge::process();
    uint32_t before = s_config_ack_counter;
    /* Up to 256 point lines: printing them would slow the transfer. */
    if (!sendFrame(payload, strncmp(payload, "CMD,CFGPT", 9) != 0)) return false;
    uint32_t started = millis();
    while (millis() - started < 1500UL) {
        STM32UARTBridge::process();
        if (s_config_ack_counter != before) {
            bool matched = s_config_ack_ok && strcmp(s_config_ack_name, expectedAck) == 0;
            if (!matched) {
                Serial.printf("[CFG] Expected ACK,%s but received %s,%s\r\n", expectedAck,
                              s_config_ack_ok ? "ACK" : "ERR", s_config_ack_name);
            }
            return matched;
        }
        delay(1);
    }
    Serial.printf("[CFG] Timeout waiting for ACK,%s\r\n", expectedAck);
    return false;
}

static void hexDecode(const char *hex, char *out, size_t outSize) {
    size_t pos = 0;
    while (hex && hex[0] && hex[1] && pos + 1 < outSize) {
        char pair[3] = {hex[0], hex[1], 0};
        out[pos++] = static_cast<char>(strtoul(pair, nullptr, 16));
        hex += 2;
    }
    out[pos] = 0;
}

static int hexBytes(const char *hex, uint8_t *out, size_t capacity) {
    size_t n = 0;
    while (hex[0] != 0 && hex[1] != 0) {
        if (n >= capacity) return -1;
        const char pair[3] = {hex[0], hex[1], 0};
        char *end = nullptr;
        const unsigned long v = strtoul(pair, &end, 16);
        if (*end != 0) return -1;
        out[n++] = static_cast<uint8_t>(v);
        hex += 2;
    }
    return hex[0] == 0 ? static_cast<int>(n) : -1;      // a single digit left is an error
}

static void bytesHex(const uint8_t *data, size_t n, char *out) {
    static const char digits[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; ++i) {
        out[2 * i] = digits[data[i] >> 4];
        out[2 * i + 1] = digits[data[i] & 0x0F];
    }
    out[2 * n] = 0;
}

static float bitsToFloat(const char *hex) {
    const uint32_t u = strtoul(hex, nullptr, 16);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

void STM32UARTBridge::init() {
    memset(&s_current_snap, 0, sizeof(s_current_snap));
    memset(&s_latest_snap, 0, sizeof(s_latest_snap));
    memset(&s_latest_relay, 0, sizeof(s_latest_relay));

    /* A snapshot is one burst of a line per point (several KB). The default
     * 256-byte buffer overflows whenever the loop is busy for a few tens of ms,
     * which loses values or the whole snapshot. Must be set before begin(). */
    Serial1.setRxBufferSize(8192);   // the reader task empties it every millisecond
    Serial1.begin(STM32_BAUD_RATE, SERIAL_8N1, STM32_RX_PIN, STM32_TX_PIN);
    startReader();
    Serial.printf("[STM32] UART link initialized on RX=%d, TX=%d @ %d baud\r\n",
                  STM32_RX_PIN, STM32_TX_PIN, STM32_BAUD_RATE);
}

void STM32UARTBridge::setOnSnapshotReceived(SnapshotCallback cb) {
    s_snapshot_cb = cb;
}

void STM32UARTBridge::setOnRelayAck(RelayAckCallback cb) {
    s_relay_ack_cb = cb;
}

bool STM32UARTBridge::isTimeAcked() {
    return s_time_acked;
}

int32_t STM32UARTBridge::secondsSinceLastFrame() {
    return s_last_frame_ms == 0 ? -1 : static_cast<int32_t>((millis() - s_last_frame_ms) / 1000UL);
}

void STM32UARTBridge::setOnTimeRequest(void (*cb)()) {
    s_time_req_cb = cb;
}

const TelemetrySnapshot& STM32UARTBridge::getLatestSnapshot() {
    return s_latest_snap;
}

const RelayState& STM32UARTBridge::getLatestRelay() {
    return s_latest_relay;
}

bool STM32UARTBridge::sendAckTelemetry(uint32_t seq, bool success) {
    char payload[64];
    snprintf(payload, sizeof(payload), "ACK,TELE,%lu,%s", (unsigned long)seq,
             success ? "SUCCESS" : "FAIL");
    return sendFrame(payload);
}

bool STM32UARTBridge::sendRelayCommand(uint8_t channel, uint8_t state) {
    char payload[64];
    snprintf(payload, sizeof(payload), "CMD,RELAY,%u,%u", (unsigned)channel, (unsigned)state);
    return sendFrame(payload);
}

bool STM32UARTBridge::sendGoodWeEnable(bool enabled) {
    return sendFrame(enabled ? "CMD,GOODWE,1" : "CMD,GOODWE,0");
}

bool STM32UARTBridge::sendInverterCommand(uint8_t action) {
    char payload[24];
    snprintf(payload, sizeof(payload), "CMD,INV,%u", (unsigned)action);
    return sendFrame(payload);
}

bool STM32UARTBridge::sendModbusConfig(const ModbusSystemConfig &config) {
    char payload[240];
    snprintf(payload, sizeof(payload), "CMD,CFGBEGIN,%lu", (unsigned long)config.revision);
    if (!sendConfigFrameAndWait(payload, "CFGBEGIN")) return false;

    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) {
        const ModbusDeviceConfig &d = config.devices[slot];
        /* A disabled device keeps its points on the STM32 too: they are not read,
         * but a new ESP32 gets them back from there. */
        const uint8_t count = d.point_count;
        snprintf(payload, sizeof(payload), "CMD,CFGDEV,%lu,%u,%u,%s,%u,%lu,%u,%lu,%lu,%u,%u",
                 (unsigned long)config.revision, (unsigned)slot, d.enabled ? 1U : 0U,
                 d.device_key, (unsigned)d.slave_id, (unsigned long)d.baud_rate,
                 (unsigned)d.serial_format, (unsigned long)d.poll_interval_ms,
                 (unsigned long)d.offline_retry_ms, (unsigned)count, (unsigned)d.channel);
        if (!sendConfigFrameAndWait(payload, "CFGDEV")) return false;

        for (uint8_t i = 0; i < count; ++i) {
            const ModbusPointConfig &p = config.points[d.first_point + i];
            snprintf(payload, sizeof(payload),
                     "CMD,CFGPT,%lu,%u,%u,%u,%u,%s,%u,%u,%u,%u,%.7g,%.7g,%u,%u,%u,%d,%d,%d,%d",
                     (unsigned long)config.revision, (unsigned)slot, (unsigned)i,
                     p.enabled ? 1U : 0U, p.publish ? 1U : 0U, p.key,
                     (unsigned)p.function_code, (unsigned)p.address,
                     (unsigned)p.register_count, (unsigned)p.data_type,
                     (double)p.scale, (double)p.offset, (unsigned)p.decimals,
                     (unsigned)p.transform, (unsigned)p.auxiliary_address,
                     (int)p.transform_parameter, (int)p.source_a, (int)p.source_b,
                     (int)p.source_c);
            if (!sendConfigFrameAndWait(payload, "CFGPT")) return false;
        }
    }
    /* Only inputs in use are sent: with all of them off nothing changes, also
     * for an STM32 without input support. */
    for (uint8_t ch = 0; s_inputs != nullptr && ch < IO_COUNT; ++ch) {
        const IoChannelConfig &c = s_inputs->channel[ch];
        if (c.mode == IO_MODE_OFF) continue;
        snprintf(payload, sizeof(payload), "CMD,CFGIO,%lu,%u,%u,%u,%u,%s,%.7g,%.7g,%.7g",
                 (unsigned long)config.revision, (unsigned)ch, (unsigned)c.mode, (unsigned)c.invert,
                 (unsigned)c.decimals, c.key, (double)c.low, (double)c.high, (double)c.param);
        if (!sendConfigFrameAndWait(payload, "CFGIO")) return false;
    }
    snprintf(payload, sizeof(payload), "CMD,CFGEND,%lu", (unsigned long)config.revision);
    if (!sendConfigFrameAndWait(payload, "CFG")) return false;
    (void)STM32UARTBridge::pushNames(config);   // the setup is in; names are a copy for later
    return true;
}

void STM32UARTBridge::setInputs(const IoSystemConfig *inputs) {
    s_inputs = inputs;
}

bool STM32UARTBridge::setCounter(uint8_t channel, double total) {
    char payload[64];
    snprintf(payload, sizeof(payload), "CMD,IOSET,%u,%.3f", (unsigned)channel, total);
    s_ioset_channel = channel;
    s_ioset_done = false;
    if (!sendFrame(payload)) return false;
    const uint32_t started = millis();
    while (!s_ioset_done && millis() - started < 1500UL) {
        process();
        delay(1);
    }
    s_ioset_channel = 0xFF;
    return s_ioset_done && s_ioset_ok;
}

bool STM32UARTBridge::rawRequest(uint8_t channel, uint32_t baud, uint8_t format,
                                 const char *hex, bool &ok, String &result) {
    char payload[96];
    snprintf(payload, sizeof(payload), "CMD,RAW,%lu,%u,%lu,%u,%s", (unsigned long)++s_raw_id,
             (unsigned)channel, (unsigned long)baud, (unsigned)format, hex);
    s_raw_done = false;
    if (!sendFrame(payload)) return false;
    const uint32_t started = millis();
    while (!s_raw_done && millis() - started < 2500UL) {
        process();
        delay(1);
    }
    if (!s_raw_done) return false;
    ok = s_raw_ok;
    result = s_raw_result;
    return true;
}

bool STM32UARTBridge::sendTimeSync(uint16_t year, uint8_t month, uint8_t date,
                                   uint8_t hour, uint8_t minute, uint8_t second, uint32_t epoch) {
    char payload[96];
    snprintf(payload, sizeof(payload), "CMD,TIME,%04u,%02u,%02u,%02u,%02u,%02u,%lu",
             (unsigned)year, (unsigned)month, (unsigned)date,
             (unsigned)hour, (unsigned)minute, (unsigned)second, (unsigned long)epoch);
    return sendFrame(payload);
}

void STM32UARTBridge::parseLarkin(char *args[], size_t count) {
    // args[0]="DATA", args[1]="LARKIN", args[2]=seq
    // if offline: args[3]="NA"
    // if online: args[3..15] = Ua,Ub,Uc,Ia,Ib,Ic,Ptot,Qtot,Stot,PF,Freq,Eimp,Eexp
    if (count < 4) return;
    uint32_t seq = strtoul(args[2], nullptr, 10);
    s_current_snap.seq = seq;

    if (strcmp(args[3], "NA") == 0) {
        s_current_snap.larkin.online = false;
        return;
    }

    if (count < 16) return;
    s_current_snap.larkin.online = true;
    s_current_snap.larkin.ua = atof(args[3]);
    s_current_snap.larkin.ub = atof(args[4]);
    s_current_snap.larkin.uc = atof(args[5]);
    s_current_snap.larkin.ia = atof(args[6]);
    s_current_snap.larkin.ib = atof(args[7]);
    s_current_snap.larkin.ic = atof(args[8]);
    s_current_snap.larkin.p_total = atof(args[9]);
    s_current_snap.larkin.q_total = atof(args[10]);
    s_current_snap.larkin.s_total = atof(args[11]);
    s_current_snap.larkin.pf_avg = atof(args[12]);
    s_current_snap.larkin.freq = atof(args[13]);

    if (strcmp(args[14], "NA") != 0) {
        s_current_snap.larkin.has_e_imp = true;
        s_current_snap.larkin.e_imp = atof(args[14]);
    } else {
        s_current_snap.larkin.has_e_imp = false;
    }

    if (strcmp(args[15], "NA") != 0) {
        s_current_snap.larkin.has_e_exp = true;
        s_current_snap.larkin.e_exp = atof(args[15]);
    } else {
        s_current_snap.larkin.has_e_exp = false;
    }
}

void STM32UARTBridge::parseInverter(InverterTelemetry &inv, char *args[], size_t count) {
    // args[0]="DATA", args[1]="GOODWE"/"SUNGROW", args[2]=seq
    // if offline: args[3]="NA"
    // if online: args[3..10] = Vpv,Ipv,Ppv,Energy,Pout,Pload,Status,Temp
    if (count < 4) return;
    uint32_t seq = strtoul(args[2], nullptr, 10);
    s_current_snap.seq = seq;

    if (strcmp(args[3], "NA") == 0) {
        inv.online = false;
        return;
    }

    if (count < 11) return;
    inv.online = true;

    auto parseField = [](const char *str, bool &hasVal, float &val) {
        if (strcmp(str, "NA") != 0) {
            hasVal = true;
            val = atof(str);
        } else {
            hasVal = false;
            val = 0.0f;
        }
    };

    parseField(args[3], inv.has_vpv, inv.vpv);
    parseField(args[4], inv.has_ipv, inv.ipv);
    parseField(args[5], inv.has_ppv, inv.ppv);
    parseField(args[6], inv.has_energy, inv.energy_kwh);
    parseField(args[7], inv.has_pout, inv.pout);
    parseField(args[8], inv.has_pload, inv.pload);

    if (strcmp(args[9], "NA") != 0) {
        inv.has_status = true;
        strlcpy(inv.status, args[9], sizeof(inv.status));
    } else {
        inv.has_status = false;
        strcpy(inv.status, "unknown");
    }

    parseField(args[10], inv.has_temp, inv.temp);
}

static void parseFloat(const char *s, bool &valid, float &value) {
    valid = strcmp(s, "NA") != 0;
    value = valid ? atof(s) : 0.0f;
}

static void parseU32(const char *s, bool &valid, uint32_t &value) {
    valid = strcmp(s, "NA") != 0;
    value = valid ? strtoul(s, nullptr, 10) : 0U;
}

static void parseText(const char *s, bool &valid, char *value, size_t cap) {
    valid = strcmp(s, "NA") != 0;
    strlcpy(value, valid ? s : "", cap);
}

void STM32UARTBridge::parseGoodWeGroup(const char *group, char *a[], size_t n) {
    GoodWeTelemetry &g = s_current_snap.goodwe;
    if (n < 4) return;
    s_current_snap.seq = strtoul(a[2], nullptr, 10);
    if (strcmp(group, "GWID") == 0 && n >= 5) {
        parseText(a[3], g.has_device_serial, g.device_serial, sizeof(g.device_serial));
        parseText(a[4], g.has_device_type, g.device_type, sizeof(g.device_type));
    } else if (strcmp(group, "GWSTATUS") == 0 && n >= 8) {
        parseU32(a[3], g.has_error_code, g.error_code);
        parseU32(a[4], g.has_operating_hours, g.operating_hours_total);
        parseText(a[5], g.has_working_status, g.working_status, sizeof(g.working_status));
        parseText(a[6], g.has_grid_connection_status, g.grid_connection_status, sizeof(g.grid_connection_status));
        parseFloat(a[7], g.has_inverter_temperature, g.inverter_temperature);
    } else if (strcmp(group, "GWDC") == 0 && n >= 12) {
        parseFloat(a[3],g.has_mppt1_voltage,g.mppt1_voltage); parseFloat(a[4],g.has_mppt1_current,g.mppt1_current);
        parseFloat(a[5],g.has_mppt1_power,g.mppt1_power); parseFloat(a[6],g.has_mppt2_voltage,g.mppt2_voltage);
        parseFloat(a[7],g.has_mppt2_current,g.mppt2_current); parseFloat(a[8],g.has_mppt2_power,g.mppt2_power);
        parseFloat(a[9],g.has_pv_power_total,g.pv_power_total); parseFloat(a[10],g.has_insulation_resistance,g.insulation_resistance);
        parseFloat(a[11],g.has_leakage_current,g.leakage_current);
    } else if (strcmp(group, "GWAC1") == 0 && n >= 12) {
        parseFloat(a[3],g.has_active_power,g.active_power); parseFloat(a[4],g.has_reactive_power,g.reactive_power);
        parseFloat(a[5],g.has_power_factor,g.power_factor); parseFloat(a[6],g.has_phase_a_voltage,g.phase_a_voltage);
        parseFloat(a[7],g.has_phase_b_voltage,g.phase_b_voltage); parseFloat(a[8],g.has_phase_c_voltage,g.phase_c_voltage);
        parseFloat(a[9],g.has_phase_a_current,g.phase_a_current); parseFloat(a[10],g.has_phase_b_current,g.phase_b_current);
        parseFloat(a[11],g.has_phase_c_current,g.phase_c_current);
    } else if (strcmp(group, "GWAC2") == 0 && n >= 10) {
        parseFloat(a[3],g.has_phase_a_frequency,g.phase_a_frequency); parseFloat(a[4],g.has_phase_b_frequency,g.phase_b_frequency);
        parseFloat(a[5],g.has_phase_c_frequency,g.phase_c_frequency); parseFloat(a[6],g.has_grid_frequency,g.grid_frequency);
        parseFloat(a[7],g.has_line_ab_voltage,g.line_ab_voltage); parseFloat(a[8],g.has_line_bc_voltage,g.line_bc_voltage);
        parseFloat(a[9],g.has_line_ca_voltage,g.line_ca_voltage);
    } else if (strcmp(group, "GWENERGY") == 0 && n >= 5) {
        parseFloat(a[3],g.has_energy_total,g.energy_total); parseFloat(a[4],g.has_energy_today,g.energy_today);
    }
    g.online = g.has_device_serial || g.has_error_code || g.has_active_power;
}

void STM32UARTBridge::parseRelay(char *args[], size_t count) {
    // args[0]="DATA", args[1]="RELAY", args[2]=seq, args[3..6]=r1..r4
    if (count < 7) return;
    s_current_snap.relay.valid = true;
    s_current_snap.relay.r1 = atoi(args[3]);
    s_current_snap.relay.r2 = atoi(args[4]);
    s_current_snap.relay.r3 = atoi(args[5]);
    s_current_snap.relay.r4 = atoi(args[6]);

    s_latest_relay = s_current_snap.relay;
}

void STM32UARTBridge::handleLine(char *line) {
    char *star = strrchr(line, '*');
    if (!star || strlen(star) != 3) {
        return;
    }

    uint8_t rx_sum = (uint8_t)strtoul(star + 1, nullptr, 16);
    *star = '\0';
    uint8_t calc_sum = calcChecksum(line);

    if (rx_sum != calc_sum) {
        Serial.printf("[STM32-RX] Checksum error (calc: 0x%02X, got: 0x%02X): %.60s\r\n",
                      calc_sum, rx_sum, line);
        return;
    }

    /* Live-view lines repeat every few seconds: keep them off the console. */
    if (strncmp(line, "DATA,BEGIN", 10) == 0) s_in_live = false;
    if (!s_in_live && strncmp(line, "DATA,LIVE", 9) != 0 && strncmp(line, "ACK,STAT", 8) != 0 &&
        strncmp(line, "DATA,VAL", 8) != 0 && strncmp(line, "ACK,CFGPT", 9) != 0 &&
        strncmp(line, "BKD,", 4) != 0 && strncmp(line, "CFGR,PT", 7) != 0 &&
        strncmp(line, "ACK,BKDAT", 9) != 0) {
        Serial.printf("[STM32-RX] %s\r\n", line);
    }

    char *tokens[24];
    size_t count = 0;
    char *p = line;
    while (count < 24) {
        tokens[count++] = p;
        char *comma = strchr(p, ',');
        if (!comma) break;
        *comma = '\0';
        p = comma + 1;
    }

    if (count < 2) return;

    if (strcmp(tokens[0], "DATA") == 0) {
        if (strcmp(tokens[1], "BEGIN") == 0 && count >= 5) {
            memset(&s_current_snap, 0, sizeof(s_current_snap));
            s_current_snap.seq = strtoul(tokens[2], nullptr, 10);
            s_current_snap.epoch = strtoul(tokens[3], nullptr, 10);
            s_current_snap.replayed = atoi(tokens[4]) != 0;
            if (count >= 6) s_current_snap.config_revision = strtoul(tokens[5], nullptr, 10);
        } else if (strcmp(tokens[1], "LIVE") == 0) {
            /* The STM32 sends each block in one go, so a live block can share
             * the staging buffer with the logged snapshot. */
            memset(&s_current_snap, 0, sizeof(s_current_snap));
            s_in_live = true;
        } else if (strcmp(tokens[1], "LIVEEND") == 0) {
            if (s_in_live) {
                s_live = s_current_snap.modbus;
                s_live_ms = millis() | 1U;
                s_in_live = false;
                memset(&s_current_snap, 0, sizeof(s_current_snap));
            }
        } else if (strcmp(tokens[1], "DEV") == 0 && count >= 6) {
            uint8_t slot = static_cast<uint8_t>(atoi(tokens[3]));
            if (slot < GENERIC_SLOTS) {
                GenericDeviceTelemetry &d = s_current_snap.modbus.devices[slot];
                d.first_point = s_current_snap.modbus.point_count;
                d.point_count = 0;
                d.enabled = true;
                d.online = atoi(tokens[5]) != 0;
                strlcpy(d.device_key, tokens[4], sizeof(d.device_key));
            }
        } else if (strcmp(tokens[1], "VAL") == 0 && count >= 7) {
            uint8_t slot = static_cast<uint8_t>(atoi(tokens[3]));
            if (slot < GENERIC_SLOTS) {
                GenericTable &table = s_current_snap.modbus;
                GenericDeviceTelemetry &d = table.devices[slot];
                /* Values follow their DEV line. Without it they are dropped. */
                if (d.enabled && d.first_point + d.point_count == table.point_count &&
                    d.point_count < MODBUS_MAX_POINTS && table.point_count < MODBUS_TOTAL_POINTS + IO_COUNT) {
                    d.point_count++;
                    GenericPointTelemetry &v = table.points[table.point_count++];
                    memset(&v, 0, sizeof(v));
                    v.valid = true;
                    strlcpy(v.key, tokens[4], sizeof(v.key));
                    switch (tokens[5][0]) {
                    case 'U': v.type=GenericValueType::U32; v.value.u32=strtoul(tokens[6],nullptr,10); break;
                    case 'I': v.type=GenericValueType::I32; v.value.i32=strtol(tokens[6],nullptr,10); break;
                    case 'F': v.type=GenericValueType::FLOAT; v.value.real=atof(tokens[6]); break;
                    case 'S': v.type=GenericValueType::TEXT; hexDecode(tokens[6],v.value.text,sizeof(v.value.text)); break;
                    case 'D': v.type=GenericValueType::FIXED; v.value.number=atof(tokens[6]); break;
                    default: v.valid=false; v.type=GenericValueType::NONE; break;
                    }
                }
            }
        } else if (strcmp(tokens[1], "LARKIN") == 0) {
            parseLarkin(tokens, count);
        } else if (strncmp(tokens[1], "GW", 2) == 0 && strcmp(tokens[1], "GWHEALTH") != 0) {
            parseGoodWeGroup(tokens[1], tokens, count);
        } else if (strcmp(tokens[1], "GWHEALTH") == 0 && count >= 6) {
            s_current_snap.gateway.valid = strcmp(tokens[3], "NA") != 0;
            if (s_current_snap.gateway.valid) {
                s_current_snap.gateway.rssi = atoi(tokens[3]);
                s_current_snap.gateway.uptime = strtoul(tokens[4], nullptr, 10);
                strlcpy(s_current_snap.gateway.fw_version,
                        strcmp(tokens[5], "NA") != 0 ? tokens[5] : "",
                        sizeof(s_current_snap.gateway.fw_version));
            }
        } else if (strcmp(tokens[1], "SUNGROW") == 0) {
            parseInverter(s_current_snap.sungrow, tokens, count);
        } else if (strcmp(tokens[1], "RELAY") == 0) {
            parseRelay(tokens, count);
        } else if (strcmp(tokens[1], "END") == 0 && count >= 4 &&
                   strtoul(tokens[3], nullptr, 10) != s_current_snap.modbus.point_count) {
            /* Lines were lost on the way: ask for the record again. */
            Serial.printf("[STM32-RX] Incomplete record: %u of %s values\r\n",
                          (unsigned)s_current_snap.modbus.point_count, tokens[3]);
            STM32UARTBridge::sendAckTelemetry(strtoul(tokens[2], nullptr, 10), false);
            memset(&s_current_snap, 0, sizeof(s_current_snap));
        } else if (strcmp(tokens[1], "END") == 0) {
            s_current_snap.complete = true;
            s_current_snap.received_tick = millis();
            s_latest_snap = s_current_snap;
            if (s_snapshot_cb) {
                s_snapshot_cb(s_latest_snap);
            }
            memset(&s_current_snap, 0, sizeof(s_current_snap));
        }
    } else if (strcmp(tokens[0], "ACK") == 0 && strcmp(tokens[1], "INV") == 0 && count >= 4) {
        // ACK,INV,<action>,<work mode>
        InverterControl::onStm32Result((uint8_t)atoi(tokens[2]), true, "OK", tokens[3]);
    } else if (strcmp(tokens[0], "ERR") == 0 && strcmp(tokens[1], "INV") == 0 && count >= 5) {
        // ERR,INV,<action>,<REASON>,<detail>
        InverterControl::onStm32Result((uint8_t)atoi(tokens[2]), false, tokens[3], tokens[4]);
    } else if ((strcmp(tokens[0], "ACK") == 0 || strcmp(tokens[0], "ERR") == 0) &&
               strcmp(tokens[1], "RAW") == 0 && count >= 4) {
        // ACK,RAW,<id>,<response hex> or ERR,RAW,<id>,<reason>
        if (strtoul(tokens[2], nullptr, 10) == s_raw_id) {
            s_raw_ok = strcmp(tokens[0], "ACK") == 0;
            s_raw_result = tokens[3];
            s_raw_done = true;
        }
    } else if ((strcmp(tokens[0], "ACK") == 0 || strcmp(tokens[0], "ERR") == 0) &&
               (strcmp(tokens[1], "CFGBEGIN") == 0 ||strcmp(tokens[1], "CFGDEV") == 0 ||
                strcmp(tokens[1], "CFGPT") == 0 || strcmp(tokens[1], "CFG") == 0 ||
                strcmp(tokens[1], "CFGIO") == 0)) {
        s_config_ack_ok = strcmp(tokens[0], "ACK") == 0;
        strlcpy(s_config_ack_name, tokens[1], sizeof(s_config_ack_name));
        ++s_config_ack_counter;
    } else if ((strcmp(tokens[0], "ACK") == 0 || strcmp(tokens[0], "ERR") == 0) &&
               strcmp(tokens[1], "IOSET") == 0 && count >= 3) {
        if (static_cast<uint8_t>(atoi(tokens[2])) == s_ioset_channel) {
            s_ioset_ok = strcmp(tokens[0], "ACK") == 0;
            s_ioset_done = true;
        }
    } else if (strcmp(tokens[0], "ACK") == 0 && strcmp(tokens[1], "RELAY") == 0) {
        // ACK,RELAY,<ch>,<state>
        if (count >= 4) {
            uint8_t ch = atoi(tokens[2]);
            uint8_t state = atoi(tokens[3]);
            if (ch == 1) s_latest_relay.r1 = state;
            else if (ch == 2) s_latest_relay.r2 = state;
            else if (ch == 3) s_latest_relay.r3 = state;
            else if (ch == 4) s_latest_relay.r4 = state;
            s_latest_relay.valid = true;

            if (s_relay_ack_cb) {
                s_relay_ack_cb(ch, state);
            }
        }
    } else if (strcmp(tokens[0], "ACK") == 0 && strcmp(tokens[1], "STAT") == 0 && count >= 5) {
        // ACK,STAT,<config revision>,<records waiting>,<ESP32 resets>
        s_stm_revision = strtoul(tokens[2], nullptr, 10);
        s_stm_waiting = atoi(tokens[3]) != 0;
        s_stm_resets = strtoul(tokens[4], nullptr, 10);
        if (count >= 7) {            // an STM32 with Ethernet appends ,<state>,<ip>
            s_eth_live.valid = true;
            s_eth_live.state = static_cast<uint8_t>(atoi(tokens[5]));
            strlcpy(s_eth_live.ip, tokens[6], sizeof(s_eth_live.ip));
        }
        s_stm_status_ms = millis() | 1U;
    } else if (strcmp(tokens[0], "BKI") == 0 && count >= 5) {
        // BKI,<id>,<length>,<crc>,<stamp>   (length 0: no valid copy)
        s_bki.id = static_cast<uint8_t>(atoi(tokens[1]));
        s_bki.length = static_cast<uint16_t>(atoi(tokens[2]));
        s_bki.crc = strtoul(tokens[3], nullptr, 16);
        s_bki.stamp = strtoul(tokens[4], nullptr, 10);
        ++s_bki.counter;
        ++s_reply_seq;
    } else if (strcmp(tokens[0], "BKD") == 0 && count >= 4) {
        // BKD,<id>,<offset>,<hex>
        const int n = hexBytes(tokens[3], s_bkd.data, sizeof(s_bkd.data));
        if (n > 0) {
            s_bkd.id = static_cast<uint8_t>(atoi(tokens[1]));
            s_bkd.offset = static_cast<uint16_t>(atoi(tokens[2]));
            s_bkd.size = static_cast<uint16_t>(n);
            ++s_bkd.counter;
            ++s_reply_seq;
        }
    } else if ((strcmp(tokens[0], "ACK") == 0 || strcmp(tokens[0], "ERR") == 0) && count >= 3 &&
               (strcmp(tokens[1], "BKPUT") == 0 || strcmp(tokens[1], "BKDAT") == 0 ||
                strcmp(tokens[1], "BKEND") == 0 || strcmp(tokens[1], "BKRD") == 0)) {
        // ACK|ERR,<what>,<id>[,<offset>]
        s_bk.ok = strcmp(tokens[0], "ACK") == 0;
        strlcpy(s_bk.what, tokens[1], sizeof(s_bk.what));
        s_bk.id = static_cast<uint8_t>(atoi(tokens[2]));
        s_bk.arg = count >= 4 ? strtoul(tokens[3], nullptr, 10) : 0;
        ++s_reply_seq;
    } else if (strcmp(tokens[0], "ETH") == 0 && count >= 14) {
        // ETH,<state>,<link>,<fallback>,<mode>,<ip>,<mask>,<gw>,<dns>,<set ip>,<set mask>,<set gw>,<set dns>,<mac>
        STM32UARTBridge::EthernetStatus &e = s_eth.status;
        e.valid = true;
        e.state = static_cast<uint8_t>(atoi(tokens[1]));
        e.link = atoi(tokens[2]) != 0;
        e.fallback = atoi(tokens[3]) != 0;
        e.mode = static_cast<uint8_t>(atoi(tokens[4]));
        strlcpy(e.ip, tokens[5], sizeof(e.ip));
        strlcpy(e.mask, tokens[6], sizeof(e.mask));
        strlcpy(e.gw, tokens[7], sizeof(e.gw));
        strlcpy(e.dns, tokens[8], sizeof(e.dns));
        strlcpy(e.set_ip, tokens[9], sizeof(e.set_ip));
        strlcpy(e.set_mask, tokens[10], sizeof(e.set_mask));
        strlcpy(e.set_gw, tokens[11], sizeof(e.set_gw));
        strlcpy(e.set_dns, tokens[12], sizeof(e.set_dns));
        strlcpy(e.mac, tokens[13], sizeof(e.mac));
        ++s_eth.counter;
    } else if ((strcmp(tokens[0], "ACK") == 0 || strcmp(tokens[0], "ERR") == 0) &&
               strcmp(tokens[1], "ETHCFG") == 0) {
        s_eth_set.ok = strcmp(tokens[0], "ACK") == 0;
        strlcpy(s_eth_set.reason, count >= 3 ? tokens[2] : "", sizeof(s_eth_set.reason));
        ++s_eth_set.counter;
    } else if (strcmp(tokens[0], "CFGR") == 0) {
        handleSetupLine(tokens, count);
    } else if (strcmp(tokens[0], "ACK") == 0 && strcmp(tokens[1], "TIME") == 0) {
        s_time_acked = true;
        Serial.println("[STM32-RX] Time synchronization confirmed by STM32 ($ACK,TIME)");
    } else if (strcmp(tokens[0], "REQ") == 0 && strcmp(tokens[1], "TIME") == 0) {
        // STM32 has no valid time (boot/reset): resend it immediately
        s_time_acked = false;
        Serial.println("[STM32-RX] STM32 requests time ($REQ,TIME)");
        if (s_time_req_cb) {
            s_time_req_cb();
        }
    }
}

/* Called from the lwIP task as well as from the loop: one at a time, the buffer is shared. */
#ifdef ARDUINO_ARCH_ESP32
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
static SemaphoreHandle_t s_eth_tx_lock = nullptr;
struct EthTxLock {
    EthTxLock() {
        if (s_eth_tx_lock == nullptr) s_eth_tx_lock = xSemaphoreCreateMutex();
        xSemaphoreTake(s_eth_tx_lock, portMAX_DELAY);
    }
    ~EthTxLock() { xSemaphoreGive(s_eth_tx_lock); }
};
#else
struct EthTxLock {};
#endif

bool STM32UARTBridge::sendEthFrame(const uint8_t *frame, size_t length) {
    static char buf[2 * 1514 + 32];
    if (length < 14 || length > 1514) return false;
    EthTxLock lock;
    memcpy(buf, "$NETF,TX,", 9);
    bytesHex(frame, length, buf + 9);                  // ends with a 0
    const size_t n = 9 + 2 * length;
    const int tail = snprintf(buf + n, 8, "*%02X\r\n", calcChecksum(buf + 1));
    if (tail <= 0) return false;
    Serial1.write(reinterpret_cast<const uint8_t *>(buf), n + static_cast<size_t>(tail));
    return true;
}

void STM32UARTBridge::sendStatus(const char *payload) {
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "$%s*%02X\r\n", payload, calcChecksum(payload));
    if (n > 0 && (size_t)n < sizeof(buf)) Serial1.write((const uint8_t *)buf, n);
}

bool STM32UARTBridge::getStmStatus(uint32_t &revision, bool &waiting, uint32_t &resets) {
    if (s_stm_status_ms == 0 || millis() - s_stm_status_ms > 35000UL) return false;
    revision = s_stm_revision;
    waiting = s_stm_waiting;
    resets = s_stm_resets;
    return true;
}

void STM32UARTBridge::requestLive() {
    const uint32_t now = millis();
    if (s_live_req_ms != 0 && now - s_live_req_ms < 2500UL) return;
    s_live_req_ms = now | 1U;
    sendStatus("REQ,LIVE");  // repeats while the page is open: not logged
}

const GenericTable *STM32UARTBridge::getLiveDevices() {
    return (s_live_ms != 0 && millis() - s_live_ms < 10000UL) ? &s_live : nullptr;
}

/* An Ethernet frame from the cable ($NETF,RX,<hex>*XX without the '$'): check it and hand it to lwIP.
 * Up to 1514 bytes, many per second, never printed. Runs in the reader task. */
static void netFrameLine(char *line) {
    char *star = strrchr(line, '*');
    if (star == nullptr || strlen(star) != 3) return;
    const uint8_t rx_sum = static_cast<uint8_t>(strtoul(star + 1, nullptr, 16));
    *star = '\0';
    if (rx_sum != STM32UARTBridge::calcChecksum(line)) {
        EthFrames::onFrame(s_net_in, 0);           // counted as bad
        return;
    }
    const int n = hexBytes(line + 8, s_net_in, sizeof(s_net_in));
    EthFrames::onFrame(s_net_in, n < 0 ? 0 : static_cast<size_t>(n));
}

#ifdef ARDUINO_ARCH_ESP32
#include <freertos/ringbuf.h>
#include <freertos/task.h>
static RingbufHandle_t s_lines = nullptr;   // complete lines for the loop

static void readerTask(void *) {
    uint8_t chunk[256];
    for (;;) {
        int n = Serial1.available();
        if (n <= 0) {
            vTaskDelay(1);
            continue;
        }
        if (n > static_cast<int>(sizeof(chunk))) n = sizeof(chunk);
        const size_t got = Serial1.read(chunk, static_cast<size_t>(n));
        for (size_t i = 0; i < got; ++i) STM32UARTBridge::rxByte(static_cast<char>(chunk[i]));
    }
}

static void startReader() {
    if (s_lines != nullptr) return;
    s_lines = xRingbufferCreate(20480, RINGBUF_TYPE_NOSPLIT);
    if (s_lines == nullptr) {
        Serial.println("[STM32] no memory for the line queue");
        return;
    }
    // Above the loop (1), below lwIP (18) and Wi-Fi.
    xTaskCreatePinnedToCore(readerTask, "stm32_rx", 4096, nullptr, 5, nullptr, ARDUINO_RUNNING_CORE);
}
#else
static void startReader() {}
#endif

void STM32UARTBridge::rxByte(char c) {
    if (c == '$') {
        s_rd_in = true;
        s_rd_len = 0;
        return;
    }
    if (!s_rd_in || c == '\r') return;
    if (c != '\n') {
        if (s_rd_len < sizeof(s_rd_buf) - 1) s_rd_buf[s_rd_len++] = c;
        else s_rd_in = false;                      // too long: dropped
        return;
    }
    s_rd_buf[s_rd_len] = '\0';
    s_rd_in = false;
    s_last_frame_ms = millis() | 1U;
    if (strncmp(s_rd_buf, "NETF,RX,", 8) == 0) {
        netFrameLine(s_rd_buf);
        return;
    }
    if (s_rd_len >= sizeof(s_rx_buf)) {           // no ordinary line is this long
        ++s_lines_lost;
        return;
    }
#ifdef ARDUINO_ARCH_ESP32
    if (s_lines == nullptr || xRingbufferSend(s_lines, s_rd_buf, s_rd_len + 1, 0) != pdTRUE) ++s_lines_lost;
#else
    memcpy(s_rx_buf, s_rd_buf, s_rd_len + 1);
    handleLine(s_rx_buf);
#endif
}

void STM32UARTBridge::process() {
#ifdef ARDUINO_ARCH_ESP32
    if (s_lines == nullptr) return;
    size_t size = 0;
    void *item;
    while ((item = xRingbufferReceive(s_lines, &size, 0)) != nullptr) {
        const size_t n = size < sizeof(s_rx_buf) ? size : sizeof(s_rx_buf) - 1;
        memcpy(s_rx_buf, item, n);
        s_rx_buf[n] = '\0';
        vRingbufferReturnItem(s_lines, item);
        handleLine(s_rx_buf);
    }
#else
    while (Serial1.available()) rxByte(static_cast<char>(Serial1.read()));
#endif
}

uint32_t STM32UARTBridge::linesLost() { return s_lines_lost; }

/* ------------------------------------------------------------------------- */
/* Backup copies of the settings, and reading the setup back                  */
/*                                                                            */
/* Written for a new ESP32: the STM32 EEPROM holds the setup and a backup of  */
/* the rest. Every request waits for its answer (stop and wait), so a lost    */
/* frame costs one retry and never a half-written copy.                       */
/* ------------------------------------------------------------------------- */

static void (*s_keep_alive)() = nullptr;

void STM32UARTBridge::setKeepAlive(void (*callback)()) { s_keep_alive = callback; }

/* Waits until 'counter' differs from 'before'. False on timeout. */
static bool waitFor(const uint32_t &counter, uint32_t before, uint32_t timeout_ms) {
    const uint32_t started = millis();
    for (;;) {
        if (s_keep_alive != nullptr) s_keep_alive();
        STM32UARTBridge::process();
        if (counter != before) return true;
        if (millis() - started >= timeout_ms) return false;
        delay(1);
    }
}

/* One backup command and its ACK. Only a missing answer is tried again. */
static bool backupExchange(const char *payload, const char *what, uint8_t id, bool check_offset,
                           uint32_t offset, uint32_t timeout_ms) {
    for (uint8_t attempt = 0; attempt < 3; ++attempt) {
        STM32UARTBridge::process();
        const uint32_t before = s_reply_seq;
        if (!sendFrame(payload, false)) return false;
        if (!waitFor(s_reply_seq, before, timeout_ms)) continue;
        if (strcmp(s_bk.what, what) != 0 || s_bk.id != id) continue;       // some other answer
        if (check_offset && s_bk.arg != offset) continue;
        return s_bk.ok;
    }
    return false;
}

STM32UARTBridge::BackupInfo STM32UARTBridge::backupInfo(uint8_t id) {
    BackupInfo info = {false, false, 0, 0, 0};
    char payload[32];
    snprintf(payload, sizeof(payload), "CMD,BKINFO,%u", static_cast<unsigned>(id));
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
        process();
        const uint32_t before = s_bki.counter;
        if (!sendFrame(payload, false)) return info;
        if (waitFor(s_bki.counter, before, 1500) && s_bki.id == id) {
            info.answered = true;
            info.length = s_bki.length;
            info.present = s_bki.length > 0;
            info.crc = s_bki.crc;
            info.stamp = s_bki.stamp;
            return info;
        }
    }
    return info;
}

bool STM32UARTBridge::backupPut(uint8_t id, const uint8_t *data, uint16_t size, uint32_t stamp) {
    if (size == 0) return false;
    const uint32_t crc = BackupBlob::checksum(data, size);
    char payload[2 * 96 + 48];
    snprintf(payload, sizeof(payload), "CMD,BKPUT,%u,%u,%08lX,%lu", static_cast<unsigned>(id),
             static_cast<unsigned>(size), static_cast<unsigned long>(crc), static_cast<unsigned long>(stamp));
    if (!backupExchange(payload, "BKPUT", id, false, 0, 1500)) return false;

    for (uint16_t offset = 0; offset < size;) {
        const uint16_t n = static_cast<uint16_t>(size - offset < sizeof(s_bkd.data) ? size - offset : sizeof(s_bkd.data));
        int pos = snprintf(payload, sizeof(payload), "CMD,BKDAT,%u,%u,", static_cast<unsigned>(id),
                           static_cast<unsigned>(offset));
        bytesHex(data + offset, n, payload + pos);
        if (!backupExchange(payload, "BKDAT", id, true, offset, 1500)) return false;
        offset = static_cast<uint16_t>(offset + n);
        feedLoopWDT();
    }
    snprintf(payload, sizeof(payload), "CMD,BKEND,%u", static_cast<unsigned>(id));
    if (backupExchange(payload, "BKEND", id, false, 0, 4000)) return true;
    /* The answer may have been lost, with the copy complete: look. */
    const BackupInfo info = backupInfo(id);
    return info.present && info.crc == crc && info.stamp == stamp && info.length == size;
}

STM32UARTBridge::BackupResult STM32UARTBridge::backupGet(uint8_t id, uint8_t *buffer, uint16_t capacity,
                                                         uint16_t &size, uint32_t &stamp) {
    const BackupInfo info = backupInfo(id);
    if (!info.answered) return BackupResult::NO_ANSWER;
    if (!info.present) return BackupResult::EMPTY;
    if (info.length > capacity) return BackupResult::DAMAGED;

    char payload[48];
    for (uint16_t offset = 0; offset < info.length;) {
        bool got = false;
        for (uint8_t attempt = 0; attempt < 3 && !got; ++attempt) {
            snprintf(payload, sizeof(payload), "CMD,BKRD,%u,%u", static_cast<unsigned>(id),
                     static_cast<unsigned>(offset));
            process();
            const uint32_t before = s_reply_seq, before_data = s_bkd.counter;
            if (!sendFrame(payload, false)) return BackupResult::NO_ANSWER;
            if (!waitFor(s_reply_seq, before, 1500)) continue;
            if (s_bkd.counter != before_data && s_bkd.id == id && s_bkd.offset == offset) {
                if (offset + s_bkd.size > info.length) return BackupResult::DAMAGED;
                memcpy(buffer + offset, s_bkd.data, s_bkd.size);
                offset = static_cast<uint16_t>(offset + s_bkd.size);
                got = true;
            } else if (strcmp(s_bk.what, "BKRD") == 0 && !s_bk.ok) {
                return BackupResult::DAMAGED;      // the STM32 refused: the copy is gone
            }
        }
        if (!got) return BackupResult::NO_ANSWER;
    }
    if (BackupBlob::checksum(buffer, info.length) != info.crc) return BackupResult::DAMAGED;
    size = info.length;
    stamp = info.stamp;
    return BackupResult::OK;
}

bool STM32UARTBridge::pushNames(const ModbusSystemConfig &config) {
    if (s_names_block_until != 0 && static_cast<int32_t>(millis() - s_names_block_until) < 0) return false;
    static uint8_t *s_names_buffer = nullptr;      // 10 KB, taken once, from PSRAM if there is any
    if (s_names_buffer == nullptr) {
#ifdef ARDUINO_ARCH_ESP32
        s_names_buffer = static_cast<uint8_t *>(ps_malloc(BackupBlob::NAMES_MAX));
#endif
        if (s_names_buffer == nullptr) s_names_buffer = static_cast<uint8_t *>(malloc(BackupBlob::NAMES_MAX));
        if (s_names_buffer == nullptr) { s_names_ok = false; return false; }
    }
    static IoSystemConfig defaults;
    const IoSystemConfig *io = s_inputs;
    if (io == nullptr) {
        IoConfigManager::resetDefaults(defaults);
        io = &defaults;
    }
    const size_t n = BackupBlob::buildNames(config, *io, s_names_buffer, BackupBlob::NAMES_MAX);
    if (n == 0) {
        Serial.println("[BACKUP] The names do not fit in the STM32 backup");
        s_names_ok = false;
        return false;
    }
    const BackupInfo info = backupInfo(BACKUP_NAMES);
    if (!info.answered) {                      // an STM32 without backup support, or busy
        s_names_block_until = (millis() + 60000UL) | 1U;
        s_names_ok = false;
        return false;
    }
    s_names_block_until = 0;
    if (info.present && info.length == n && info.crc == BackupBlob::checksum(s_names_buffer, n) &&
        info.stamp == config.revision) {
        s_names_ok = true;
        return true;
    }
    s_names_ok = backupPut(BACKUP_NAMES, s_names_buffer, static_cast<uint16_t>(n), config.revision);
    Serial.printf("[BACKUP] Names (%u bytes) %s\r\n", static_cast<unsigned>(n),
                  s_names_ok ? "stored in the STM32" : "NOT stored in the STM32");
    return s_names_ok;
}

bool STM32UARTBridge::namesStored() { return s_names_ok; }

bool STM32UARTBridge::setupRevision(uint32_t &revision) {
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
        process();
        const uint32_t before = s_cfg_info.counter;
        if (!sendFrame("CMD,CFGINFO", false)) return false;
        if (waitFor(s_cfg_info.counter, before, 1500)) {
            revision = s_cfg_info.revision;
            return true;
        }
    }
    return false;
}

bool STM32UARTBridge::readSetup(ModbusSystemConfig &cfg, IoSystemConfig &io, uint32_t &revision) {
    uint32_t stm_revision = 0;
    if (!setupRevision(stm_revision) || stm_revision == 0) return false;

    memset(&cfg, 0, sizeof(cfg));
    IoConfigManager::resetDefaults(io);          // keeps default labels for inputs that are off
    cfg.revision = stm_revision;
    memset(&s_rd, 0, sizeof(s_rd));
    s_rd.cfg = &cfg;
    s_rd.io = &io;
    s_rd.active = true;

    char payload[32];
    bool ok = true;
    for (uint8_t slot = 0; ok && slot < MODBUS_DEVICE_SLOTS; ++slot) {
        ok = false;
        for (uint8_t attempt = 0; attempt < 3 && !ok; ++attempt) {
            s_rd.bad = false;
            s_rd.points_seen = 0;
            s_rd.slot = 0xFF;
            process();
            const uint32_t before = s_rd.end_counter;
            snprintf(payload, sizeof(payload), "CMD,CFGGET,%u", static_cast<unsigned>(slot));
            if (!sendFrame(payload, false) || !waitFor(s_rd.end_counter, before, 2500)) continue;
            ok = !s_rd.bad && s_rd.end_slot == slot && s_rd.end_count == cfg.devices[slot].point_count &&
                 s_rd.points_seen == s_rd.end_count;
        }
        feedLoopWDT();
    }
    bool io_ok = false;
    for (uint8_t attempt = 0; ok && !io_ok && attempt < 3; ++attempt) {
        s_rd.bad = false;
        s_rd.io_seen = 0;
        process();
        const uint32_t before = s_rd.io_end_counter;
        if (!sendFrame("CMD,IOGET", false) || !waitFor(s_rd.io_end_counter, before, 2500)) continue;
        io_ok = !s_rd.bad && s_rd.io_seen == (1U << IO_COUNT) - 1U;
    }
    ok = ok && io_ok;
    s_rd.active = false;
    if (!ok) return false;
    revision = stm_revision;
    return true;
}

/* CFGR,INFO,<rev>,<points> | DEV | PT | END | IO | IOEND, as the STM32 sends them. */
void STM32UARTBridge::handleSetupLine(char *a[], size_t n) {
    if (strcmp(a[1], "INFO") == 0 && n >= 4) {
        s_cfg_info.revision = strtoul(a[2], nullptr, 10);
        s_cfg_info.points = static_cast<uint16_t>(atoi(a[3]));
        ++s_cfg_info.counter;
        return;
    }
    if (!s_rd.active || n < 3 || strtoul(a[2], nullptr, 10) != s_rd.cfg->revision) {
        if (s_rd.active) s_rd.bad = true;         // the setup changed while we read it
        return;
    }
    ModbusSystemConfig &cfg = *s_rd.cfg;
    if (strcmp(a[1], "DEV") == 0 && n >= 13) {
        const unsigned slot = strtoul(a[3], nullptr, 10);
        const unsigned count = strtoul(a[11], nullptr, 10);
        unsigned first = 0;
        for (unsigned i = 0; slot < MODBUS_DEVICE_SLOTS && i < slot; ++i) first += cfg.devices[i].point_count;
        if (slot >= MODBUS_DEVICE_SLOTS || count > MODBUS_MAX_POINTS || first + count > MODBUS_TOTAL_POINTS) {
            s_rd.bad = true;
            return;
        }
        ModbusDeviceConfig &d = cfg.devices[slot];
        memset(&d, 0, sizeof(d));
        d.enabled = atoi(a[4]) != 0;
        strlcpy(d.device_key, a[5], sizeof(d.device_key));
        d.slave_id = static_cast<uint8_t>(atoi(a[6]));
        d.baud_rate = strtoul(a[7], nullptr, 10);
        d.serial_format = static_cast<uint8_t>(atoi(a[8]));
        d.poll_interval_ms = strtoul(a[9], nullptr, 10);
        d.offline_retry_ms = strtoul(a[10], nullptr, 10);
        d.point_count = static_cast<uint8_t>(count);
        d.channel = static_cast<uint8_t>(atoi(a[12]));
        d.first_point = static_cast<uint16_t>(first);
        s_rd.slot = static_cast<uint8_t>(slot);
        s_rd.points_seen = 0;
    } else if (strcmp(a[1], "PT") == 0 && n >= 21) {
        const unsigned slot = strtoul(a[3], nullptr, 10);
        const unsigned index = strtoul(a[4], nullptr, 10);
        if (slot != s_rd.slot || slot >= MODBUS_DEVICE_SLOTS || index >= cfg.devices[slot].point_count) {
            s_rd.bad = true;
            return;
        }
        ModbusPointConfig &p = cfg.points[cfg.devices[slot].first_point + index];
        memset(&p, 0, sizeof(p));
        p.enabled = atoi(a[5]) != 0;
        p.publish = atoi(a[6]) != 0;
        strlcpy(p.key, a[7], sizeof(p.key));
        p.function_code = static_cast<uint8_t>(atoi(a[8]));
        p.address = static_cast<uint16_t>(atoi(a[9]));
        p.register_count = static_cast<uint8_t>(atoi(a[10]));
        p.data_type = static_cast<ModbusDataType>(atoi(a[11]));
        p.scale = bitsToFloat(a[12]);
        p.offset = bitsToFloat(a[13]);
        p.decimals = static_cast<uint8_t>(atoi(a[14]));
        p.transform = static_cast<ModbusTransform>(atoi(a[15]));
        p.auxiliary_address = static_cast<uint16_t>(atoi(a[16]));
        p.transform_parameter = static_cast<int8_t>(atoi(a[17]));
        p.source_a = static_cast<int8_t>(atoi(a[18]));
        p.source_b = static_cast<int8_t>(atoi(a[19]));
        p.source_c = static_cast<int8_t>(atoi(a[20]));
        ++s_rd.points_seen;
    } else if (strcmp(a[1], "END") == 0 && n >= 5) {
        s_rd.end_slot = static_cast<uint8_t>(atoi(a[3]));
        s_rd.end_count = static_cast<uint8_t>(atoi(a[4]));
        ++s_rd.end_counter;
    } else if (strcmp(a[1], "IO") == 0 && n >= 11) {
        const unsigned ch = strtoul(a[3], nullptr, 10);
        if (ch >= IO_COUNT) {
            s_rd.bad = true;
            return;
        }
        IoChannelConfig &c = s_rd.io->channel[ch];
        c.mode = static_cast<uint8_t>(atoi(a[4]));
        if (c.mode == IO_MODE_OFF) {              // the ESP32 never sent it: keep the factory values
            s_rd.io_seen |= static_cast<uint8_t>(1U << ch);
            return;
        }
        c.invert = static_cast<uint8_t>(atoi(a[5]));
        c.decimals = static_cast<uint8_t>(atoi(a[6]));
        if (a[7][0] != 0) strlcpy(c.key, a[7], sizeof(c.key));    // an input that is off has no key
        c.low = bitsToFloat(a[8]);
        c.high = bitsToFloat(a[9]);
        c.param = bitsToFloat(a[10]);
        s_rd.io_seen |= static_cast<uint8_t>(1U << ch);
    } else if (strcmp(a[1], "IOEND") == 0) {
        ++s_rd.io_end_counter;
    }
}

/* ------------------------------------------------------------------------- */
/* Ethernet                                                                   */
/* ------------------------------------------------------------------------- */

bool STM32UARTBridge::ethernetLive(uint8_t &state, char *ip) {
    if (!s_eth_live.valid || s_stm_status_ms == 0 || millis() - s_stm_status_ms > 35000UL) return false;
    state = s_eth_live.state;
    strlcpy(ip, s_eth_live.ip, 16);
    return true;
}

bool STM32UARTBridge::ethernetGet(EthernetStatus &out) {
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
        process();
        const uint32_t before = s_eth.counter;
        if (!sendFrame("CMD,ETHGET", false)) return false;
        if (waitFor(s_eth.counter, before, 1500)) {
            out = s_eth.status;
            return true;
        }
    }
    return false;
}

bool STM32UARTBridge::ethernetSet(uint8_t mode, const char *ip, const char *mask, const char *gw,
                                  const char *dns, String &reason) {
    char payload[120];
    snprintf(payload, sizeof(payload), "CMD,ETHCFG,%u,%s,%s,%s,%s", static_cast<unsigned>(mode),
             ip[0] ? ip : "0.0.0.0", mask[0] ? mask : "0.0.0.0", gw[0] ? gw : "0.0.0.0",
             dns[0] ? dns : "0.0.0.0");
    process();
    const uint32_t before = s_eth_set.counter;
    if (!sendFrame(payload, false)) { reason = "link to the logger is busy"; return false; }
    if (!waitFor(s_eth_set.counter, before, 2500)) { reason = "the logger did not answer (is its firmware up to date?)"; return false; }
    if (!s_eth_set.ok) reason = s_eth_set.reason[0] ? s_eth_set.reason : "refused";
    return s_eth_set.ok;
}
