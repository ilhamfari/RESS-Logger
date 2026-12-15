#include "stm32_uart.h"
#include "inv_control.h"
#include "config.h"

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

static char s_rx_buf[512];
static size_t s_rx_len = 0;
static bool s_in_frame = false;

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

void STM32UARTBridge::init() {
    memset(&s_current_snap, 0, sizeof(s_current_snap));
    memset(&s_latest_snap, 0, sizeof(s_latest_snap));
    memset(&s_latest_relay, 0, sizeof(s_latest_relay));

    /* A snapshot is one burst of a line per point (several KB). The default
     * 256-byte buffer overflows whenever the loop is busy for a few tens of ms,
     * which loses values or the whole snapshot. Must be set before begin(). */
    Serial1.setRxBufferSize(24576);
    Serial1.begin(STM32_BAUD_RATE, SERIAL_8N1, STM32_RX_PIN, STM32_TX_PIN);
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
        /* A disabled slot needs no points on the STM32. */
        const uint8_t count = d.enabled ? d.point_count : 0;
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
    return sendConfigFrameAndWait(payload, "CFG");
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
        Serial.printf("[STM32-RX] Checksum error (calc: 0x%02X, got: 0x%02X): %s\r\n",
                      calc_sum, rx_sum, line);
        return;
    }

    /* Live-view lines repeat every few seconds: keep them off the console. */
    if (strncmp(line, "DATA,BEGIN", 10) == 0) s_in_live = false;
    if (!s_in_live && strncmp(line, "DATA,LIVE", 9) != 0 && strncmp(line, "ACK,STAT", 8) != 0 &&
        strncmp(line, "DATA,VAL", 8) != 0 && strncmp(line, "ACK,CFGPT", 9) != 0) {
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
        s_stm_status_ms = millis() | 1U;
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

void STM32UARTBridge::process() {
    while (Serial1.available()) {
        char c = (char)Serial1.read();
        if (c == '$') {
            s_in_frame = true;
            s_rx_len = 0;
        } else if (!s_in_frame || c == '\r') {
            continue;
        } else if (c == '\n') {
            s_rx_buf[s_rx_len] = '\0';
            s_in_frame = false;
            s_last_frame_ms = millis() | 1U;
            handleLine(s_rx_buf);
        } else if (s_rx_len < sizeof(s_rx_buf) - 1) {
            s_rx_buf[s_rx_len++] = c;
        } else {
            s_in_frame = false; // Overflow
        }
    }
}
