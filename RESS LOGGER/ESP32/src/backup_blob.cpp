#include "backup_blob.h"

namespace {

constexpr uint8_t MAGIC_NET[4] = {'N', 'E', 'T', '1'};
constexpr uint8_t MAGIC_NAMES[4] = {'N', 'M', 'S', '1'};

/* Tags are stored: never renumber, add new ones at the end. */
enum Tag : uint8_t {
    T_WIFI_SSID = 1, T_WIFI_PASS, T_MQTT_SERVER, T_MQTT_PORT, T_BOARD_ID, T_MQTT_USER, T_MQTT_PASS,
    T_INTERVAL, T_TZ, T_TOPIC_TELEMETRY, T_TOPIC_STATUS, T_TOPIC_CMD, T_OTA_URL, T_LINK_MODE,
    T_APN_AUTO, T_APN_AUTH, T_APN, T_APN_USER, T_APN_PASS,
    T_WIFI_ENABLED,         // added 18 Dec 2026
    T_ETH_MODE, T_ETH_IP, T_ETH_MASK, T_ETH_GW, T_ETH_DNS      // gateway Ethernet address, added 18 Dec 2026
};

struct Writer {
    uint8_t *out;
    size_t cap;
    size_t pos;
    bool ok;
    Writer(uint8_t *buffer, size_t size) : out(buffer), cap(size), pos(0), ok(true) {}
    void bytes(const void *src, size_t n) {
        if (!ok || pos + n > cap) { ok = false; return; }
        memcpy(out + pos, src, n);
        pos += n;
    }
    void u8(uint8_t v) { bytes(&v, 1); }
    void u32(uint32_t v) { uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}; bytes(b, 4); }
    void text(const char *s, size_t field) { bytes(s, strnlen(s, field - 1)); u8(0); }   // with the NUL
    void tlv(uint8_t tag, const void *data, size_t n) {
        u8(tag); u8(uint8_t(n)); u8(uint8_t(n >> 8));
        bytes(data, n);
    }
    void tlvText(uint8_t tag, const char *s, size_t field) { tlv(tag, s, strnlen(s, field - 1)); }
};

uint32_t readU32(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

/* A NUL-terminated string inside [p, end) that fits 'field' bytes. */
bool readText(const uint8_t *&p, const uint8_t *end, char *dst, size_t field, bool apply) {
    const uint8_t *nul = static_cast<const uint8_t *>(memchr(p, 0, size_t(end - p)));
    if (nul == nullptr || size_t(nul - p) >= field) return false;
    if (apply) { memcpy(dst, p, size_t(nul - p)); dst[nul - p] = 0; }
    p = nul + 1;
    return true;
}

/* Reads (apply = false: only checks) the whole names blob. */
bool walkNames(const uint8_t *data, size_t size, ModbusSystemConfig &m, IoSystemConfig &io, bool apply) {
    if (size < 12 || memcmp(data, MAGIC_NAMES, 4) != 0 || readU32(data + 4) != m.revision ||
        data[8] != MODBUS_DEVICE_SLOTS || data[9] != IO_COUNT) {
        return false;
    }
    const uint8_t *p = data + 12, *end = data + size;
    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) {
        ModbusDeviceConfig &d = m.devices[slot];
        if (p >= end || *p++ != d.point_count) return false;      // not the table this was written for
        if (!readText(p, end, d.template_name, sizeof(d.template_name), apply) ||
            !readText(p, end, d.display_name, sizeof(d.display_name), apply)) {
            return false;
        }
        for (uint8_t i = 0; i < d.point_count; ++i) {
            ModbusPointConfig &pt = m.points[d.first_point + i];
            if (!readText(p, end, pt.label, sizeof(pt.label), apply) ||
                !readText(p, end, pt.unit, sizeof(pt.unit), apply)) {
                return false;
            }
        }
    }
    for (uint8_t ch = 0; ch < IO_COUNT; ++ch) {
        if (!readText(p, end, io.channel[ch].label, sizeof(io.channel[ch].label), apply) ||
            !readText(p, end, io.channel[ch].unit, sizeof(io.channel[ch].unit), apply)) {
            return false;
        }
    }
    return p == end;
}

bool copyText(char *dst, size_t field, const uint8_t *src, size_t n) {
    if (n >= field) return false;
    memcpy(dst, src, n);
    dst[n] = 0;
    return true;
}

}  // namespace

uint32_t BackupBlob::checksum(const uint8_t *data, size_t size) {
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 16777619UL;
    return h;
}

