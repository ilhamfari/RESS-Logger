#include "net_link.h"

#include <Arduino.h>

#include "config.h"
#include "ec200.h"
#include "eth_netif.h"
#include "gateway_wifi.h"
#include "restore.h"

namespace NetLink {
namespace {

constexpr uint32_t FAIL_MS = 5UL * 60UL * 1000UL;      // MQTT cannot connect for this long: the link has no internet
constexpr uint32_t HOLD_BASE_MS = 10UL * 60UL * 1000UL;
constexpr uint32_t HOLD_MAX_MS = 60UL * 60UL * 1000UL;
constexpr uint32_t GOOD_MS = 2UL * 60UL * 1000UL;      // connected this long over Ethernet: forget the earlier failures

Via s_cur = Via::NONE;
uint32_t s_since = 0;          // when MQTT was last connected, or when this link started
uint32_t s_good_since = 0;     // 0 = not connected
uint8_t s_fails = 0;
uint32_t s_generation = 0;

}  // namespace

Via via() {
    // Ethernet has the higher route priority (120 against 100), so lwIP sends through it while it is up.
    if (EthNet::usable()) return Via::ETHERNET;
    if (GatewayWiFi::isConnected()) return Via::WIFI;
    return Via::NONE;
}

bool online() { return via() != Via::NONE; }

const char *viaName(Via v) {
    switch (v) {
    case Via::ETHERNET: return "Ethernet";
    case Via::WIFI: return "Wi-Fi";
    default: return "none";
    }
}

const char *viaName() { return viaName(via()); }

uint32_t generation() { return s_generation; }

void report(bool mqtt_connected) {
    const uint32_t now = millis();
    const Via v = via();
    if (v != s_cur) {
        s_cur = v;
        s_since = now;
        s_good_since = 0;
        ++s_generation;
    }
    if (v == Via::NONE) return;
    if (mqtt_connected) {
        s_since = now;
        if (s_good_since == 0) s_good_since = now | 1U;
        else if (v == Via::ETHERNET && s_fails != 0 && now - s_good_since >= GOOD_MS) s_fails = 0;
        return;
    }
    s_good_since = 0;
    // Ethernet with no internet behind it, and Wi-Fi works: use Wi-Fi for a while.
    if (v == Via::ETHERNET && GatewayWiFi::isConnected() && now - s_since >= FAIL_MS) {
        uint32_t hold = HOLD_BASE_MS << (s_fails < 3 ? s_fails : 3);
        if (hold > HOLD_MAX_MS) hold = HOLD_MAX_MS;
        Serial.printf("[LINK] MQTT could not connect over Ethernet for %lu min: no internet through the cable. Wi-Fi is used; Ethernet is tried again in %lu min\r\n",
                      (unsigned long)(FAIL_MS / 60000UL), (unsigned long)(hold / 60000UL));
        EthNet::holdOff(hold, 2);
        if (s_fails < 6) ++s_fails;
        s_since = now;
    }
}

bool lteEnabled(const SystemConfig &cfg) { return cfg.link_mode != LINK_WIFI_ONLY; }

bool lteFirst(const SystemConfig &cfg) { return cfg.link_mode == LINK_LTE_THEN_WIFI; }

bool setLteFirst(SystemConfig &cfg, bool first) {
    if (!lteEnabled(cfg)) return false;
    const uint8_t mode = first ? LINK_LTE_THEN_WIFI : LINK_WIFI_THEN_LTE;
    if (cfg.link_mode == mode) return true;
    cfg.link_mode = mode;
    ++cfg.revision;                       // newer than the backup in the STM32
    const bool stored = NVSConfigManager::saveConfig(cfg);
    Restore::settingsChanged();
    return stored;
}

bool switchLte(SystemConfig &cfg, bool on) {
    if (lteEnabled(cfg) == on) return true;
    cfg.link_mode = on ? LINK_WIFI_THEN_LTE : LINK_WIFI_ONLY;
    ++cfg.revision;                       // newer than the backup in the STM32
    const bool stored = NVSConfigManager::saveConfig(cfg);
    Restore::settingsChanged();
    EC200::setLinkMode(cfg.link_mode);    // may take a moment when the module is switched off
    return stored;
}

}  // namespace NetLink
