/* The ESP32 side plus the checks. Both chips are joined byte for byte. */
#include <deque>
#include <Arduino.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include "modbus_config.h"
#include "stm32_uart.h"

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
}

FakeConsole Serial;
FakeLink Serial1;
FakeFS LittleFS;

static std::deque<uint8_t> to_esp, to_stm;
static uint32_t s_ms = 1000;
static unsigned long bytes_to_esp;
static int drop_line = -1;                 /* lose the n-th line from the STM32 */
static std::string s_line;
static int s_lines;

extern "C" void link_to_esp(const uint8_t *d, size_t n)
{
    bytes_to_esp += n;
    for (size_t i = 0; i < n; i++)
    {
        s_line += (char)d[i];
        if (d[i] != '\n') continue;
        if (s_lines++ != drop_line) for (char c : s_line) to_esp.push_back((uint8_t)c);
        s_line.clear();
    }
}
static void pump() { while (!to_stm.empty()) { uint8_t b = to_stm.front(); to_stm.pop_front(); stm_feed(b); } }
uint32_t millis() { return s_ms; }
void delay(uint32_t ms) { s_ms += ms; pump(); }
int FakeLink::available() { return (int)to_esp.size(); }
int FakeLink::read() { uint8_t b = to_esp.front(); to_esp.pop_front(); return b; }
size_t FakeLink::write(const uint8_t *d, size_t n) { for (size_t i = 0; i < n; i++) to_stm.push_back(d[i]); return n; }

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

int main()
{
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
    return 0;
}
