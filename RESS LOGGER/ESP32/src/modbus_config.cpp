#include "modbus_config.h"
#include <Preferences.h>
#include <LittleFS.h>

namespace {
constexpr uint32_t STORAGE_MAGIC = 0x4D424332UL; // MBC2
constexpr uint16_t STORAGE_VERSION = 4;   // 4: 16 devices sharing a point pool

struct StoredConfig {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    ModbusSystemConfig config;
    uint32_t checksum;
};

/* Version 3 (three devices, points inside each), read once to convert it. */
constexpr uint8_t OLD_SLOTS = 3;
constexpr uint8_t OLD_POINTS = 48;
struct OldDevice {
    bool enabled;
    char template_name[20];
    char display_name[25];
    char device_key[MODBUS_KEY_LENGTH];
    uint8_t slave_id;
    uint8_t channel;
    uint32_t baud_rate;
    uint8_t serial_format;
    uint32_t poll_interval_ms;
    uint32_t offline_retry_ms;
    uint8_t point_count;
    ModbusPointConfig points[OLD_POINTS];
};
struct OldStored {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    struct {
        uint32_t revision;
        OldDevice devices[OLD_SLOTS];
    } config;
    uint32_t checksum;
};

/* ModbusSystemConfig is roughly 20 KB.  Keeping StoredConfig as a local object
 * overflowed Arduino's 8 KB loopTask stack as soon as Preferences::begin()
 * used additional stack for logging.  load() and save() run synchronously on
 * loopTask, so one shared zeroed scratch buffer is sufficient and safe. */
static StoredConfig s_stored_scratch;
/* A template or one device on its way into the table. */
static ModbusDeviceDraft s_draft;

uint32_t checksumBytes(const uint8_t *data, size_t size) {
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 16777619UL;
    return h;
}

void clearDevice(ModbusDeviceConfig &d) {
    memset(&d, 0, sizeof(d));
    d.baud_rate = 9600;
    d.poll_interval_ms = 5000;
    d.offline_retry_ms = 15000;
    d.slave_id = 1;
}

void addPoint(ModbusDeviceDraft &t, const char *key, const char *label, const char *unit,
              uint8_t fc, uint16_t address, uint8_t regs, ModbusDataType type,
              float scale, uint8_t decimals, ModbusTransform transform = ModbusTransform::LINEAR,
              uint16_t aux = 0, int8_t param = 0, int8_t a = -1, int8_t b = -1, int8_t c = -1) {
    if (t.device.point_count >= MODBUS_MAX_POINTS) return;
    ModbusPointConfig &p = t.points[t.device.point_count++];
    memset(&p, 0, sizeof(p));
    p.enabled = true;
    p.publish = true;
    strlcpy(p.key, key, sizeof(p.key));
    strlcpy(p.label, label, sizeof(p.label));
    strlcpy(p.unit, unit, sizeof(p.unit));
    p.function_code = fc;
    p.address = address;
    p.register_count = regs;
    p.data_type = type;
    p.scale = scale;
    p.offset = 0.0f;
    p.decimals = decimals;
    p.transform = transform;
    p.auxiliary_address = aux;
    p.transform_parameter = param;
    p.source_a = a;
    p.source_b = b;
    p.source_c = c;
}

void clearDraft(ModbusDeviceDraft &t) {
    memset(&t, 0, sizeof(t));
    clearDevice(t.device);
}

void makeGoodWe(ModbusDeviceDraft &t) {
    clearDraft(t);
    ModbusDeviceConfig &d = t.device;
    d.enabled = true;
    strlcpy(d.template_name, "goodwe", sizeof(d.template_name));
    strlcpy(d.display_name, "GoodWe GW10KT-DT", sizeof(d.display_name));
    strlcpy(d.device_key, "inv_gw", sizeof(d.device_key));
    d.slave_id = 247;
    d.serial_format = 1; // 8N2
    d.poll_interval_ms = 5000;
    d.offline_retry_ms = 15000;

    addPoint(t,"serial","Device serial","",3,512,8,ModbusDataType::ASCII,1,0);
    addPoint(t,"model","Device model","",3,528,5,ModbusDataType::ASCII,1,0);
    addPoint(t,"err_code","Error code","",3,544,2,ModbusDataType::U32_BE,1,0);
    addPoint(t,"run_hours","Operating hours","h",3,548,2,ModbusDataType::U32_BE,1,0);
    addPoint(t,"inv_status","Inverter status","",3,564,1,ModbusDataType::U16,1,0,ModbusTransform::GOODWE_STATUS);
    addPoint(t,"grid_status","Grid status","",3,564,1,ModbusDataType::U16,1,0,ModbusTransform::GOODWE_GRID);
    addPoint(t,"t_int","Internal temperature","C",3,565,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"mppt1_v","MPPT 1 voltage","V",3,550,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"mppt1_i","MPPT 1 current","A",3,552,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"mppt1_p","MPPT 1 power","W",0,0,0,ModbusDataType::U16,1,1,ModbusTransform::MULTIPLY,0,0,7,8);
    addPoint(t,"mppt2_v","MPPT 2 voltage","V",3,551,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"mppt2_i","MPPT 2 current","A",3,553,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"mppt2_p","MPPT 2 power","W",0,0,0,ModbusDataType::U16,1,1,ModbusTransform::MULTIPLY,0,0,10,11);
    addPoint(t,"pv_p","PV power total","W",0,0,0,ModbusDataType::U16,1,1,ModbusTransform::ADD,0,0,9,12);
    addPoint(t,"inv_p_out","AC active power","W",3,563,1,ModbusDataType::U16,1,0);
    addPoint(t,"pf","Power factor","",3,886,1,ModbusDataType::U16,0.001f,3);
    addPoint(t,"v_a","Phase A voltage","V",3,554,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"v_b","Phase B voltage","V",3,555,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"v_c","Phase C voltage","V",3,556,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"i_a","Phase A current","A",3,557,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"i_b","Phase B current","A",3,558,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"i_c","Phase C current","A",3,559,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"f_a","Phase A frequency","Hz",3,560,1,ModbusDataType::U16,0.01f,2);
    addPoint(t,"f_b","Phase B frequency","Hz",3,561,1,ModbusDataType::U16,0.01f,2);
    addPoint(t,"f_c","Phase C frequency","Hz",3,562,1,ModbusDataType::U16,0.01f,2);
    addPoint(t,"f","Grid frequency","Hz",0,0,0,ModbusDataType::U16,1,2,ModbusTransform::AVERAGE3,0,0,22,23,24);
    addPoint(t,"v_ab","Line AB voltage","V",3,30115,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"v_bc","Line BC voltage","V",3,30116,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"v_ca","Line CA voltage","V",3,30117,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"pv_e","PV energy total","kWh",3,546,2,ModbusDataType::U32_BE,0.1f,1);
    addPoint(t,"e_today","Energy today","kWh",3,566,1,ModbusDataType::U16,0.1f,1);
}

void makeLarkin(ModbusDeviceDraft &t) {
    clearDraft(t);
    ModbusDeviceConfig &d = t.device;
    d.enabled = true;
    strlcpy(d.template_name, "larkin", sizeof(d.template_name));
    strlcpy(d.display_name, "Larkin power meter", sizeof(d.display_name));
    strlcpy(d.device_key, "meter_lk", sizeof(d.device_key));
    d.slave_id = 1;
    d.serial_format = 2; // 8E1
    d.poll_interval_ms = 1000;
    d.offline_retry_ms = 5000;

    const uint16_t dptdct=0x23, dpqsign=0x24;
    addPoint(t,"v_a","Phase A voltage","V",3,0x25,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dptdct,8);
    addPoint(t,"v_b","Phase B voltage","V",3,0x26,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dptdct,8);
    addPoint(t,"v_c","Phase C voltage","V",3,0x27,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dptdct,8);
    addPoint(t,"v_ab","Line AB voltage","V",3,0x28,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dptdct,8);
    addPoint(t,"v_bc","Line BC voltage","V",3,0x29,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dptdct,8);
    addPoint(t,"v_ca","Line CA voltage","V",3,0x2A,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dptdct,8);
    addPoint(t,"i_a","Phase A current","A",3,0x2B,1,ModbusDataType::S16,1,3,ModbusTransform::LARKIN_UNSIGNED,dptdct,0);
    addPoint(t,"i_b","Phase B current","A",3,0x2C,1,ModbusDataType::S16,1,3,ModbusTransform::LARKIN_UNSIGNED,dptdct,0);
    addPoint(t,"i_c","Phase C current","A",3,0x2D,1,ModbusDataType::S16,1,3,ModbusTransform::LARKIN_UNSIGNED,dptdct,0);
    const char *pk[]={"p_a","p_b","p_c","p"};
    const char *pl[]={"Phase A active power","Phase B active power","Phase C active power","Total active power"};
    for(int i=0;i<4;i++) addPoint(t,pk[i],pl[i],"W",3,(uint16_t)(0x2E + i),1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_SIGNED,dpqsign,(int8_t)i);
    const char *qk[]={"q_a","q_b","q_c","q"};
    const char *ql[]={"Phase A reactive power","Phase B reactive power","Phase C reactive power","Total reactive power"};
    for(int i=0;i<4;i++) addPoint(t,qk[i],ql[i],"var",3,(uint16_t)(0x32 + i),1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_SIGNED,dpqsign,(int8_t)(i+4));
    addPoint(t,"s_a","Phase A apparent power","VA",3,0x3A,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dpqsign,8);
    addPoint(t,"s_b","Phase B apparent power","VA",3,0x3B,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dpqsign,8);
    addPoint(t,"s_c","Phase C apparent power","VA",3,0x3C,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dpqsign,8);
    addPoint(t,"s","Total apparent power","VA",3,0x3D,1,ModbusDataType::S16,1,1,ModbusTransform::LARKIN_UNSIGNED,dpqsign,8);
    addPoint(t,"pf_a","Phase A power factor","",3,0x36,1,ModbusDataType::S16,0.001f,3);
    addPoint(t,"pf_b","Phase B power factor","",3,0x37,1,ModbusDataType::S16,0.001f,3);
    addPoint(t,"pf_c","Phase C power factor","",3,0x38,1,ModbusDataType::S16,0.001f,3);
    addPoint(t,"pf","Average power factor","",3,0x39,1,ModbusDataType::S16,0.001f,3);
    addPoint(t,"f","Grid frequency","Hz",3,0x3E,1,ModbusDataType::S16,0.01f,2);
}

void makeSungrow(ModbusDeviceDraft &t) {
    clearDraft(t);
    ModbusDeviceConfig &d = t.device;
    d.enabled = true;
    strlcpy(d.template_name, "sungrow", sizeof(d.template_name));
    strlcpy(d.display_name, "Sungrow inverter", sizeof(d.display_name));
    strlcpy(d.device_key, "inv_sg", sizeof(d.device_key));
    d.slave_id = 3;
    d.serial_format = 0;
    d.poll_interval_ms = 5000;
    d.offline_retry_ms = 15000;
    addPoint(t,"pv_e","PV energy total","kWh",4,0x138B,2,ModbusDataType::U32_LE,0.1f,1);
    addPoint(t,"t_int","Internal temperature","C",4,0x138F,1,ModbusDataType::S16,0.1f,1);
    addPoint(t,"mppt1_v","PV voltage","V",4,0x1392,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"mppt1_i","PV current","A",4,0x1393,1,ModbusDataType::U16,0.1f,1);
    addPoint(t,"pv_p","PV power","W",4,0x1398,2,ModbusDataType::U32_LE,1,0);
    addPoint(t,"inv_status","Inverter status","",4,0x32C7,1,ModbusDataType::U16,1,0);
    addPoint(t,"load_p","Load power","W",4,0x32D0,2,ModbusDataType::S32_LE,1,0);
    addPoint(t,"inv_p_out","Output power","W",4,0x32EA,2,ModbusDataType::S32_LE,1,0);
}

bool keyValid(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n >= MODBUS_KEY_LENGTH || s[0] < 'a' || s[0] > 'z') return false;
    for (size_t i=1;i<n;i++) if (!((s[i]>='a'&&s[i]<='z')||(s[i]>='0'&&s[i]<='9')||s[i]=='_')) return false;
    return true;
}
} // namespace

