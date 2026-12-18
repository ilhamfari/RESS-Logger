/* The ESP32 side plus the checks. Both chips are joined byte for byte. */
#include <deque>
#include <vector>
#include <Arduino.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include "config.h"
#include "modbus_config.h"
#include "stm32_uart.h"
#include "nvs_config.h"
#include "backup_blob.h"
#include "restore.h"
#include "restore_logic.h"
#include "eth_frames.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL esp line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

extern "C" {
void stm_boot(void);
void stm_feed(uint8_t byte);
int stm_applied(void);
int stm_acked(uint32_t *seq);
unsigned stm_devices(void);
unsigned stm_points(void);
uint32_t stm_revision(void);
void stm_eeprom_roundtrip(void);
unsigned stm_record(uint32_t seq);
void stm_run(void);
unsigned stm_inputs(void);
void stm_inputs_roundtrip(void);
void stm_power_cycle(void);
int stm_corrupt_backup(unsigned id);
void stm_erase_eeprom(void);
uint32_t stm_setup_hash(void);
void stm_store(void);
void stm_erase_backups(void);
void stm_eth_hooks(int on);
void stm_send_stat(void);
int stm_net_wifi_on(char *ap_ip);
void stm_eth_last(unsigned *mode, unsigned char *ip, unsigned char *gw, unsigned char *dns);
unsigned stm_wire_count(void);
unsigned stm_wire_last(uint8_t *out);
void stm_wire_ok(int ok);
int stm_send_eth_frame(const uint8_t *f, uint16_t n);
int stm_bridge_active(void);
void stm_bridge_time(uint32_t ms);
int stm_bridge_mac(uint8_t *mac);
void stm_bridge_stats(unsigned *from_esp, unsigned *to_wire, unsigned *wire_fail, unsigned *bad);
}

FakeConsole Serial;
FakeLink Serial1;
FakeFS LittleFS;
FakeNvs g_nvs;

static std::deque<uint8_t> to_esp, to_stm;
static uint32_t s_ms = 1000;
static unsigned long bytes_to_esp;
static int drop_line = -1;                 /* lose the n-th line from the STM32 */
static std::string s_line;
static int s_lines;
static bool s_mute;                        /* the STM32 neither hears nor answers */
static int s_frames_to_stm;                /* frames the ESP32 wrote */
static int s_cut_after = -1;               /* mute after this many frames: a power cut */

extern "C" void link_to_esp(const uint8_t *d, size_t n)
{
    bytes_to_esp += n;
    for (size_t i = 0; i < n; i++)
    {
        s_line += (char)d[i];
        if (d[i] != '\n') continue;
        if (s_lines++ != drop_line && !s_mute) for (char c : s_line) to_esp.push_back((uint8_t)c);
        s_line.clear();
    }
}
static void pump()
{
    while (!to_stm.empty())
    {
        uint8_t b = to_stm.front();
        to_stm.pop_front();
        if (!s_mute) stm_feed(b);
    }
}
uint32_t millis() { return s_ms; }
void delay(uint32_t ms) { s_ms += ms; pump(); }
int FakeLink::available() { return (int)to_esp.size(); }
int FakeLink::read() { uint8_t b = to_esp.front(); to_esp.pop_front(); return b; }
size_t FakeLink::write(const uint8_t *d, size_t n)
{
    if (s_cut_after >= 0 && s_frames_to_stm++ >= s_cut_after) { s_mute = true; s_cut_after = -1; }
    for (size_t i = 0; i < n; i++) to_stm.push_back(d[i]);
    return n;
}

static TelemetrySnapshot s_got;
static int s_got_count;
static void onSnapshot(const TelemetrySnapshot &s) { s_got = s; s_got_count++; }

/* ---- the version 3 file of the previous firmware ---- */
struct OldDevice { bool enabled; char template_name[20]; char display_name[25]; char device_key[13];
    uint8_t slave_id; uint8_t channel; uint32_t baud_rate; uint8_t serial_format; uint32_t poll_interval_ms;
    uint32_t offline_retry_ms; uint8_t point_count; ModbusPointConfig points[48]; };
struct OldStored { uint32_t magic; uint16_t version; uint16_t size;
    struct { uint32_t revision; OldDevice devices[3]; } config; uint32_t checksum; };

static uint32_t fnv(const uint8_t *p, size_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ *p++) * 16777619u; return h; }

static void Migration(void)
{
    static OldStored old;
    memset(&old, 0, sizeof(old));
    old.magic = 0x4D424332u; old.version = 3; old.size = sizeof(old);
    old.config.revision = 7;
    const char *names[3] = { "goodwe", "larkin", "custom" };
    static ModbusDeviceDraft draft;
    for (int i = 0; i < 3; i++)
    {
        CHECK(ModbusConfigManager::applyTemplate(draft, names[i]));
        OldDevice &d = old.config.devices[i];
        d.enabled = i < 2;
        strlcpy(d.template_name, names[i], sizeof(d.template_name));
        snprintf(d.display_name, sizeof(d.display_name), "My device %d", i);
        snprintf(d.device_key, sizeof(d.device_key), "mine_%d", i);
        d.slave_id = 11 + i; d.channel = i; d.baud_rate = 19200; d.serial_format = 2;
        d.poll_interval_ms = 2000 + i; d.offline_retry_ms = 9000;
        d.point_count = draft.device.point_count;
        memcpy(d.points, draft.points, d.point_count * sizeof(ModbusPointConfig));
    }
    old.checksum = fnv((const uint8_t *)&old.config, sizeof(old.config));
    std::string image((const char *)&old, sizeof(old));
    LittleFS.files.clear();
    LittleFS.files["/modbus.bin"] = image;

    static ModbusSystemConfig cfg;
    CHECK(ModbusConfigManager::load(cfg));
    CHECK(cfg.revision == 8);                                   /* saved once */
    for (int i = 0; i < 3; i++)
    {
        const ModbusDeviceConfig &d = cfg.devices[i];
        const OldDevice &o = old.config.devices[i];
        CHECK(d.enabled == o.enabled && d.slave_id == o.slave_id && d.channel == o.channel);
        CHECK(d.baud_rate == o.baud_rate && d.poll_interval_ms == o.poll_interval_ms);
        CHECK(strcmp(d.device_key, o.device_key) == 0 && strcmp(d.display_name, o.display_name) == 0);
        CHECK(d.point_count == o.point_count);
        CHECK(memcmp(&cfg.points[d.first_point], o.points, d.point_count * sizeof(ModbusPointConfig)) == 0);
    }
    for (int i = 3; i < MODBUS_DEVICE_SLOTS; i++) CHECK(!cfg.devices[i].enabled && cfg.devices[i].point_count == 0);
    CHECK(LittleFS.files["/modbus.bin"] == image);              /* old firmware still finds it */

    static ModbusSystemConfig again;
    CHECK(ModbusConfigManager::load(again));
    CHECK(memcmp(&again, &cfg, sizeof(cfg)) == 0);
    printf("old setup converted ok\n");
}

