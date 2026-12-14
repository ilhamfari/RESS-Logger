// Tests template_store.cpp and prints the built-in templates for the page test.
#include "Arduino.h"
#include "LittleFS.h"
#include <ArduinoJson.h>
#include "modbus_config.h"
#include "template_store.h"
#include <cassert>

static String make(const char *name, int points, const char *extra = "x") {
    String s("{\"type\":\"ress-modbus-template\",\"version\":1,\"name\":\"");
    s.s += name; s.s += "\",\"tag\":\""; s.s += extra; s.s += "\",\"points\":[";
    for (int i = 0; i < points; ++i) s.s += i ? ",{}" : "{}";
    s.s += "]}";
    return s;
}
static std::string readAll(File f) { std::string r; for (int c = f.read(); c >= 0; c = f.read()) r += (char)c; return r; }

static void storeTests() {
    uint8_t id = 99;
    assert(TemplateStore::list() == "{\"max\":16,\"list\":[]}");
    assert(!TemplateStore::open(0) && !TemplateStore::open(-1) && !TemplateStore::open(16) && !TemplateStore::remove(0));

    assert(TemplateStore::save(make("Meter A", 3), id) == nullptr && id == 0);
    assert(TemplateStore::save(make("Meter B", 64), id) == nullptr && id == 1);
    assert(TemplateStore::list() == "{\"max\":16,\"list\":[{\"id\":0,\"name\":\"Meter A\"},{\"id\":1,\"name\":\"Meter B\"}]}");
    assert(readAll(TemplateStore::open(1)) == make("Meter B", 64).s);
    // same name replaces
    assert(TemplateStore::save(make("Meter A", 4, "new"), id) == nullptr && id == 0);
    assert(readAll(TemplateStore::open(0)) == make("Meter A", 4, "new").s);
    // refused files leave the list alone
    assert(TemplateStore::save(String(""), id) != nullptr);
    assert(TemplateStore::save(String("not json"), id) != nullptr);
    assert(TemplateStore::save(String("{\"type\":\"other\",\"version\":1,\"name\":\"n\",\"points\":[{}]}"), id) != nullptr);
    assert(TemplateStore::save(make("", 1), id) != nullptr);
    assert(TemplateStore::save(make("None", 0), id) != nullptr);
    assert(TemplateStore::save(make("Big", 65), id) != nullptr);
    std::string huge = make("Huge", 1).s + std::string(TEMPLATE_MAX_BYTES, ' ');
    assert(TemplateStore::save(String(huge.c_str()), id) != nullptr);
    // a failed write keeps the old file and leaves no temporary file
    disk.fail_writes = true;
    assert(TemplateStore::save(make("Meter A", 9), id) != nullptr);
    disk.fail_writes = false;
    assert(readAll(TemplateStore::open(0)) == make("Meter A", 4, "new").s && !disk.files.count("/tpl/new.tmp"));
    // delete frees the slot; 16 is the limit
    assert(TemplateStore::remove(0) && !TemplateStore::open(0));
    assert(TemplateStore::save(make("Meter C", 1), id) == nullptr && id == 0);
    for (int i = 2; i < 16; ++i) assert(TemplateStore::save(make(("T" + std::to_string(i)).c_str(), 1), id) == nullptr && id == i);
    assert(TemplateStore::save(make("One too many", 1), id) != nullptr);
    assert(TemplateStore::save(make("T5", 2), id) == nullptr && id == 5);   // replacing still works when full
    disk.files["/tpl/3.json"] = "rubbish";
    assert(TemplateStore::list().s.find("{\"id\":3,\"name\":\"(damaged file)\"}") != std::string::npos);
    assert(TemplateStore::remove(3));
}

static void dump(const char *name) {
    static ModbusDeviceDraft d;
    assert(ModbusConfigManager::applyTemplate(d, name));
    const ModbusDeviceConfig &c = d.device;
    JsonDocument doc;
    doc["en"] = c.enabled ? 1 : 0; doc["tpl"] = c.template_name; doc["name"] = c.display_name; doc["key"] = c.device_key;
    doc["slave"] = c.slave_id; doc["ch"] = c.channel; doc["baud"] = c.baud_rate; doc["fmt"] = c.serial_format;
    doc["poll"] = c.poll_interval_ms; doc["retry"] = c.offline_retry_ms;
    JsonArray pts = doc["pts"].to<JsonArray>();
    for (int i = 0; i < c.point_count; ++i) {
        const ModbusPointConfig &p = d.points[i];
        JsonArray a = pts.add<JsonArray>();
        a.add(p.enabled ? 1 : 0); a.add(p.publish ? 1 : 0); a.add(p.key); a.add(p.label); a.add(p.unit);
        a.add(p.function_code); a.add(p.address); a.add(p.register_count); a.add((uint8_t)p.data_type);
        a.add(p.scale); a.add(p.offset); a.add(p.decimals); a.add((uint8_t)p.transform);
        a.add(p.auxiliary_address); a.add(p.transform_parameter); a.add(p.source_a); a.add(p.source_b); a.add(p.source_c);
    }
    String out;
    serializeJson(doc, out);
    printf("\"%s\":%s,\n", name, out.c_str());
}

int main() {
    storeTests();
    printf("{");
    for (const char *n : {"goodwe", "larkin", "sungrow", "custom"}) dump(n);
    printf("\"types\":[");
    for (int i = 0; i < (int)ModbusDataType::COUNT; ++i) printf("%s\"%s\"", i ? "," : "", ModbusConfigManager::dataTypeName((ModbusDataType)i));
    printf("],\"calc\":[");
    for (int i = 0; i <= (int)ModbusTransform::LARKIN_SIGNED; ++i) printf("%s\"%s\"", i ? "," : "", ModbusConfigManager::transformName((ModbusTransform)i));
    printf("]}\n");
    fprintf(stderr, "template storage checks ok\n");
}