/* The table is about 20 KB, too large to rewrite inside the 20 KB NVS
 * partition, so it lives in a file on the LittleFS partition (3.4 MB).
 * The version 3 file is left as it was, so older firmware still finds it. */
static const char *const CONFIG_FILE = "/modbus4.bin";
static const char *const TEMP_FILE = "/modbus4.tmp";
static const char *const OLD_FILE = "/modbus.bin";

static bool mountStorage() {
    static bool mounted = false;
    if (!mounted) mounted = LittleFS.begin(true);   /* format on first use */
    return mounted;
}

/* Frees the space the old NVS copy occupied; settings share that partition. */
static void releaseOldNvsCopy() {
    Preferences prefs;
    if (prefs.begin("ress_modbus", false)) {
        prefs.clear();
        prefs.end();
    }
}

static bool readStored() {
    if (!mountStorage() || !LittleFS.exists(CONFIG_FILE)) return false;
    File file = LittleFS.open(CONFIG_FILE, "r");
    if (!file) return false;
    memset(&s_stored_scratch, 0, sizeof(s_stored_scratch));
    size_t n = file.read(reinterpret_cast<uint8_t *>(&s_stored_scratch), sizeof(s_stored_scratch));
    file.close();
    return n == sizeof(s_stored_scratch) && s_stored_scratch.magic == STORAGE_MAGIC &&
           s_stored_scratch.version == STORAGE_VERSION &&
           s_stored_scratch.size == sizeof(s_stored_scratch) &&
           s_stored_scratch.checksum ==
               checksumBytes(reinterpret_cast<const uint8_t *>(&s_stored_scratch.config),
                             sizeof(s_stored_scratch.config));
}