/* 16 devices of 16 points = the full 256. */
static void Full(ModbusSystemConfig &cfg, const char *key_format)
{
    static ModbusDeviceDraft draft;
    memset(&cfg, 0, sizeof(cfg));
    cfg.revision = 40;
    for (int slot = 0; slot < 16; slot++)
    {
        CHECK(ModbusConfigManager::applyTemplate(draft, "custom"));
        ModbusDeviceConfig &d = draft.device;
        snprintf(d.device_key, sizeof(d.device_key), "meter_%02d", slot);
        d.slave_id = slot + 1; d.channel = slot % 3;
        d.point_count = 16;
        for (int i = 0; i < 16; i++)
        {
            ModbusPointConfig &p = draft.points[i];
            p = draft.points[0];
            snprintf(p.key, sizeof(p.key), key_format, slot, i);
            p.address = slot * 100 + i;
            p.scale = 0.5f; p.decimals = 2;
        }
        CHECK(ModbusConfigManager::putDevice(cfg, slot, draft));
    }
}

static void CheckRecord(const ModbusSystemConfig &cfg, const GenericTable &t)
{
    CHECK(t.point_count == 256);
    for (int slot = 0; slot < 16; slot++)
    {
        const GenericDeviceTelemetry &d = t.devices[slot];
        CHECK(d.enabled && d.online && d.point_count == 16);
        CHECK(strcmp(d.device_key, cfg.devices[slot].device_key) == 0);
        for (int i = 0; i < 16; i++)
        {
            const GenericPointTelemetry &p = t.points[d.first_point + i];
            const ModbusPointConfig &c = cfg.points[cfg.devices[slot].first_point + i];
            CHECK(p.valid && strcmp(p.key, c.key) == 0 && p.type == GenericValueType::FLOAT);
            CHECK(p.value.real == (slot * 100 + i) * 0.5f);
        }
    }
}

/* The same document mqtt_client builds, for its size. */
static size_t PayloadBytes(const TelemetrySnapshot &snap)
{
    JsonDocument doc;
    doc["v"] = 3; doc["boardId"] = "RESS-000000001"; doc["seq"] = "4294967295";
    JsonArray batch = doc["batch"].to<JsonArray>();
    for (int slot = 0; slot < 16; slot++)
    {
        const GenericDeviceTelemetry &d = snap.modbus.devices[slot];
        JsonObject device = batch.add<JsonObject>();
        device["d"] = d.device_key; device["ts"] = 4294967295u;
        JsonArray data = device["data"].to<JsonArray>();
        for (int i = 0; i < d.point_count; i++)
        {
            JsonObject item = data.add<JsonObject>();
            item["k"] = snap.modbus.points[d.first_point + i].key;
            item["v"] = -12345.678f;                /* a long value */
        }
    }
    return measureJson(doc);
}

/* What mqtt_client sends for one value. */
static std::string Json(const GenericPointTelemetry &p)
{
    JsonDocument doc;
    switch (p.type) {
    case GenericValueType::U32: doc["v"] = p.value.u32; break;
    case GenericValueType::FLOAT: doc["v"] = p.value.real; break;
    case GenericValueType::FIXED: doc["v"] = p.value.number; break;
    default: return "?";
    }
    std::string out;
    serializeJson(doc, out);
    return out;
}

static const GenericPointTelemetry *Find(const GenericTable &t, const char *key)
{
    const GenericDeviceTelemetry &d = t.devices[GENERIC_IO_SLOT];
    CHECK(d.enabled && d.online && strcmp(d.device_key, "io") == 0);
    for (int i = 0; i < d.point_count; i++)
        if (strcmp(t.points[d.first_point + i].key, key) == 0) return &t.points[d.first_point + i];
    return nullptr;
}

static void CheckInputs(const GenericTable &t)
{
    CHECK(t.devices[GENERIC_IO_SLOT].point_count == 4);    /* the broken loop sends nothing */
    CHECK(Json(*Find(t, "tank")) == "{\"v\":50}");
    CHECK(Find(t, "press")->value.real > 7.99f && Find(t, "press")->value.real < 8.01f);
    CHECK(Find(t, "broken") == nullptr);                /* 0 V on a 4-20 mA input */
    CHECK(Json(*Find(t, "water")) == "{\"v\":4000000.125}");
    CHECK(Json(*Find(t, "door")) == "{\"v\":0}");
}

static void Inputs(ModbusSystemConfig &cfg)
{
    static IoSystemConfig io;
    IoConfigManager::resetDefaults(io);
    String reason;
    CHECK(!IoConfigManager::anyEnabled(io) && IoConfigManager::validate(io, reason));
    auto set = [&](int ch, uint8_t mode, const char *key, float high, float param, uint8_t dec) {
        IoChannelConfig &c = io.channel[ch];
        c.mode = mode; strlcpy(c.key, key, sizeof(c.key)); c.high = high; c.param = param; c.decimals = dec;
    };
    set(0, IO_MODE_VOLTAGE, "tank", 100, 250, 1);
    set(1, IO_MODE_CURRENT, "press", 16, 250, 2);
    set(2, IO_MODE_CURRENT, "broken", 16, 250, 2);
    set(4, IO_MODE_COUNTER, "water", 0, 1000, 3);
    set(5, IO_MODE_STATE, "door", 0, 1, 0);
    CHECK(IoConfigManager::validate(io, reason) && IoConfigManager::save(io));
    static IoSystemConfig again;
    IoConfigManager::load(again);
    CHECK(memcmp(&again, &io, sizeof(io)) == 0);
    STM32UARTBridge::setInputs(&io);

    /* with the 16 devices and 256 points */
    cfg.revision++;
    CHECK(STM32UARTBridge::sendModbusConfig(cfg));
    CHECK(stm_devices() == 16 && stm_points() == 256);
    stm_run();
    CHECK(stm_inputs() == 5);
    CHECK(STM32UARTBridge::setCounter(4, 4000000.125));
    CHECK(!STM32UARTBridge::setCounter(5, 1.0));
    stm_inputs_roundtrip();
    stm_run();

    s_got_count = 0;
    CHECK(stm_record(2000) == 256 + 4);
    STM32UARTBridge::process();
    CHECK(s_got_count == 1 && s_got.modbus.point_count == 256 + 5 - 1);
}

/* A logger without any Modbus device: the inputs alone. */
static void InputsOnly(ModbusSystemConfig &cfg)
{
    static ModbusSystemConfig none;
    ModbusConfigManager::resetDefaults(none);
    for (int i = 0; i < MODBUS_DEVICE_SLOTS; i++) none.devices[i].enabled = false;
    none.revision = cfg.revision + 1;
    String reason;
    CHECK(!ModbusConfigManager::validate(none, reason));
    ModbusConfigManager::setInputsInUse(true);
    CHECK(ModbusConfigManager::validate(none, reason));
    CHECK(STM32UARTBridge::sendModbusConfig(none));
    CHECK(stm_devices() == 0 && stm_revision() == none.revision);
    stm_eeprom_roundtrip();
    stm_run();

    s_got_count = 0;
    CHECK(stm_record(2001) == 4);
    STM32UARTBridge::process();
    CHECK(s_got_count == 1 && s_got.config_revision == none.revision);
    CHECK(s_got.modbus.devices[GENERIC_IO_SLOT].point_count == 4);

    STM32UARTBridge::requestLive();
    pump();
    STM32UARTBridge::process();
    delay(5);                                  /* the page time stamp is "now | 1": let the clock pass it */
    CHECK(STM32UARTBridge::getLiveDevices() != nullptr);
    CheckInputs(*STM32UARTBridge::getLiveDevices());

    /* "io" is taken while the inputs are in use */
    static ModbusSystemConfig taken;
    taken = cfg;
    strlcpy(taken.devices[0].device_key, "io", sizeof(taken.devices[0].device_key));
    CHECK(!ModbusConfigManager::validate(taken, reason));
    ModbusConfigManager::setInputsInUse(false);
    CHECK(ModbusConfigManager::validate(taken, reason));

    /* everything off: the STM32 refuses an empty setup */
    STM32UARTBridge::setInputs(nullptr);
    none.revision++;
    CHECK(!STM32UARTBridge::sendModbusConfig(none));
    printf("board inputs ok: with 16 devices, alone, and in MQTT form\n");
}

