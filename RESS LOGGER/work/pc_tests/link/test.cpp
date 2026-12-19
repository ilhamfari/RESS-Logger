/* The link choice (net_link.cpp) with a fake Ethernet and a fake Wi-Fi: failover and the 4G switch. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "ec200.h"
#include "eth_netif.h"
#include "gateway_wifi.h"
#include "net_link.h"
#include "restore.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

uint32_t g_now = 0;

static bool g_eth_usable, g_wifi;
static int g_hold_calls;
static uint32_t g_hold_ms;
static uint8_t g_hold_why;
static uint8_t g_lte_mode = 255;
static int g_changed;
static int g_saved;

namespace EthNet {
bool usable() { return g_eth_usable; }
void holdOff(uint32_t ms, uint8_t why) { ++g_hold_calls; g_hold_ms = ms; g_hold_why = why; g_eth_usable = false; }
}
bool GatewayWiFi::isConnected() { return g_wifi; }
void EC200::setLinkMode(uint8_t m) { g_lte_mode = m; }
namespace Restore { void settingsChanged() { ++g_changed; } }
bool NVSConfigManager::saveConfig(const SystemConfig &) { ++g_saved; return true; }

static const uint32_t MIN = 60UL * 1000UL;

/* Runs MQTT's report() every second for the given time. */
static void Run(uint32_t ms, bool mqtt) {
    for (uint32_t t = 0; t < ms; t += 1000) { g_now += 1000; NetLink::report(mqtt); }
}

int main() {
    /* the link in use: Ethernet first, Wi-Fi next, else none */
    g_eth_usable = false; g_wifi = false;
    CHECK(NetLink::via() == NetLink::Via::NONE && !NetLink::online() && strcmp(NetLink::viaName(), "none") == 0);
    g_wifi = true;
    CHECK(NetLink::via() == NetLink::Via::WIFI && strcmp(NetLink::viaName(), "Wi-Fi") == 0);
    g_eth_usable = true;
    CHECK(NetLink::via() == NetLink::Via::ETHERNET && strcmp(NetLink::viaName(), "Ethernet") == 0);
    printf("link order ok\n");

    /* MQTT connects over Ethernet: nothing happens, however long */
    g_now = 1000; NetLink::report(true);
    const uint32_t gen = NetLink::generation();
    Run(30 * MIN, true);
    CHECK(g_hold_calls == 0 && NetLink::generation() == gen);

    /* MQTT cannot connect for 4 minutes: still waiting; the 5th: Ethernet is paused 10 minutes */
    Run(4 * MIN, false);
    CHECK(g_hold_calls == 0);
    Run(MIN + 2000, false);
    CHECK(g_hold_calls == 1 && g_hold_ms == 10 * MIN && g_hold_why == 2);
    NetLink::report(false);                                  /* now Wi-Fi is the link in use */
    CHECK(NetLink::via() == NetLink::Via::WIFI && NetLink::generation() != gen);
    printf("pause after 5 minutes without MQTT ok\n");

    /* Wi-Fi has no internet either: nothing more to try, no further pause */
    Run(20 * MIN, false);
    CHECK(g_hold_calls == 1);

    /* back on Ethernet after the pause; it fails again: the pause is twice as long, then 40 minutes */
    g_eth_usable = true;
    Run(5 * MIN + 2000, false);
    CHECK(g_hold_calls == 2 && g_hold_ms == 20 * MIN);
    g_eth_usable = true;
    Run(5 * MIN + 2000, false);
    CHECK(g_hold_calls == 3 && g_hold_ms == 40 * MIN);
    g_eth_usable = true;
    Run(5 * MIN + 2000, false);
    CHECK(g_hold_calls == 4 && g_hold_ms == 60 * MIN);       /* the longest pause is one hour */
    g_eth_usable = true;
    Run(5 * MIN + 2000, false);
    CHECK(g_hold_calls == 5 && g_hold_ms == 60 * MIN);
    printf("longer pauses ok\n");

    /* connected over Ethernet for 2 minutes: the earlier failures are forgotten */
    g_eth_usable = true;
    Run(3 * MIN, true);
    g_eth_usable = true;
    Run(5 * MIN + 2000, false);
    CHECK(g_hold_calls == 6 && g_hold_ms == 10 * MIN);
    printf("failures forgotten after a good connection ok\n");

    /* Wi-Fi off or not connected: there is nothing to change to, Ethernet stays however long MQTT fails */
    g_wifi = false; g_eth_usable = true;
    int calls = g_hold_calls;
    Run(30 * MIN, false);
    CHECK(g_hold_calls == calls);
    printf("no pause without another link ok\n");

    /* no link at all: nothing to report, nothing happens */
    g_eth_usable = false; g_wifi = false;
    Run(10 * MIN, false);
    CHECK(g_hold_calls == calls);

    /* the 4G switch: stored once per change, module follows, 0 = off */
    static SystemConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.link_mode = LINK_WIFI_ONLY;
    CHECK(!NetLink::lteEnabled(cfg));
    CHECK(NetLink::switchLte(cfg, true) && NetLink::lteEnabled(cfg) && g_lte_mode != 0 && cfg.revision == 1 && g_saved == 1 && g_changed == 1);
    CHECK(NetLink::switchLte(cfg, true) && cfg.revision == 1 && g_saved == 1);   /* no change: nothing stored */
    CHECK(NetLink::switchLte(cfg, false) && !NetLink::lteEnabled(cfg) && g_lte_mode == 0 && cfg.revision == 2 && g_saved == 2);
    cfg.link_mode = LINK_LTE_ONLY;                           /* an old "4G only" setting counts as on */
    CHECK(NetLink::lteEnabled(cfg));
    printf("4G switch ok\n");

    /* the order of Wi-Fi and 4G: only while 4G is on; stored once per change; Ethernet is not in it */
    cfg.link_mode = LINK_WIFI_ONLY; cfg.revision = 10; g_saved = 0;
    CHECK(!NetLink::setLteFirst(cfg, true) && cfg.link_mode == LINK_WIFI_ONLY && g_saved == 0);   /* 4G off: refused */
    cfg.link_mode = LINK_WIFI_THEN_LTE;
    CHECK(!NetLink::lteFirst(cfg));
    CHECK(NetLink::setLteFirst(cfg, true) && NetLink::lteFirst(cfg) && cfg.link_mode == LINK_LTE_THEN_WIFI && cfg.revision == 11 && g_saved == 1);
    CHECK(NetLink::setLteFirst(cfg, true) && cfg.revision == 11 && g_saved == 1);                 /* same again: nothing stored */
    CHECK(NetLink::setLteFirst(cfg, false) && !NetLink::lteFirst(cfg) && cfg.link_mode == LINK_WIFI_THEN_LTE && cfg.revision == 12);
    CHECK(NetLink::lteEnabled(cfg));
    cfg.link_mode = LINK_LTE_THEN_WIFI;
    CHECK(NetLink::lteEnabled(cfg));                          /* 4G first still counts as on */
    g_eth_usable = true; g_wifi = true;
    CHECK(NetLink::via() == NetLink::Via::ETHERNET);          /* Ethernet stays on top whatever the order */
    printf("link order setting ok\n");
    printf("link choice ok\n");
    return 0;
}