size_t BackupBlob::buildNet(const SystemConfig &c, uint8_t *out, size_t cap) {
    Writer w(out, cap);
    w.bytes(MAGIC_NET, 4);
    w.tlvText(T_WIFI_SSID, c.wifi_ssid, sizeof(c.wifi_ssid));
    w.tlvText(T_WIFI_PASS, c.wifi_pass, sizeof(c.wifi_pass));
    w.tlvText(T_MQTT_SERVER, c.mqtt_server, sizeof(c.mqtt_server));
    const uint8_t port[2] = {uint8_t(c.mqtt_port), uint8_t(c.mqtt_port >> 8)};
    w.tlv(T_MQTT_PORT, port, 2);
    w.tlvText(T_BOARD_ID, c.board_id, sizeof(c.board_id));
    w.tlvText(T_MQTT_USER, c.mqtt_user, sizeof(c.mqtt_user));
    w.tlvText(T_MQTT_PASS, c.mqtt_pass, sizeof(c.mqtt_pass));
    const uint8_t interval[2] = {uint8_t(c.send_interval_min), uint8_t(c.send_interval_min >> 8)};
    w.tlv(T_INTERVAL, interval, 2);
    const uint16_t tz = static_cast<uint16_t>(c.tz_minutes);
    const uint8_t tzb[2] = {uint8_t(tz), uint8_t(tz >> 8)};
    w.tlv(T_TZ, tzb, 2);
    w.tlvText(T_TOPIC_TELEMETRY, c.topic_telemetry, sizeof(c.topic_telemetry));
    w.tlvText(T_TOPIC_STATUS, c.topic_status, sizeof(c.topic_status));
    w.tlvText(T_TOPIC_CMD, c.topic_cmd, sizeof(c.topic_cmd));
    w.tlvText(T_OTA_URL, c.ota_manifest_url, sizeof(c.ota_manifest_url));
    w.tlv(T_LINK_MODE, &c.link_mode, 1);
    const uint8_t apn_auto = c.apn_auto ? 1 : 0;
    w.tlv(T_APN_AUTO, &apn_auto, 1);
    w.tlv(T_APN_AUTH, &c.apn_auth, 1);
    w.tlvText(T_APN, c.apn, sizeof(c.apn));
    w.tlvText(T_APN_USER, c.apn_user, sizeof(c.apn_user));
    w.tlvText(T_APN_PASS, c.apn_pass, sizeof(c.apn_pass));
    const uint8_t wifi_on = c.wifi_enabled ? 1 : 0;
    w.tlv(T_WIFI_ENABLED, &wifi_on, 1);
    w.tlv(T_ETH_MODE, &c.eth_mode, 1);
    w.tlvText(T_ETH_IP, c.eth_ip, sizeof(c.eth_ip));
    w.tlvText(T_ETH_MASK, c.eth_mask, sizeof(c.eth_mask));
    w.tlvText(T_ETH_GW, c.eth_gw, sizeof(c.eth_gw));
    w.tlvText(T_ETH_DNS, c.eth_dns, sizeof(c.eth_dns));
    return w.ok ? w.pos : 0;
}

