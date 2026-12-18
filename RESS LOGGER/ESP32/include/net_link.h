#pragma once

#include <stdint.h>

#include "nvs_config.h"

/* Which link carries the data. The order is fixed: Ethernet, then Wi-Fi (4G later). The first link that
 * is ON and usable wins. Ethernet is always on (it has no switch); Wi-Fi and 4G have a switch each.
 *
 * Automatic failover, no setting: Ethernet counts as usable when it has an address and the gateway
 * answers. If MQTT then cannot connect for 5 minutes while Wi-Fi is connected, the cable has no
 * internet behind it: Ethernet is paused (10 minutes, then 20, 40, 60 if it happens again) and Wi-Fi
 * carries the data. It is tried again after the pause. 4G does not carry data yet (phase 5). */
namespace NetLink {

enum class Via { NONE, ETHERNET, WIFI };

Via via();                  // Ethernet when it is usable (gateway answers), else Wi-Fi when connected
bool online();              // via() != NONE
const char *viaName();      // "Ethernet", "Wi-Fi" or "none"
const char *viaName(Via v);

/* From MQTTManager::process(), every pass: whether MQTT is connected over the current link. Decides the
 * failover above. */
void report(bool mqtt_connected);

/* Counts every change of the link in use. NTP starts again when it changes (a new route, new DNS). */
uint32_t generation();

/* The 4G switch. On: the module is started (link_mode: 0 = off, anything else = on; the old 4-way mode
 * list is gone). Stored like every setting (NVS, revision, backup in the STM32). */
bool lteEnabled(const SystemConfig &cfg);
bool switchLte(SystemConfig &cfg, bool on);

}  // namespace NetLink