/* Converts the version 3 file (three devices) into the current table. */
static bool readOld(ModbusSystemConfig &cfg) {
    if (!mountStorage() || !LittleFS.exists(OLD_FILE)) return false;
    OldStored *old = static_cast<OldStored *>(malloc(sizeof(OldStored)));
    if (old == nullptr) return false;
    File file = LittleFS.open(OLD_FILE, "r");
    bool ok = file && file.read(reinterpret_cast<uint8_t *>(old), sizeof(*old)) == sizeof(*old);
    if (file) file.close();
    ok = ok && old->magic == STORAGE_MAGIC && old->version == 3 && old->size == sizeof(*old) &&
         old->checksum == checksumBytes(reinterpret_cast<const uint8_t *>(&old->config),
                                        sizeof(old->config));
    if (ok) {
        ModbusConfigManager::resetDefaults(cfg);
        memset(cfg.points, 0, sizeof(cfg.points));
        cfg.revision = old->config.revision;
        for (uint8_t slot = 0; ok && slot < OLD_SLOTS; ++slot) {
            const OldDevice &from = old->config.devices[slot];
            clearDraft(s_draft);
            ModbusDeviceConfig &d = s_draft.device;
            d.enabled = from.enabled;
            memcpy(d.template_name, from.template_name, sizeof(d.template_name));
            memcpy(d.display_name, from.display_name, sizeof(d.display_name));
            memcpy(d.device_key, from.device_key, sizeof(d.device_key));
            d.slave_id = from.slave_id;
            d.channel = from.channel;
            d.baud_rate = from.baud_rate;
            d.serial_format = from.serial_format;
            d.poll_interval_ms = from.poll_interval_ms;
            d.offline_retry_ms = from.offline_retry_ms;
            d.point_count = from.point_count <= OLD_POINTS ? from.point_count : OLD_POINTS;
            memcpy(s_draft.points, from.points, d.point_count * sizeof(ModbusPointConfig));
            ok = ModbusConfigManager::putDevice(cfg, slot, s_draft);
        }
    }
    free(old);
    return ok;
}