bool BackupBlob::parseNet(const uint8_t *data, size_t size, SystemConfig &c) {
    if (size < 4 || memcmp(data, MAGIC_NET, 4) != 0) return false;
    SystemConfig t = c;              // a damaged blob changes nothing
    size_t pos = 4;
    while (pos < size) {
        if (pos + 3 > size) return false;
        const uint8_t tag = data[pos];
        const size_t n = size_t(data[pos + 1]) | size_t(data[pos + 2]) << 8;
        pos += 3;
        if (pos + n > size) return false;
        const uint8_t *v = data + pos;
        pos += n;
        bool ok = true;
        switch (tag) {
        case T_WIFI_SSID: ok = copyText(t.wifi_ssid, sizeof(t.wifi_ssid), v, n); break;
        case T_WIFI_PASS: ok = copyText(t.wifi_pass, sizeof(t.wifi_pass), v, n); break;
        case T_MQTT_SERVER: ok = copyText(t.mqtt_server, sizeof(t.mqtt_server), v, n); break;
        case T_MQTT_PORT: ok = n == 2; if (ok) t.mqtt_port = uint16_t(v[0] | v[1] << 8); break;
        case T_BOARD_ID: ok = copyText(t.board_id, sizeof(t.board_id), v, n); break;
        case T_MQTT_USER: ok = copyText(t.mqtt_user, sizeof(t.mqtt_user), v, n); break;
        case T_MQTT_PASS: ok = copyText(t.mqtt_pass, sizeof(t.mqtt_pass), v, n); break;
        case T_INTERVAL: ok = n == 2; if (ok) t.send_interval_min = uint16_t(v[0] | v[1] << 8); break;
        case T_TZ: ok = n == 2; if (ok) t.tz_minutes = int16_t(uint16_t(v[0] | v[1] << 8)); break;
        case T_TOPIC_TELEMETRY: ok = copyText(t.topic_telemetry, sizeof(t.topic_telemetry), v, n); break;
        case T_TOPIC_STATUS: ok = copyText(t.topic_status, sizeof(t.topic_status), v, n); break;
        case T_TOPIC_CMD: ok = copyText(t.topic_cmd, sizeof(t.topic_cmd), v, n); break;
        case T_OTA_URL: ok = copyText(t.ota_manifest_url, sizeof(t.ota_manifest_url), v, n); break;
        case T_LINK_MODE: ok = n == 1; if (ok) t.link_mode = v[0]; break;
        case T_APN_AUTO: ok = n == 1; if (ok) t.apn_auto = v[0] != 0; break;
        case T_APN_AUTH: ok = n == 1; if (ok) t.apn_auth = v[0]; break;
        case T_APN: ok = copyText(t.apn, sizeof(t.apn), v, n); break;
        case T_APN_USER: ok = copyText(t.apn_user, sizeof(t.apn_user), v, n); break;
        case T_APN_PASS: ok = copyText(t.apn_pass, sizeof(t.apn_pass), v, n); break;
        case T_WIFI_ENABLED: ok = n == 1; if (ok) t.wifi_enabled = v[0] != 0; break;
        case T_ETH_MODE: ok = n == 1 && v[0] <= 1; if (ok) t.eth_mode = v[0]; break;
        case T_ETH_IP: ok = copyText(t.eth_ip, sizeof(t.eth_ip), v, n); break;
        case T_ETH_MASK: ok = copyText(t.eth_mask, sizeof(t.eth_mask), v, n); break;
        case T_ETH_GW: ok = copyText(t.eth_gw, sizeof(t.eth_gw), v, n); break;
        case T_ETH_DNS: ok = copyText(t.eth_dns, sizeof(t.eth_dns), v, n); break;
        default: break;              // a tag from a newer firmware: skipped
        }
        if (!ok) return false;
    }
    if (t.send_interval_min == 0) t.send_interval_min = 1;
    if (t.mqtt_port == 0 || t.mqtt_server[0] == '\0' || t.board_id[0] == '\0') return false;
    if (t.tz_minutes < -720 || t.tz_minutes > 840) return false;
    c = t;
    return true;
}

size_t BackupBlob::buildNames(const ModbusSystemConfig &m, const IoSystemConfig &io, uint8_t *out, size_t cap) {
    Writer w(out, cap);
    w.bytes(MAGIC_NAMES, 4);
    w.u32(m.revision);
    w.u8(MODBUS_DEVICE_SLOTS);
    w.u8(IO_COUNT);
    w.u8(0);
    w.u8(0);
    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) {
        const ModbusDeviceConfig &d = m.devices[slot];
        w.u8(d.point_count);
        w.text(d.template_name, sizeof(d.template_name));
        w.text(d.display_name, sizeof(d.display_name));
        for (uint8_t i = 0; i < d.point_count; ++i) {
            const ModbusPointConfig &p = m.points[d.first_point + i];
            w.text(p.label, sizeof(p.label));
            w.text(p.unit, sizeof(p.unit));
        }
    }
    for (const IoChannelConfig &c : io.channel) {
        w.text(c.label, sizeof(c.label));
        w.text(c.unit, sizeof(c.unit));
    }
    return w.ok ? w.pos : 0;
}

bool BackupBlob::applyNames(const uint8_t *data, size_t size, ModbusSystemConfig &m, IoSystemConfig &io) {
    return walkNames(data, size, m, io, false) && walkNames(data, size, m, io, true);
}

void BackupBlob::fillMissingNames(ModbusSystemConfig &m, IoSystemConfig &io) {
    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) {
        ModbusDeviceConfig &d = m.devices[slot];
        if (d.template_name[0] == '\0') strlcpy(d.template_name, "custom", sizeof(d.template_name));
        if (d.display_name[0] == '\0') {
            if (d.device_key[0] != '\0') strlcpy(d.display_name, d.device_key, sizeof(d.display_name));
            else snprintf(d.display_name, sizeof(d.display_name), "Device %u", unsigned(slot + 1));
        }
        for (uint8_t i = 0; i < d.point_count; ++i) {
            ModbusPointConfig &p = m.points[d.first_point + i];
            if (p.label[0] == '\0') strlcpy(p.label, p.key, sizeof(p.label));
        }
    }
    for (uint8_t ch = 0; ch < IO_COUNT; ++ch) {
        IoChannelConfig &c = io.channel[ch];
        if (c.label[0] == '\0') {
            if (c.key[0] != '\0') strlcpy(c.label, c.key, sizeof(c.label));
            else snprintf(c.label, sizeof(c.label), "%s input %u", ch < IO_AI_COUNT ? "Analog" : "Digital",
                          unsigned(ch < IO_AI_COUNT ? ch + 1 : ch - IO_AI_COUNT + 1));
        }
    }
}