/* ======================================================================
 * A replaced ESP32: it must take the old settings back from the STM32 and
 * never overwrite them with its defaults.
 * ====================================================================== */

static void SetUserSettings(SystemConfig &c)
{
    NVSConfigManager::resetDefaults(c);
    strlcpy(c.wifi_ssid, "Plant,Wifi", sizeof(c.wifi_ssid));           /* commas and quotes: */
    strlcpy(c.wifi_pass, "pa,ss\"w0rd;&", sizeof(c.wifi_pass));          /* no framing trouble */
    strlcpy(c.mqtt_server, "broker.example.com", sizeof(c.mqtt_server));
    c.mqtt_port = 1884;
    strlcpy(c.board_id, "RB-USER-01", sizeof(c.board_id));
    strlcpy(c.mqtt_user, "user,one", sizeof(c.mqtt_user));
    strlcpy(c.mqtt_pass, "secret,pass", sizeof(c.mqtt_pass));
    c.send_interval_min = 5;
    c.tz_minutes = 480;
    strlcpy(c.topic_telemetry, "plant/telemetry", sizeof(c.topic_telemetry));
    strlcpy(c.topic_status, "plant/status", sizeof(c.topic_status));
    strlcpy(c.topic_cmd, "plant/cmd", sizeof(c.topic_cmd));
    std::string url = "https://updates.example.com/" + std::string(340, 'u') + ".json";
    strlcpy(c.ota_manifest_url, url.c_str(), sizeof(c.ota_manifest_url));
    c.link_mode = LINK_LTE_THEN_WIFI;
    c.apn_auto = false;
    c.apn_auth = APN_AUTH_PAP;
    strlcpy(c.apn, "internet.example", sizeof(c.apn));
    strlcpy(c.apn_user, "apnuser", sizeof(c.apn_user));
    strlcpy(c.apn_pass, "apn,pass", sizeof(c.apn_pass));
    c.wifi_enabled = false;
    c.eth_mode = 1;
    strlcpy(c.eth_ip, "192.168.1.50", sizeof(c.eth_ip));
    strlcpy(c.eth_mask, "255.255.255.0", sizeof(c.eth_mask));
    strlcpy(c.eth_gw, "192.168.1.1", sizeof(c.eth_gw));
    strlcpy(c.eth_dns, "8.8.4.4", sizeof(c.eth_dns));
    c.revision = 3;
}

static void SameSettings(const SystemConfig &a, const SystemConfig &b)
{
    CHECK(strcmp(a.wifi_ssid, b.wifi_ssid) == 0 && strcmp(a.wifi_pass, b.wifi_pass) == 0);
    CHECK(strcmp(a.mqtt_server, b.mqtt_server) == 0 && a.mqtt_port == b.mqtt_port);
    CHECK(strcmp(a.board_id, b.board_id) == 0 && strcmp(a.mqtt_user, b.mqtt_user) == 0);
    CHECK(strcmp(a.mqtt_pass, b.mqtt_pass) == 0);
    CHECK(a.send_interval_min == b.send_interval_min && a.tz_minutes == b.tz_minutes);
    CHECK(strcmp(a.topic_telemetry, b.topic_telemetry) == 0 && strcmp(a.topic_status, b.topic_status) == 0);
    CHECK(strcmp(a.topic_cmd, b.topic_cmd) == 0 && strcmp(a.ota_manifest_url, b.ota_manifest_url) == 0);
    CHECK(a.link_mode == b.link_mode && a.apn_auto == b.apn_auto && a.apn_auth == b.apn_auth);
    CHECK(a.wifi_enabled == b.wifi_enabled);
    CHECK(a.eth_mode == b.eth_mode && strcmp(a.eth_ip, b.eth_ip) == 0 && strcmp(a.eth_mask, b.eth_mask) == 0);
    CHECK(strcmp(a.eth_gw, b.eth_gw) == 0 && strcmp(a.eth_dns, b.eth_dns) == 0);
    CHECK(strcmp(a.apn, b.apn) == 0 && strcmp(a.apn_user, b.apn_user) == 0 && strcmp(a.apn_pass, b.apn_pass) == 0);
}

static void BuildSetup(ModbusSystemConfig &cfg, IoSystemConfig &io)
{
    Full(cfg, "u%02d_val_%02d");
    for (int slot = 0; slot < 16; slot++)
    {
        ModbusDeviceConfig &d = cfg.devices[slot];
        snprintf(d.display_name, sizeof(d.display_name), "Meter, no. %d", slot);
        strlcpy(d.template_name, slot % 2 ? "larkin" : "custom", sizeof(d.template_name));
        for (int i = 0; i < d.point_count; i++)
        {
            ModbusPointConfig &p = cfg.points[d.first_point + i];
            snprintf(p.label, sizeof(p.label), "Reading %d.%d", slot, i);
            strlcpy(p.unit, i % 3 ? "kW" : "V,Ah", sizeof(p.unit));
        }
    }
    cfg.devices[5].enabled = false;                 /* off, but its points must survive */

    IoConfigManager::resetDefaults(io);
    auto set = [&](int ch, uint8_t mode, const char *key, const char *label, const char *unit, float high, float param) {
        IoChannelConfig &c = io.channel[ch];
        c.mode = mode; strlcpy(c.key, key, sizeof(c.key)); strlcpy(c.label, label, sizeof(c.label));
        strlcpy(c.unit, unit, sizeof(c.unit)); c.high = high; c.param = param; c.decimals = 2;
    };
    set(0, IO_MODE_VOLTAGE, "tank", "Water tank", "%", 100, 250);
    set(1, IO_MODE_CURRENT, "press", "Pressure", "bar", 16, 249.5f);
    set(5, IO_MODE_COUNTER, "water", "Water meter", "m3", 0, 1000);
    strlcpy(io.channel[3].label, "Spare analog", sizeof(io.channel[3].label));   /* off: the label stays */
}