static bool s_loaded_default = false;

bool ModbusConfigManager::lastLoadWasDefault() { return s_loaded_default; }

bool ModbusConfigManager::load(ModbusSystemConfig &cfg) {
    releaseOldNvsCopy();
    String reason;
    s_loaded_default = false;
    if (readStored()) {
        cfg = s_stored_scratch.config;
        if (validate(cfg, reason)) return true;
        Serial.printf("[MODBUS-CFG] Stored config rejected: %s\r\n", reason.c_str());
    } else if (readOld(cfg)) {
        if (validate(cfg, reason)) {
            Serial.println("[MODBUS-CFG] Setup of the previous firmware converted");
            return save(cfg);
        }
        Serial.printf("[MODBUS-CFG] Old config rejected: %s\r\n", reason.c_str());
    }
    Serial.println("[MODBUS-CFG] Using default configuration");
    s_loaded_default = true;
    resetDefaults(cfg);
    return save(cfg);
}

bool ModbusConfigManager::save(ModbusSystemConfig &cfg) {
    String reason;
    if (!validate(cfg, reason)) {
        Serial.printf("[MODBUS-CFG] Save rejected: %s\r\n", reason.c_str());
        return false;
    }
    if (!mountStorage()) {
        Serial.println("[MODBUS-CFG] LittleFS is not available");
        return false;
    }
    if (++cfg.revision == 0) cfg.revision = 1;
    memset(&s_stored_scratch, 0, sizeof(s_stored_scratch));
    s_stored_scratch.magic = STORAGE_MAGIC;
    s_stored_scratch.version = STORAGE_VERSION;
    s_stored_scratch.size = sizeof(s_stored_scratch);
    s_stored_scratch.config = cfg;
    s_stored_scratch.checksum = checksumBytes(
        reinterpret_cast<const uint8_t *>(&s_stored_scratch.config),
        sizeof(s_stored_scratch.config));

    /* Write beside the old file, then swap: a power cut keeps the old one. */
    File file = LittleFS.open(TEMP_FILE, "w");
    if (!file) return false;
    size_t n = file.write(reinterpret_cast<const uint8_t *>(&s_stored_scratch), sizeof(s_stored_scratch));
    file.close();
    if (n != sizeof(s_stored_scratch) || !LittleFS.rename(TEMP_FILE, CONFIG_FILE)) {
        Serial.println("[MODBUS-CFG] Could not write configuration file");
        return false;
    }
    return true;
}

