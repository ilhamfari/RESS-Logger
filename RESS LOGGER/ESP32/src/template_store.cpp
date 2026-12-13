#include "template_store.h"
#include "modbus_config.h"
#include <ArduinoJson.h>
#include <LittleFS.h>

static const char *const FOLDER = "/tpl";
static const char *const TEMP_FILE = "/tpl/new.tmp";

static bool ready() {
    static bool ok = false;
    if (!ok && LittleFS.begin(true)) {
        if (!LittleFS.exists(FOLDER)) LittleFS.mkdir(FOLDER);
        ok = true;
    }
    return ok;
}

static String pathOf(uint8_t id) {
    return String(FOLDER) + "/" + String(id) + ".json";
}

/* One bit for each template file present. */
static uint32_t usedIds() {
    uint32_t mask = 0;
    if (!ready()) return mask;
    File folder = LittleFS.open(FOLDER);
    if (!folder) return mask;
    for (File file = folder.openNextFile(); file; file = folder.openNextFile()) {
        char *end = nullptr;
        const char *name = file.name();
        const unsigned long id = strtoul(name, &end, 10);
        if (end != name && strcmp(end, ".json") == 0 && id < TEMPLATE_SLOTS) mask |= 1UL << id;
    }
    return mask;
}

static String nameOf(uint8_t id) {
    File file = LittleFS.open(pathOf(id), "r");
    if (!file) return String();
    JsonDocument filter, doc;
    filter["name"] = true;
    if (deserializeJson(doc, file, DeserializationOption::Filter(filter))) return String();
    return String(doc["name"] | "");
}

String TemplateStore::list() {
    JsonDocument doc;
    doc["max"] = TEMPLATE_SLOTS;
    JsonArray items = doc["list"].to<JsonArray>();
    const uint32_t mask = usedIds();
    for (uint8_t id = 0; id < TEMPLATE_SLOTS; ++id) {
        if ((mask & (1UL << id)) == 0) continue;
        const String name = nameOf(id);
        JsonObject item = items.add<JsonObject>();
        item["id"] = id;
        item["name"] = name.length() > 0 ? name : String("(damaged file)");
    }
    String out;
    serializeJson(doc, out);
    return out;
}

File TemplateStore::open(long id) {
    if (id < 0 || id >= TEMPLATE_SLOTS || (usedIds() & (1UL << id)) == 0) return File();
    return LittleFS.open(pathOf(static_cast<uint8_t>(id)), "r");
}

const char *TemplateStore::save(const String &body, uint8_t &id) {
    if (body.length() == 0 || body.length() > TEMPLATE_MAX_BYTES) return "The template is empty or too large";
    JsonDocument doc;
    if (deserializeJson(doc, body)) return "Not a JSON file";
    const char *name = doc["name"] | "";
    const size_t points = doc["points"].as<JsonArrayConst>().size();
    if (strcmp(doc["type"] | "", "ress-modbus-template") != 0 || (doc["version"] | 0) != 1 ||
        name[0] == '\0' || points == 0 || points > MODBUS_MAX_POINTS) {
        return "Not a RESS template file";
    }
    if (!ready()) return "Storage is not available";

    const uint32_t mask = usedIds();
    int slot = -1, free_slot = -1;
    for (uint8_t i = 0; i < TEMPLATE_SLOTS; ++i) {
        if ((mask & (1UL << i)) == 0) {
            if (free_slot < 0) free_slot = i;
        } else if (nameOf(i) == name) {
            slot = i;
            break;
        }
    }
    if (slot < 0) slot = free_slot;
    if (slot < 0) return "The template list is full (16). Delete one first";
    id = static_cast<uint8_t>(slot);

    /* Write beside the old file, then swap: a power cut keeps the old one. */
    File file = LittleFS.open(TEMP_FILE, "w");
    if (!file) return "Could not store the template";
    const size_t written = file.print(body);
    file.close();
    if (written != body.length() || !LittleFS.rename(TEMP_FILE, pathOf(id))) {
        LittleFS.remove(TEMP_FILE);
        return "Could not store the template";
    }
    return nullptr;
}

bool TemplateStore::remove(long id) {
    if (id < 0 || id >= TEMPLATE_SLOTS || (usedIds() & (1UL << id)) == 0) return false;
    return LittleFS.remove(pathOf(static_cast<uint8_t>(id)));
}