static void SameSetup(const ModbusSystemConfig &a, const ModbusSystemConfig &b, bool names)
{
    CHECK(a.revision == b.revision);
    for (int slot = 0; slot < MODBUS_DEVICE_SLOTS; slot++)
    {
        const ModbusDeviceConfig &x = a.devices[slot], &y = b.devices[slot];
        CHECK(x.enabled == y.enabled && strcmp(x.device_key, y.device_key) == 0 && x.slave_id == y.slave_id);
        CHECK(x.channel == y.channel && x.baud_rate == y.baud_rate && x.serial_format == y.serial_format);
        CHECK(x.poll_interval_ms == y.poll_interval_ms && x.offline_retry_ms == y.offline_retry_ms);
        CHECK(x.point_count == y.point_count && x.first_point == y.first_point);
        if (names) CHECK(strcmp(x.display_name, y.display_name) == 0 && strcmp(x.template_name, y.template_name) == 0);
        for (int i = 0; i < x.point_count; i++)
        {
            const ModbusPointConfig &p = a.points[x.first_point + i], &q = b.points[y.first_point + i];
            CHECK(p.enabled == q.enabled && p.publish == q.publish && strcmp(p.key, q.key) == 0);
            CHECK(p.function_code == q.function_code && p.address == q.address && p.register_count == q.register_count);
            CHECK(p.data_type == q.data_type && p.scale == q.scale && p.offset == q.offset && p.decimals == q.decimals);
            CHECK(p.transform == q.transform && p.auxiliary_address == q.auxiliary_address);
            CHECK(p.transform_parameter == q.transform_parameter && p.source_a == q.source_a);
            CHECK(p.source_b == q.source_b && p.source_c == q.source_c);
            if (names) CHECK(strcmp(p.label, q.label) == 0 && strcmp(p.unit, q.unit) == 0);
        }
    }
}

static void SameInputs(const IoSystemConfig &a, const IoSystemConfig &b, bool names)
{
    for (int ch = 0; ch < IO_COUNT; ch++)
    {
        const IoChannelConfig &x = a.channel[ch], &y = b.channel[ch];
        CHECK(x.mode == y.mode);
        if (x.mode != IO_MODE_OFF)      /* an input that is off is not stored in the STM32 */
        {
            CHECK(x.invert == y.invert && x.decimals == y.decimals && strcmp(x.key, y.key) == 0);
            CHECK(x.low == y.low && x.high == y.high && x.param == y.param);
        }
        if (names) CHECK(strcmp(x.label, y.label) == 0 && strcmp(x.unit, y.unit) == 0);
    }
}

static void NewEsp32(SystemConfig &settings, ModbusSystemConfig &setup, IoSystemConfig &io)
{
    g_nvs.kv.clear();
    LittleFS.files.clear();
    memset(&settings, 0, sizeof(settings));
    NVSConfigManager::loadConfig(settings);
    CHECK(NVSConfigManager::createdDefaults() && settings.revision == 0);
    IoConfigManager::load(io);
    ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(io));
    ModbusConfigManager::load(setup);
    CHECK(ModbusConfigManager::lastLoadWasDefault());
    STM32UARTBridge::setInputs(&io);
}

static void Decisions()
{
    using RestoreLogic::Action;
    /* setup: only a strictly newer side wins, and silence sends nothing */
    CHECK(RestoreLogic::setup(false, 0, 2) == Action::HOLD && RestoreLogic::setup(false, 9, 2) == Action::HOLD);
    CHECK(RestoreLogic::setup(true, 0, 2) == Action::PUSH);       /* an STM32 with nothing */
    CHECK(RestoreLogic::setup(true, 57, 2) == Action::PULL);      /* a new ESP32: defaults are revision 2 */
    CHECK(RestoreLogic::setup(true, 5, 6) == Action::PUSH);
    CHECK(RestoreLogic::setup(true, 6, 6) == Action::NONE);
    /* settings: revision 0 = defaults */
    CHECK(RestoreLogic::settings(false, false, 0, 0, false) == Action::HOLD);
    CHECK(RestoreLogic::settings(false, false, 0, 4, false) == Action::LATER);
    CHECK(RestoreLogic::settings(true, false, 0, 0, false) == Action::PUSH);
    CHECK(RestoreLogic::settings(true, true, 3, 0, false) == Action::PULL);
    CHECK(RestoreLogic::settings(true, true, 3, 4, false) == Action::PUSH);
    CHECK(RestoreLogic::settings(true, true, 3, 3, true) == Action::NONE);
    CHECK(RestoreLogic::settings(true, true, 3, 3, false) == Action::PULL);   /* a tie: the STM32 wins */
}

static void Blobs()
{
    static SystemConfig a, b;
    SetUserSettings(a);
    static uint8_t buf[BackupBlob::NET_MAX];
    size_t n = BackupBlob::buildNet(a, buf, sizeof(buf));
    CHECK(n > 0 && n < BackupBlob::NET_MAX);
    NVSConfigManager::resetDefaults(b);
    CHECK(BackupBlob::parseNet(buf, n, b));
    SameSettings(a, b);
    CHECK(BackupBlob::buildNet(a, buf, 100) == 0);                    /* too small: refused, not cut */

    /* a tag from a newer firmware is skipped; a cut or garbled blob changes nothing */
    static uint8_t more[BackupBlob::NET_MAX + 8];
    memcpy(more, buf, n);
    more[n] = 200; more[n + 1] = 3; more[n + 2] = 0; more[n + 3] = 1; more[n + 4] = 2; more[n + 5] = 3;
    NVSConfigManager::resetDefaults(b);
    CHECK(BackupBlob::parseNet(more, n + 6, b));
    SameSettings(a, b);
    NVSConfigManager::resetDefaults(b);
    CHECK(!BackupBlob::parseNet(buf, n - 5, b));
    SystemConfig untouched;
    NVSConfigManager::resetDefaults(untouched);
    SameSettings(b, untouched);
    CHECK(!BackupBlob::parseNet(buf, 3, b));

    /* a copy made before the Ethernet address existed has no such tags: DHCP stays */
    const size_t eth_tags = (3 + 1) + (3 + strlen(a.eth_ip)) + (3 + strlen(a.eth_mask)) +
                            (3 + strlen(a.eth_gw)) + (3 + strlen(a.eth_dns));
    NVSConfigManager::resetDefaults(b);
    CHECK(BackupBlob::parseNet(buf, n - eth_tags, b));
    CHECK(b.eth_mode == 0 && b.eth_ip[0] == '\0' && !b.wifi_enabled);
    /* a copy made before "Wi-Fi off" existed has no such tag either: Wi-Fi stays on */
    NVSConfigManager::resetDefaults(b);
    CHECK(b.wifi_enabled && BackupBlob::parseNet(buf, n - eth_tags - 4, b) && b.wifi_enabled);
    /* a bad mode in the copy is refused as a whole */
    static uint8_t bad[BackupBlob::NET_MAX];
    memcpy(bad, buf, n);
    for (size_t i = 4; i + 4 < n; i++)            /* find the mode tag (tag 21, length 1, value 1) */
        if (bad[i] == 21 && bad[i + 1] == 1 && bad[i + 2] == 0 && bad[i + 3] == 1) { bad[i + 3] = 9; break; }
    NVSConfigManager::resetDefaults(b);
    CHECK(!BackupBlob::parseNet(bad, n, b));

    /* names must belong to this table and revision */
    static ModbusSystemConfig m1, m2;
    static IoSystemConfig i1, i2;
    BuildSetup(m1, i1);
    m1.revision = 77;
    static uint8_t names[BackupBlob::NAMES_MAX];
    size_t k = BackupBlob::buildNames(m1, i1, names, sizeof(names));
    CHECK(k > 0 && k <= BackupBlob::NAMES_MAX);
    m2 = m1;
    for (int s = 0; s < 16; s++) { m2.devices[s].display_name[0] = 0; m2.devices[s].template_name[0] = 0; }
    for (int i = 0; i < 256; i++) { m2.points[i].label[0] = 0; m2.points[i].unit[0] = 0; }
    i2 = i1;
    for (auto &c : i2.channel) { c.label[0] = 0; c.unit[0] = 0; }
    CHECK(BackupBlob::applyNames(names, k, m2, i2));
    SameSetup(m1, m2, true);
    SameInputs(i1, i2, true);
    m2.revision = 78;
    CHECK(!BackupBlob::applyNames(names, k, m2, i2));                 /* another revision */
    m2.revision = 77;
    m2.devices[0].point_count--;
    CHECK(!BackupBlob::applyNames(names, k, m2, i2));                 /* another table */
    printf("backup blobs and decisions ok (settings %u bytes, names %u bytes)\n", (unsigned)n, (unsigned)k);
}