bool ModbusConfigManager::putDevice(ModbusSystemConfig &cfg, uint8_t slot,
                                    const ModbusDeviceDraft &draft) {
    if (slot >= MODBUS_DEVICE_SLOTS) return false;
    uint16_t first = 0;
    for (uint8_t i = 0; i < slot; ++i) first += cfg.devices[i].point_count;
    const uint8_t count = draft.device.point_count;
    if (count > MODBUS_MAX_POINTS || first + count > MODBUS_TOTAL_POINTS) return false;
    cfg.devices[slot] = draft.device;
    cfg.devices[slot].first_point = first;
    memcpy(&cfg.points[first], draft.points, count * sizeof(ModbusPointConfig));
    return true;
}

void ModbusConfigManager::resetDefaults(ModbusSystemConfig &cfg) {
    memset(&cfg, 0, sizeof(cfg));
    cfg.revision = 1;
    for (uint8_t slot = 0; slot < MODBUS_DEVICE_SLOTS; ++slot) clearDevice(cfg.devices[slot]);
    makeGoodWe(s_draft);
    putDevice(cfg, 0, s_draft);
    makeLarkin(s_draft);
    putDevice(cfg, 1, s_draft);
    applyTemplate(s_draft, "custom");
    ModbusDeviceConfig &third = s_draft.device;
    third.enabled = false;
    third.channel = 2;                      /* RS485-3 */
    strlcpy(third.display_name, "Device 3", sizeof(third.display_name));
    strlcpy(third.device_key, "dev_3", sizeof(third.device_key));
    putDevice(cfg, 2, s_draft);
}

