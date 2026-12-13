#pragma once

#include <Arduino.h>
#include <FS.h>

/* Device templates uploaded on the web page, one JSON file each in LittleFS.
 * The browser checks and converts them; the gateway only keeps them. */
constexpr uint8_t TEMPLATE_SLOTS = 16;
constexpr size_t TEMPLATE_MAX_BYTES = 32768;

class TemplateStore {
public:
    static String list();                  // {"max":16,"list":[{"id":0,"name":"..."}]}
    static File open(long id);             // false if there is no such template
    // Replaces a template with the same name. Returns nullptr, or why not.
    static const char *save(const String &body, uint8_t &id);
    static bool remove(long id);
};