static void Replacement()
{
    s_mute = false;
    stm_erase_eeprom();
    g_nvs.kv.clear();
    LittleFS.files.clear();

    /* --- the real board, set up by the user --- */
    static SystemConfig user;
    static ModbusSystemConfig setup;
    static IoSystemConfig io;
    SetUserSettings(user);
    BuildSetup(setup, io);
    ModbusConfigManager::setInputsInUse(true);
    String reason;
    CHECK(IoConfigManager::validate(io, reason) && ModbusConfigManager::validate(setup, reason));
    CHECK(ModbusConfigManager::save(setup) && IoConfigManager::save(io));
    STM32UARTBridge::setInputs(&io);
    CHECK(STM32UARTBridge::sendModbusConfig(setup));
    CHECK(STM32UARTBridge::namesStored());
    stm_store();
    CHECK(NVSConfigManager::saveConfig(user));
    Restore::syncSettings(user);                       /* the STM32 has no copy yet: ours goes there */
    auto info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NET);
    CHECK(info.answered && info.present && info.stamp == 3);
    info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NAMES);
    CHECK(info.present && info.stamp == setup.revision);
    stm_power_cycle();                                 /* the STM32 restarts from its EEPROM */
    CHECK(stm_revision() == setup.revision && stm_devices() == 15 && stm_points() == 256);
    const uint32_t eeprom_before = stm_setup_hash();

    /* --- the ESP32 is replaced: empty NVS, empty LittleFS --- */
    static SystemConfig fresh;
    static ModbusSystemConfig fresh_setup;
    static IoSystemConfig fresh_io;
    NewEsp32(fresh, fresh_setup, fresh_io);
    CHECK(fresh_setup.revision == 2);
    Restore::syncSettings(fresh);
    SameSettings(fresh, user);
    CHECK(!fresh.wifi_enabled);                          /* "Wi-Fi off" is part of the backup */
    CHECK(fresh.revision == 3 && Restore::settingsTrusted() && !Restore::restartRequested());
    Restore::syncSetup(fresh_setup, fresh_io);
    SameSetup(fresh_setup, setup, true);
    SameInputs(fresh_io, io, true);
    CHECK(Restore::mayPushSetup());
    CHECK(stm_setup_hash() == eeprom_before);           /* nothing on the STM32 was changed */

    /* the new ESP32 stored them: after its own restart it needs nothing from the STM32 */
    static SystemConfig again;
    static ModbusSystemConfig again_setup;
    static IoSystemConfig again_io;
    memset(&again, 0, sizeof(again));
    NVSConfigManager::loadConfig(again);
    SameSettings(again, user);
    CHECK(again.revision == 3);
    IoConfigManager::load(again_io);
    ModbusConfigManager::load(again_setup);
    CHECK(!ModbusConfigManager::lastLoadWasDefault());
    SameSetup(again_setup, setup, true);
    SameInputs(again_io, io, true);
    printf("replaced ESP32 got its settings, devices, points, names and inputs back from the STM32\n");

    /* --- the STM32 does not answer at first --- */
    NewEsp32(fresh, fresh_setup, fresh_io);
    s_mute = true;
    Restore::syncSettings(fresh);
    CHECK(!Restore::settingsTrusted() && fresh.revision == 0);
    Restore::syncSetup(fresh_setup, fresh_io);
    CHECK(!Restore::mayPushSetup());
    s_mute = false;
    CHECK(stm_setup_hash() == eeprom_before && stm_revision() == setup.revision);     /* nothing was sent */
    for (int s = 0; s < 120 && !(Restore::settingsTrusted() && Restore::mayPushSetup()); s++)
    {
        delay(1000);
        Restore::process();
    }
    CHECK(Restore::settingsTrusted() && Restore::mayPushSetup() && Restore::restartRequested());
    SameSettings(fresh, user);
    SameSetup(fresh_setup, setup, true);
    CHECK(stm_setup_hash() == eeprom_before);
    printf("silent STM32: nothing sent, everything restored when it answered\n");

    /* --- the settings copy is damaged: it is never overwritten with defaults --- */
    CHECK(stm_corrupt_backup(1));
    const uint32_t damaged = stm_setup_hash();
    static SystemConfig fresh2;
    static ModbusSystemConfig fresh2_setup;
    static IoSystemConfig fresh2_io;
    NewEsp32(fresh2, fresh2_setup, fresh2_io);
    Restore::syncSettings(fresh2);
    CHECK(!Restore::settingsTrusted() && stm_setup_hash() == damaged);
    /* the user saves new settings: that is the repair */
    strlcpy(fresh2.board_id, "RB-NEW", sizeof(fresh2.board_id));
    ++fresh2.revision;
    CHECK(NVSConfigManager::saveConfig(fresh2));
    Restore::settingsChanged();
    CHECK(Restore::settingsTrusted());
    static uint8_t blob[BackupBlob::NET_MAX];
    uint16_t size = 0;
    uint32_t stamp = 0;
    CHECK(STM32UARTBridge::backupGet(STM32UARTBridge::BACKUP_NET, blob, sizeof(blob), size, stamp) ==
          STM32UARTBridge::BackupResult::OK && stamp == 1);
    static SystemConfig got;
    NVSConfigManager::resetDefaults(got);
    CHECK(BackupBlob::parseNet(blob, size, got) && strcmp(got.board_id, "RB-NEW") == 0);
    printf("damaged settings copy: kept as it was, repaired by the user's save\n");

    /* --- the names copy is damaged: the setup still comes back, with the keys as names --- */
    CHECK(stm_corrupt_backup(2));
    NewEsp32(fresh2, fresh2_setup, fresh2_io);
    Restore::syncSettings(fresh2);
    Restore::syncSetup(fresh2_setup, fresh2_io);
    SameSetup(fresh2_setup, setup, false);
    SameInputs(fresh2_io, io, false);
    CHECK(strcmp(fresh2_setup.points[0].label, fresh2_setup.points[0].key) == 0);
    CHECK(strcmp(fresh2_setup.devices[3].display_name, fresh2_setup.devices[3].device_key) == 0);
    info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NAMES);
    CHECK(info.present && info.stamp == setup.revision);               /* written again from the keys */
    printf("damaged names copy: setup restored with key names, copy repaired\n");

    /* --- an ESP32 with a newer setup sends it --- */
    static ModbusSystemConfig newer;
    newer = setup;
    strlcpy(newer.points[1].label, "Edited label", sizeof(newer.points[1].label));
    CHECK(ModbusConfigManager::save(newer));                          /* revision + 1 */
    uint32_t before = stm_revision();
    Restore::syncSetup(newer, io);
    CHECK(stm_revision() == newer.revision && newer.revision == before + 1);
    uint16_t nsize = 0;
    static uint8_t nbuf[BackupBlob::NAMES_MAX];
    CHECK(STM32UARTBridge::backupGet(STM32UARTBridge::BACKUP_NAMES, nbuf, sizeof(nbuf), nsize, stamp) ==
          STM32UARTBridge::BackupResult::OK && stamp == newer.revision);
    printf("newer ESP32 setup sent, names updated\n");

    /* --- the user saved a setup while the STM32 was away: it still wins later --- */
    static ModbusSystemConfig edited;
    edited = newer;
    edited.revision = newer.revision - 5;                             /* looks older than the STM32's */
    strlcpy(edited.points[2].label, "Saved while away", sizeof(edited.points[2].label));
    Restore::setupSaved(false);
    Restore::syncSetup(edited, io);
    CHECK(edited.revision == newer.revision + 1 && stm_revision() == edited.revision);
    Restore::setupSaved(true);
    printf("a setup saved while the STM32 was away is not lost\n");

    /* --- a power cut while the backup is written --- */
    static SystemConfig cut_cfg;
    SetUserSettings(cut_cfg);
    cut_cfg.revision = 9;
    NewEsp32(fresh2, fresh2_setup, fresh2_io);
    Restore::syncSettings(fresh2);                                    /* takes the stored copy */
    fresh2 = cut_cfg;
    CHECK(NVSConfigManager::saveConfig(fresh2));
    s_frames_to_stm = 0;
    s_cut_after = 4;                                                  /* dies after a few frames */
    Restore::settingsChanged();
    s_mute = false;
    info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NET);
    CHECK(info.answered && !info.present);                            /* no half copy is ever valid */
    delay(31000);
    Restore::process();                                               /* it tries again */
    info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NET);
    CHECK(info.present && info.stamp == 9);
    printf("power cut during a backup: no half copy, written again later\n");
}