bool ModbusConfigManager::applyTemplate(ModbusDeviceDraft &draft, const String &name) {
    if (name == "goodwe") makeGoodWe(draft);
    else if (name == "larkin") makeLarkin(draft);
    else if (name == "sungrow") makeSungrow(draft);
    else if (name == "custom") {
        clearDraft(draft);
        ModbusDeviceConfig &device = draft.device;
        strlcpy(device.template_name,"custom",sizeof(device.template_name));
        strlcpy(device.display_name,"Custom device",sizeof(device.display_name));
        strlcpy(device.device_key,"custom",sizeof(device.device_key));
        device.enabled=true;
        addPoint(draft,"point_0","New point","",3,0,1,ModbusDataType::U16,1.0f,0);
    }
    else return false;
    return true;
}

static bool s_inputs_in_use = false;

void ModbusConfigManager::setInputsInUse(bool inUse) { s_inputs_in_use = inUse; }

bool ModbusConfigManager::validate(const ModbusSystemConfig &cfg, String &reason) {
    uint8_t enabledDevices=0;
    for (uint8_t s=0;s<MODBUS_DEVICE_SLOTS;s++) {
        const auto &d=cfg.devices[s];
        if (d.point_count>MODBUS_MAX_POINTS||d.first_point+d.point_count>MODBUS_TOTAL_POINTS) { reason="at most 256 points in total"; return false; }
        if (!d.enabled) continue;
        const ModbusPointConfig *points = &cfg.points[d.first_point];
        enabledDevices++;
        if (!keyValid(d.device_key)) { reason="invalid device key in slot "+String(s+1); return false; }
        if (s_inputs_in_use && strcmp(d.device_key,"io")==0) { reason="the device key \"io\" is used by the board inputs"; return false; }
        if (d.slave_id<1||d.slave_id>247) { reason="slave ID must be 1..247"; return false; }
        if (d.channel>2) { reason="RS485 channel must be 1..3"; return false; }
        if (d.baud_rate<1200||d.baud_rate>115200||d.serial_format>2) { reason="invalid serial settings"; return false; }
        if (d.poll_interval_ms<100||d.point_count==0||d.point_count>MODBUS_MAX_POINTS) { reason="invalid interval or point count"; return false; }
        uint8_t enabledPoints=0;
        for(uint8_t i=0;i<d.point_count;i++) {
            const auto &p=points[i]; if(!p.enabled) continue;
            enabledPoints++;
            if(p.publish&&!keyValid(p.key)){reason="invalid metric key in slot "+String(s+1);return false;}
            if(static_cast<uint8_t>(p.data_type)>=static_cast<uint8_t>(ModbusDataType::COUNT)||
               static_cast<uint8_t>(p.transform)>static_cast<uint8_t>(ModbusTransform::LARKIN_SIGNED)){
                reason="invalid data type or transform";return false;
            }
            if(p.decimals>6){reason="decimals must be 0..6";return false;}
            if(p.data_type==ModbusDataType::BIT&&(p.transform_parameter<0||p.transform_parameter>15)){reason="bit index (param) must be 0..15";return false;}
            bool derived=p.transform==ModbusTransform::MULTIPLY||p.transform==ModbusTransform::ADD||p.transform==ModbusTransform::AVERAGE3;
            if(!derived&&(p.function_code!=3&&p.function_code!=4)){reason="only function 03/04 is allowed";return false;}
            if(!derived&&(p.register_count==0||p.register_count>64)){reason="register count must be 1..64";return false;}
            uint8_t natural=0;
            switch(p.data_type){
            case ModbusDataType::U16: case ModbusDataType::S16:
            case ModbusDataType::U8_HI: case ModbusDataType::U8_LO:
            case ModbusDataType::S8_HI: case ModbusDataType::S8_LO:
            case ModbusDataType::BIT: natural=1; break;
            case ModbusDataType::U32_BE: case ModbusDataType::S32_BE:
            case ModbusDataType::U32_LE: case ModbusDataType::S32_LE:
            case ModbusDataType::FLOAT_ABCD: case ModbusDataType::FLOAT_CDAB:
            case ModbusDataType::U32_BADC: case ModbusDataType::S32_BADC:
            case ModbusDataType::U32_DCBA: case ModbusDataType::S32_DCBA:
            case ModbusDataType::FLOAT_BADC: case ModbusDataType::FLOAT_DCBA: natural=2; break;
            case ModbusDataType::U64: case ModbusDataType::S64: case ModbusDataType::F64: natural=4; break;
            default: break;
            }
            if(!derived&&natural!=0&&p.register_count!=natural){reason="register count does not match data type";return false;}
            if(!derived&&static_cast<uint32_t>(p.address)+p.register_count>65536UL){reason="register range exceeds 65535";return false;}
            if(derived&&(p.source_a<0||p.source_b<0||p.source_a>=d.point_count||p.source_b>=d.point_count||
               (p.transform==ModbusTransform::AVERAGE3&&(p.source_c<0||p.source_c>=d.point_count)))){
                reason="invalid derived-point source";return false;
            }
            for(uint8_t j=0;j<i;j++) if(p.publish&&points[j].enabled&&points[j].publish&&strcmp(p.key,points[j].key)==0){reason="duplicate metric key";return false;}
        }
        if(enabledPoints==0){reason="enabled device has no enabled points";return false;}
    }
    if(enabledDevices<1&&!s_inputs_in_use){reason="enable at least one device or board input";return false;}
    for(uint8_t x=0;x<MODBUS_DEVICE_SLOTS;x++) for(uint8_t y=x+1;y<MODBUS_DEVICE_SLOTS;y++) {
        if(cfg.devices[x].enabled&&cfg.devices[y].enabled&&strcmp(cfg.devices[x].device_key,cfg.devices[y].device_key)==0){reason="device keys must be unique";return false;}
    }
    reason="OK"; return true;
}

const char *ModbusConfigManager::dataTypeName(ModbusDataType t) {
    static const char *n[]={"U16","S16","U32 ABCD","S32 ABCD","U32 CDAB","S32 CDAB","Float ABCD","Float CDAB","ASCII",
        "U32 BADC","S32 BADC","U32 DCBA","S32 DCBA","Float BADC","Float DCBA",
        "U8 high byte","U8 low byte","S8 high byte","S8 low byte","U64","S64","Float64","Bit (param)"};
    return static_cast<uint8_t>(t)<static_cast<uint8_t>(ModbusDataType::COUNT)?n[static_cast<uint8_t>(t)]:"?";
}

const char *ModbusConfigManager::transformName(ModbusTransform t) {
    static const char *n[]={"Linear","GoodWe status","GoodWe grid","Multiply","Add","Average 3","Larkin unsigned","Larkin signed"};
    return static_cast<uint8_t>(t)<8?n[static_cast<uint8_t>(t)]:"?";
}