/* Two new boards, and a board that was working before the backup existed. */
static void FirstUseAndUpgrade()
{
    s_mute = false;
    static SystemConfig fresh;
    static ModbusSystemConfig fresh_setup;
    static IoSystemConfig fresh_io;

    /* new ESP32, new STM32: the factory settings go to the STM32 */
    stm_erase_eeprom();
    stm_power_cycle();
    CHECK(stm_revision() == 0);
    NewEsp32(fresh, fresh_setup, fresh_io);
    Restore::syncSettings(fresh);
    Restore::syncSetup(fresh_setup, fresh_io);
    CHECK(Restore::settingsTrusted() && Restore::mayPushSetup());
    auto info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NET);
    CHECK(info.present && info.stamp == 0);
    CHECK(stm_revision() == fresh_setup.revision && stm_devices() == 2);
    printf("two new boards: factory settings and setup are stored in the STM32\n");

    /* a board in the field, upgraded from the old firmware: nothing is lost, the backup is made */
    static SystemConfig user;
    static ModbusSystemConfig setup;
    static IoSystemConfig io;
    SetUserSettings(user);
    BuildSetup(setup, io);
    ModbusConfigManager::setInputsInUse(true);
    stm_erase_eeprom();
    stm_power_cycle();
    g_nvs.kv.clear();
    LittleFS.files.clear();
    CHECK(ModbusConfigManager::save(setup) && IoConfigManager::save(io));
    STM32UARTBridge::setInputs(&io);
    CHECK(STM32UARTBridge::sendModbusConfig(setup));
    stm_store();
    stm_erase_backups();                                       /* the old firmware knew no backups */
    info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NAMES);
    CHECK(info.answered && !info.present);
    CHECK(NVSConfigManager::saveConfig(user));
    g_nvs.kv.erase("s_rev");                                   /* the old firmware had no revision */

    static SystemConfig old_cfg;
    memset(&old_cfg, 0, sizeof(old_cfg));
    NVSConfigManager::loadConfig(old_cfg);
    CHECK(!NVSConfigManager::createdDefaults() || old_cfg.revision == 1);
    CHECK(old_cfg.revision == 1);
    SameSettings(old_cfg, user);
    static ModbusSystemConfig old_setup;
    static IoSystemConfig old_io;
    IoConfigManager::load(old_io);
    ModbusConfigManager::setInputsInUse(IoConfigManager::anyEnabled(old_io));
    ModbusConfigManager::load(old_setup);
    CHECK(!ModbusConfigManager::lastLoadWasDefault());
    STM32UARTBridge::setInputs(&old_io);
    Restore::syncSettings(old_cfg);
    Restore::syncSetup(old_setup, old_io);
    SameSettings(old_cfg, user);
    SameSetup(old_setup, setup, true);
    info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NET);
    CHECK(info.present && info.stamp == 1);
    info = STM32UARTBridge::backupInfo(STM32UARTBridge::BACKUP_NAMES);
    CHECK(info.present && info.stamp == setup.revision);
    CHECK(stm_revision() == setup.revision && stm_devices() == 15);
    printf("board upgraded from the old firmware: its settings stay and the backup is made\n");

    /* and now that one is replaced: everything comes back */
    stm_power_cycle();
    NewEsp32(fresh, fresh_setup, fresh_io);
    Restore::syncSettings(fresh);
    Restore::syncSetup(fresh_setup, fresh_io);
    SameSettings(fresh, user);
    SameSetup(fresh_setup, setup, true);
    SameInputs(fresh_io, io, true);
    printf("...and when it is replaced afterwards, everything comes back\n");
}

/* Ethernet on the STM32, seen from the ESP32: the status in the heartbeat answer and the setting. */
/* The ESP32 tells the STM32 console which links it has ($STAT,NET,...). */
static void LinkReport()
{
    s_mute = false;
    CHECK(stm_net_wifi_on(nullptr) == -1);                   /* nothing yet */
    STM32UARTBridge::sendStatus("STAT,NET,0,0,0.0.0.0,192.168.4.1,0,off");
    pump();
    char ip[16] = "";
    CHECK(stm_net_wifi_on(ip) == 0 && strcmp(ip, "192.168.4.1") == 0);
    STM32UARTBridge::sendStatus("STAT,NET,1,1,192.168.1.20,192.168.4.1,1,ready");
    pump();
    CHECK(stm_net_wifi_on(ip) == 1 && strcmp(ip, "192.168.4.1") == 0);
    printf("link report from the ESP32 reaches the STM32 console\n");
}

/* Ethernet frames through the UART, both ways (bridge stage 2). */
static std::vector<std::vector<uint8_t>> s_net_got;
static void NetHandler(const uint8_t *f, size_t n) { s_net_got.emplace_back(f, f + n); }

static std::vector<uint8_t> MakeFrame(const uint8_t *dst, size_t n, uint8_t seed)
{
    std::vector<uint8_t> f(n);
    for (size_t i = 0; i < n; i++) f[i] = (uint8_t)(seed + i * 7);
    memcpy(&f[0], dst, 6);
    return f;
}

static void NetFrames()
{
    s_mute = false;
    stm_eth_hooks(1);
    static const uint8_t mac[6] = {0x24, 0x6F, 0x28, 0x11, 0x22, 0x33}, other[6] = {2, 0x52, 1, 2, 3, 4};
    EthFrames::setMac(mac);
    EthFrames::setHandler(NetHandler);
    EthFrames::resetStats();
    uint8_t seen[6];

    /* the STM32 knows the MAC address only after the heartbeat */
    CHECK(!stm_bridge_active() && !stm_bridge_mac(seen));
    EthFrames::heartbeat();
    pump();
    CHECK(stm_bridge_active() && stm_bridge_mac(seen) && memcmp(seen, mac, 6) == 0);
    EthFrames::setEnabled(false);
    stm_bridge_time(36000);                                  /* silent for 35 s: the bridge is off again */
    EthFrames::heartbeat();                                  /* switched off: nothing is sent */
    pump();
    CHECK(!stm_bridge_active());
    EthFrames::setEnabled(true);
    EthFrames::heartbeat();
    pump();
    CHECK(stm_bridge_active());

    /* cable -> ESP32: the shortest, a typical and the longest frame */
    const size_t sizes[] = {14, 60, 342, 1514};
    for (size_t n : sizes)
    {
        std::vector<uint8_t> f = MakeFrame(mac, n, (uint8_t)n);
        CHECK(stm_send_eth_frame(f.data(), (uint16_t)n));
        STM32UARTBridge::process();
        CHECK(!s_net_got.empty() && s_net_got.back() == f);
    }
    CHECK(s_net_got.size() == 4 && EthFrames::stats().from_wire == 4 && EthFrames::stats().unicast == 4);
    CHECK(EthFrames::stats().bytes == 14 + 60 + 342 + 1514);
    std::vector<uint8_t> small(13, 0), big(1515, 0);
    CHECK(!stm_send_eth_frame(small.data(), 13) && !stm_send_eth_frame(big.data(), 1515));    /* refused by the STM32 */

    /* ESP32 -> cable */
    unsigned wired = stm_wire_count();
    for (size_t n : sizes)
    {
        std::vector<uint8_t> f = MakeFrame(other, n, (uint8_t)(n + 1));
        CHECK(EthFrames::send(f.data(), n));
        pump();
        uint8_t back[1536];
        CHECK(stm_wire_count() == ++wired && stm_wire_last(back) == n && memcmp(back, f.data(), n) == 0);
    }
    CHECK(EthFrames::stats().to_wire == 4);
    CHECK(!EthFrames::send(small.data(), 13) && !EthFrames::send(big.data(), 1515) && EthFrames::stats().to_wire_failed == 2);

    /* the chip cannot send: counted, and the next frame still goes */
    stm_wire_ok(0);
    std::vector<uint8_t> f = MakeFrame(other, 100, 9);
    CHECK(EthFrames::send(f.data(), f.size()));
    pump();
    unsigned from_esp, to_wire, wire_fail, bad;
    stm_bridge_stats(&from_esp, &to_wire, &wire_fail, &bad);
    CHECK(from_esp == 5 && to_wire == 4 && wire_fail == 1 && bad == 0);
    stm_wire_ok(1);
    CHECK(EthFrames::send(f.data(), f.size()));
    pump();
    CHECK(stm_wire_count() == wired + 1);

    /* broken hex with a correct checksum, and a wrong checksum: neither reaches the cable */
    auto raw = [](const char *payload, bool good)
    {
        char line[200];
        snprintf(line, sizeof(line), "$%s*%02X\r\n", payload, STM32UARTBridge::calcChecksum(payload) ^ (good ? 0 : 0x5A));
        Serial1.write((const uint8_t *)line, strlen(line));
        pump();
    };
    raw("NETF,TX,0011223344556677889900AABBCCDDEEFFZZ", true);
    raw("NETF,TX,0011223344556677889900AABBCCDDEEFF00", false);
    raw("NETF,TX,001122", true);                              /* shorter than a header */
    stm_bridge_stats(&from_esp, &to_wire, &wire_fail, &bad);
    CHECK(bad == 2 && to_wire == 5 && wire_fail == 1);

    /* the console test: our request goes on the cable, and the router's answer comes back */
    const uint8_t gw[4] = {192, 168, 1, 1};
    wired = stm_wire_count();
    CHECK(EthFrames::probe(gw));
    pump();
    uint8_t arp[1536];
    CHECK(stm_wire_count() == wired + 1 && stm_wire_last(arp) == 42);
    static const uint8_t bc[6] = {255, 255, 255, 255, 255, 255};
    CHECK(memcmp(arp, bc, 6) == 0 && memcmp(arp + 6, mac, 6) == 0 && arp[12] == 8 && arp[13] == 6);
    CHECK(arp[21] == 1 && memcmp(arp + 22, mac, 6) == 0 && memcmp(arp + 28, "\0\0\0\0", 4) == 0 && memcmp(arp + 38, gw, 4) == 0);
    CHECK(EthFrames::stats().probes == 1 && EthFrames::stats().probe_replies == 0);
    uint8_t reply[60] = {0};
    memcpy(reply, mac, 6);                                    /* the router answers to our MAC */
    memcpy(reply + 6, other, 6);
    reply[12] = 8; reply[13] = 6; reply[15] = 1; reply[16] = 8; reply[18] = 6; reply[19] = 4; reply[21] = 2;
    memcpy(reply + 22, other, 6); memcpy(reply + 28, gw, 4); memcpy(reply + 32, mac, 6);
    CHECK(stm_send_eth_frame(reply, sizeof(reply)));
    STM32UARTBridge::process();
    CHECK(EthFrames::stats().probe_replies == 1 && EthFrames::stats().arp == 1);

    /* an answer from another address is not ours */
    EthFrames::probe(gw);
    reply[28] = 10;
    CHECK(stm_send_eth_frame(reply, sizeof(reply)));
    STM32UARTBridge::process();
    CHECK(EthFrames::stats().probe_replies == 1);

    /* DHCP test: our request goes on the cable; an offer addressed to our MAC, or by broadcast, is recognised */
    for (int variant = 0; variant < 2; variant++)
    {
        pump();
        wired = stm_wire_count();
        CHECK(EthFrames::dhcpDiscover(variant == 1));
        pump();
        uint8_t d[1536];
        CHECK(stm_wire_count() == wired + 1 && stm_wire_last(d) == 342);
        CHECK(memcmp(d, bc, 6) == 0 && memcmp(d + 6, mac, 6) == 0 && d[12] == 8 && d[13] == 0);
        uint32_t sum = 0;
        for (int i = 14; i < 34; i += 2) sum += (uint32_t)((d[i] << 8) | d[i + 1]);
        while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
        CHECK(sum == 0xFFFF);                                    /* the IP header checksum is right */
        CHECK(d[14] == 0x45 && d[23] == 17 && d[34 + 1] == 68 && d[34 + 3] == 67);
        CHECK(((d[16] << 8) | d[17]) == 342 - 14 && ((d[38] << 8) | d[39]) == 342 - 34);
        {   /* the UDP checksum, with the pseudo header, adds up */
            uint32_t u = 0xFFFF + 0xFFFF + 17 + (uint32_t)(342 - 34);
            for (int i = 34; i + 1 < 342; i += 2) u += (uint32_t)((d[i] << 8) | d[i + 1]);
            if ((342 - 34) & 1) u += (uint32_t)(d[342 - 1] << 8);
            while (u >> 16) u = (u & 0xFFFF) + (u >> 16);
            CHECK(u == 0xFFFF);
        }
        CHECK(d[42 + 243] == 61 && d[42 + 245] == 1 && memcmp(d + 42 + 246, mac, 6) == 0);
        CHECK(d[42] == 1 && memcmp(d + 42 + 28, mac, 6) == 0 && d[42 + 236] == 0x63 && d[42 + 240] == 53 && d[42 + 242] == 1);
        CHECK((d[42 + 10] == 0x80) == (variant == 1));
        uint8_t offer[342];
        memset(offer, 0, sizeof(offer));
        memcpy(offer, variant == 1 ? bc : mac, 6);
        memcpy(offer + 6, other, 6);
        offer[12] = 8; offer[13] = 0; offer[14] = 0x45; offer[23] = 17;
        offer[26] = 192; offer[27] = 168; offer[28] = 1; offer[29] = 1;           /* from the router */
        offer[34 + 1] = 67; offer[34 + 3] = 68;
        memcpy(offer + 42, d + 42, 8); offer[42] = 2;                             /* reply, same xid */
        offer[42 + 16] = 192; offer[42 + 17] = 168; offer[42 + 18] = 1; offer[42 + 19] = 99 + variant;
        memcpy(offer + 42 + 28, mac, 6);
        unsigned before_offers = EthFrames::stats().dhcp_offers;
        CHECK(stm_send_eth_frame(offer, sizeof(offer)));
        STM32UARTBridge::process();
        const EthFrames::Stats &st = EthFrames::stats();
        CHECK(st.dhcp_offers == before_offers + 1 && st.to_us_unicast_dhcp == (unsigned)(variant == 0 ? 1 : 1));
        CHECK(st.offer_ip[3] == 99 + variant && st.offer_server[3] == 1 && st.dhcp_sent == (unsigned)(variant + 1));
        /* the same offer again, or one for another request, does not count twice */
        CHECK(stm_send_eth_frame(offer, sizeof(offer)));
        STM32UARTBridge::process();
        CHECK(EthFrames::stats().dhcp_offers == before_offers + 1);
    }

    /* a damaged frame from the STM32 is counted as bad, not passed on */
    size_t got = s_net_got.size();
    char line[64];
    const char *payload = "NETF,RX,00";
    snprintf(line, sizeof(line), "$%s*%02X\r\n", payload, STM32UARTBridge::calcChecksum(payload));
    for (size_t i = 0; line[i]; i++) to_esp.push_back((uint8_t)line[i]);
    STM32UARTBridge::process();
    CHECK(EthFrames::stats().bad == 1 && s_net_got.size() == got);

    EthFrames::setHandler(nullptr);
    printf("Ethernet frames cross the UART both ways: 14 to 1514 bytes, bad ones refused, probe answered\n");
}

static void EthernetFrames()
{
    s_mute = false;
    stm_eth_hooks(1);
    uint8_t state = 99;
    char ip[16] = "";
    stm_send_stat();
    STM32UARTBridge::process();
    CHECK(STM32UARTBridge::ethernetLive(state, ip) && state == 3 && strcmp(ip, "192.168.1.77") == 0);

    STM32UARTBridge::EthernetStatus e;
    CHECK(STM32UARTBridge::ethernetGet(e) && e.valid && e.state == 3 && e.link && !e.fallback && e.mode == 0);
    CHECK(strcmp(e.ip, "192.168.1.77") == 0 && strcmp(e.gw, "192.168.1.1") == 0 && strcmp(e.dns, "8.8.8.8") == 0);
    CHECK(strcmp(e.set_ip, "0.0.0.0") == 0 && strcmp(e.mac, "02520A0B0C0D") == 0);

    String reason;
    CHECK(STM32UARTBridge::ethernetSet(1, "192.168.1.60", "255.255.255.0", "192.168.1.1", "", reason));
    unsigned mode; unsigned char sip[4], sgw[4], sdns[4];
    stm_eth_last(&mode, sip, sgw, sdns);
    CHECK(mode == 1 && sip[3] == 60 && sgw[3] == 1 && sdns[0] == 0);             /* an empty DNS box is "none" */
    CHECK(STM32UARTBridge::ethernetGet(e) && e.mode == 1 && strcmp(e.set_ip, "192.168.1.60") == 0);

    CHECK(!STM32UARTBridge::ethernetSet(1, "", "", "", "", reason) && reason == "address is not usable");
    CHECK(!STM32UARTBridge::ethernetSet(1, "999.1.1.1", "255.255.255.0", "192.168.1.1", "", reason) && reason == "bad frame");

    /* an STM32 without Ethernet code: the page gets a clean "no answer", not a hang */
    stm_eth_hooks(0);
    CHECK(!STM32UARTBridge::ethernetGet(e));
    CHECK(!STM32UARTBridge::ethernetSet(0, "", "", "", "", reason));
    printf("Ethernet frames: status in the heartbeat answer, read and write of the setting\n");
}

int main()
{
    Decisions();
    Blobs();
    Migration();
    stm_boot();
    STM32UARTBridge::init();
    STM32UARTBridge::setOnSnapshotReceived(onSnapshot);

    static ModbusSystemConfig cfg;
    Full(cfg, "v%02d_point_%02d");                  /* 12 characters, the longest key */
    String reason;
    CHECK(ModbusConfigManager::validate(cfg, reason));
    CHECK(ModbusConfigManager::save(cfg));
    CHECK(STM32UARTBridge::sendModbusConfig(cfg));
    CHECK(stm_applied() == 1 && stm_devices() == 16 && stm_points() == 256);
    CHECK(stm_revision() == cfg.revision);
    printf("16 devices / 256 points sent to the STM32 ok\n");

    /* one device or point too many is refused */
    {
        static ModbusDeviceDraft draft;
        ModbusConfigManager::applyTemplate(draft, "custom");
        static ModbusSystemConfig more;
        more = cfg;
        draft.device.point_count = 17;
        CHECK(!ModbusConfigManager::putDevice(more, 15, draft));
    }

    stm_eeprom_roundtrip();
    printf("EEPROM save/restore ok\n");

    bytes_to_esp = 0;
    unsigned values = stm_record(1234);
    STM32UARTBridge::process();
    CHECK(values == 256 && s_got_count == 1 && s_got.seq == 1234);
    CheckRecord(cfg, s_got.modbus);
    printf("record with %u values ok: %lu bytes on the wire (%.2f s at 460800), MQTT JSON %u bytes\n",
           values, bytes_to_esp, bytes_to_esp * 10.0 / 460800.0, (unsigned)PayloadBytes(s_got));
    CHECK(PayloadBytes(s_got) < 16000);

    /* a lost line: the record is refused and the STM32 is told */
    s_lines = 0;
    drop_line = 100;
    stm_record(1235);
    STM32UARTBridge::process();
    pump();
    uint32_t seq = 0;
    CHECK(s_got_count == 1 && stm_acked(&seq) == 0 && seq == 1235);
    drop_line = -1;
    printf("incomplete record refused ok\n");

    /* live view for the web page */
    STM32UARTBridge::requestLive();
    pump();
    STM32UARTBridge::process();
    delay(5);
    const GenericTable *live = STM32UARTBridge::getLiveDevices();
    CHECK(live != nullptr);
    CheckRecord(cfg, *live);
    printf("live view ok\n");

    delay(3000);
    Inputs(cfg);
    delay(3000);
    InputsOnly(cfg);
    delay(3000);
    Replacement();
    delay(3000);
    FirstUseAndUpgrade();
    NetFrames();
    EthernetFrames();
    LinkReport();
    return 0;
}
