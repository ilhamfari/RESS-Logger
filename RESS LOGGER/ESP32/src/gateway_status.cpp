#include "gateway_status.h"

#include <WiFi.h>
#include <esp_system.h>
#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <lwip/netif.h>

#include "config.h"
#include "device_name.h"
#include "ec200.h"
#include "mqtt_client.h"
#include "ntp_time.h"
#include "ota_manager.h"
#include "gateway_wifi.h"
#include "restore.h"
#include "eth_frames.h"
#include "eth_netif.h"
#include "net_link.h"
#include "stm32_uart.h"

namespace {

constexpr uint32_t HEARTBEAT_MS = 10000UL;
constexpr uint32_t STATUS_LINE_MS = 60000UL;

SystemConfig *s_cfg = nullptr;
const ModbusSystemConfig *s_modbus = nullptr;
uint32_t s_publish_ms = 0;  // last confirmed publish; 0 = none since boot
uint32_t s_publish_seq = 0;
uint32_t s_publish_failures = 0;

long publishAge() {
    return s_publish_ms == 0 ? -1L : static_cast<long>((millis() - s_publish_ms) / 1000UL);
}

bool wifiUp() { return WiFi.status() == WL_CONNECTED; }

const char *const ETH_STATE_TEXT[] = {"no Ethernet chip found", "no cable", "waiting for DHCP",
                                      "connected (DHCP)", "connected (fixed address)"};

/* The links in their fixed order: the first one that is ON and usable carries the data. */
void printLinks() {
    const EthNet::Info e = EthNet::info();
    const NetLink::Via via = NetLink::via();
    Serial.println("\r\nLINKS (fixed order; the first one that is ON and works carries the data)");
    Serial.printf("  1 Ethernet : always on  | %s%s\r\n",
                  e.held ? (e.hold_why == 2 ? "PAUSED, no internet through the cable" : "PAUSED, the gateway did not answer")
                         : EthNet::usable() ? "works" : e.has_ip ? "address, waiting for the gateway" : e.linked ? "cable, no address yet" : "no cable",
                  via == NetLink::Via::ETHERNET ? "  <- IN USE" : "");
    if (e.held) Serial.printf("               back in %lu s (ETHBR KEEP ON stops the pause)\r\n", (unsigned long)e.hold_s);
    Serial.printf("  2 Wi-Fi    : %-3s        | %s%s\r\n", GatewayWiFi::stationEnabled() ? "ON" : "OFF",
                  GatewayWiFi::isConnected() ? "connected" : GatewayWiFi::stationEnabled() ? "not connected" : "-",
                  via == NetLink::Via::WIFI ? "  <- IN USE" : "");
    Serial.printf("  3 4G       : %-3s        | %s (carries no data yet)\r\n", NetLink::lteEnabled(*s_cfg) ? "ON" : "OFF",
                  NetLink::lteEnabled(*s_cfg) ? EC200::stateName(EC200::state()) : "-");
    Serial.println("  Switch: WIFI ON|OFF, LINKS 4G ON|OFF. Ethernet has no switch. Failover is automatic: if MQTT cannot connect over");
    Serial.println("  Ethernet for 5 minutes while Wi-Fi works, Ethernet is paused 10 minutes (longer each time) and Wi-Fi is used.");
}

void printHelp() {
    Serial.println("\r\nESP32 console commands (type the word and press Enter, upper or lower case):");
    Serial.println("  NET        which links are up (Wi-Fi, Ethernet, 4G), their IP addresses, who carries the data, web page addresses");
    Serial.println("  LINKS      the links in order (Ethernet, Wi-Fi, 4G): switches, which works, which carries the data");
    Serial.println("  LINKS 4G ON | OFF   switch the 4G module on or off (stored)");
    Serial.println("  WIFI       connection to the router: ON or OFF now");
    Serial.println("  WIFI ON    connect to the router (the setup Wi-Fi is always on)");
    Serial.println("  WIFI OFF   do not connect to the router; data waits in the logger");
    Serial.println("  ETHBR      the gateway's own Ethernet (through the STM32): link, address, DNS, frame counts");
    Serial.println("  ETHBR DHCP                          address from the router (stored)");
    Serial.println("  ETHBR IP <ip> <mask> [gw [dns]]     fixed address (stored), e.g. ETHBR IP 192.168.1.60 255.255.255.0 192.168.1.1");
    Serial.println("  ETHBR KEEP ON | OFF  (debug)        keep Ethernet up although the gateway does not answer");
    Serial.println("  ETHBR PROBE [ip] | DISCOVER [B]  (debug)   test frames to the cable: ARP request, DHCP request");
    Serial.println("  ETHBR ON | OFF | RESET  (debug)     bridge on / off, clear the counts");
    Serial.println("  ERR        (or STATUS) uptime, memory, Wi-Fi, MQTT, last publish, STM32 link, last reset");
    Serial.println("  LTE        4G module status;  LTE HELP lists its commands (LTE ON, LTE OFF, LTE AT ...)");
    Serial.println("  HELP or ?  this list.  The STM32 has its own console on its USB port: type HELP there.");
}

void printWifiHelp() {
    Serial.println("WIFI ON | WIFI OFF  switch the connection to the router (the setup Wi-Fi stays on)");
}

void printEthBridge() {
    const uint8_t *m = EthFrames::mac();
    const EthFrames::Stats &s = EthFrames::stats();
    const EthNet::Info n = EthNet::info();
    Serial.printf("\r\nETHERNET through the STM32 (bridge)\r\n");
    Serial.printf("  network interface    : %s, %s, IP %s mask %s gateway %s DNS %s (frames in %lu, out %lu)\r\n",
                  n.held ? "SWITCHED OFF for a few seconds: the gateway did not answer" : n.linked ? (n.gateway_ok ? "up, gateway answers" : "up (cable)") : "down (no cable, or ETHBR OFF)", n.dhcp ? "DHCP" : "fixed address",
                  n.ip, n.mask, n.gw, n.dns, (unsigned long)n.frames_in, (unsigned long)n.frames_out);
    Serial.printf("  our MAC on the cable : %02X:%02X:%02X:%02X:%02X:%02X, reported to the STM32: %s\r\n", m[0], m[1], m[2],
                  m[3], m[4], m[5], EthFrames::enabled() ? "yes (every 10 s)" : "no (ETHBR OFF)");
    Serial.printf("  from the cable       : %lu frames, %lu bytes (to our MAC %lu, broadcast %lu); ARP %lu, IPv4 %lu, other %lu, DHCP answers %lu, bad %lu\r\n",
                  (unsigned long)s.from_wire, (unsigned long)s.bytes, (unsigned long)s.unicast,
                  (unsigned long)s.broadcast, (unsigned long)s.arp, (unsigned long)s.ipv4, (unsigned long)s.other,
                  (unsigned long)s.dhcp, (unsigned long)s.bad);
    {
        // ress-gateway.local: does mDNS know our interface, does lwIP accept multicast on it?
        esp_netif_t *ek = esp_netif_get_handle_from_ifkey("ETH_DEF");
        struct netif *ln = ek != nullptr ? static_cast<struct netif *>(esp_netif_get_netif_impl(ek)) : nullptr;
        Serial.printf("  ress-gateway.local   : mDNS questions seen %lu; interface ETH_DEF %s, multicast (IGMP) %s\r\n",
                      (unsigned long)s.mdns, ek != nullptr ? "found" : "NOT found",
                      ln != nullptr && (ln->flags & NETIF_FLAG_IGMP) ? "on" : "OFF");
    }
    Serial.printf("  to the cable         : %lu frames given to the STM32 (%lu failed)\r\n", (unsigned long)s.to_wire,
                  (unsigned long)s.to_wire_failed);
    Serial.printf("  other STM32 lines    : %lu lost (the loop was too slow to take them)\r\n",
                  (unsigned long)STM32UARTBridge::linesLost());
    Serial.printf("  probe (ETHBR PROBE)  : %lu sent, %lu answered by the router\r\n", (unsigned long)s.probes,
                  (unsigned long)s.probe_replies);
    Serial.printf("  DHCP test (DISCOVER) : %lu sent, %lu offers (%lu addressed to our MAC)", (unsigned long)s.dhcp_sent,
                  (unsigned long)s.dhcp_offers, (unsigned long)s.to_us_unicast_dhcp);
    if (s.dhcp_offers) Serial.printf("; last offer %u.%u.%u.%u from %u.%u.%u.%u", s.offer_ip[0], s.offer_ip[1], s.offer_ip[2], s.offer_ip[3],
                                     s.offer_server[0], s.offer_server[1], s.offer_server[2], s.offer_server[3]);
    Serial.println();
}

// ETHBR PROBE: "who has <gateway>?" from our own MAC. The router answers to our MAC, which is the
// whole way there and back: ESP32 -> UART -> W5500 -> cable -> router -> W5500 -> UART -> ESP32.
void ethBridgeProbe(const char *target) {
    unsigned a, b, c, d;
    char gw[16];
    if (target[0] != 0) {
        if (sscanf(target, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255) {
            Serial.println("ETHBR PROBE <ip>: bad address");
            return;
        }
        strlcpy(gw, target, sizeof(gw));
    } else {
    STM32UARTBridge::EthernetStatus e;
    if (!STM32UARTBridge::ethernetGet(e) || !e.valid) {
        Serial.println("The STM32 did not report its Ethernet state (is its firmware up to date?)");
        return;
    }
    if (e.state < 3) {
        Serial.printf("The STM32 has no Ethernet connection (%s)\r\n", e.state < 5 ? ETH_STATE_TEXT[e.state] : "?");
        return;
    }
    if (sscanf(e.gw, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || (a | b | c | d) == 0) {
        Serial.println("No gateway address to ask");
        return;
    }
    strlcpy(gw, e.gw, sizeof(gw));
    }
    const uint8_t ip[4] = {(uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d};
    const uint32_t before = EthFrames::stats().probe_replies;
    if (!EthFrames::probe(ip)) {
        Serial.println("Could not hand the frame to the STM32");
        return;
    }
    Serial.printf("Asked who has %s ... ", gw);
    const uint32_t started = millis();
    while (millis() - started < 1500UL && EthFrames::stats().probe_replies == before) {
        STM32UARTBridge::process();
        feedLoopWDT();
        delay(2);
    }
    if (EthFrames::stats().probe_replies != before) Serial.printf("answered after %lu ms. Both ways work.\r\n", (unsigned long)(millis() - started));
    else Serial.println("no answer in 1.5 s (the STM32 console command ETH shows if the frame left and if frames come back)");
}

// ETHBR DHCP [B]: a DHCP DISCOVER from our MAC; the router's OFFER shows the way back works, also
// for frames addressed to our MAC. (Only an offer: the router keeps the address for a few seconds.)
void ethBridgeDhcp(bool broadcast) {
    const uint32_t before = EthFrames::stats().dhcp_offers;
    if (!EthFrames::dhcpDiscover(broadcast)) {
        Serial.println("Could not hand the frame to the STM32");
        return;
    }
    Serial.printf("Sent a DHCP request%s ... ", broadcast ? " (answer by broadcast)" : "");
    const uint32_t started = millis();
    while (millis() - started < 5000UL && EthFrames::stats().dhcp_offers == before) {
        STM32UARTBridge::process();
        feedLoopWDT();
        delay(2);
    }
    const EthFrames::Stats &s = EthFrames::stats();
    if (s.dhcp_offers != before)
        Serial.printf("offer %u.%u.%u.%u from %u.%u.%u.%u after %lu ms. Both ways work.\r\n", s.offer_ip[0], s.offer_ip[1],
                      s.offer_ip[2], s.offer_ip[3], s.offer_server[0], s.offer_server[1], s.offer_server[2],
                      s.offer_server[3], (unsigned long)(millis() - started));
    else
        Serial.println("no answer in 5 s (STM32 console: ETH shows if the frame left the cable)");
}

void printReport() {
    uint32_t stm_revision = 0, stm_resets = 0;
    bool stm_waiting = false;
    const bool stm = STM32UARTBridge::getStmStatus(stm_revision, stm_waiting, stm_resets);

    Serial.println("\r\nESP32 STATUS");
    Serial.printf("  uptime       : %lu s (last reset: %s)\r\n",
                  (unsigned long)(millis() / 1000UL), GatewayStatus::resetReasonText());
    Serial.printf("  memory       : heap %u free (lowest %u), PSRAM %u free\r\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                  (unsigned)ESP.getFreePsram());
    if (wifiUp()) {
        Serial.printf("  Wi-Fi        : %s, IP %s, RSSI %d dBm\r\n", WiFi.SSID().c_str(),
                      WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
    } else {
        Serial.println("  Wi-Fi        : NOT CONNECTED");
    }
    Serial.printf("  setup Wi-Fi  : %u client(s)\r\n", (unsigned)WiFi.softAPgetStationNum());
    {
        const EC200::Info &lte = EC200::info();
        if (EC200::state() == EC200::State::READY)
            Serial.printf("  4G module    : %s, %s %s, %d of 4 bars (link mode %u)\r\n",
                          EC200::registered() ? "registered" : "not registered", lte.op, lte.tech, lte.bars,
                          (unsigned)s_cfg->link_mode);
        else
            Serial.printf("  4G module    : %s (link mode %u)\r\n", EC200::stateName(EC200::state()),
                          (unsigned)s_cfg->link_mode);
    }
    Serial.printf("  time (NTP)   : %s\r\n",
                  NTPTimeManager::isTimeSynchronized() ? "synced" : "NOT SYNCED");
    Serial.printf("  MQTT         : %s\r\n", MQTTManager::isConnected() ? "connected" : "DISCONNECTED");
    if (s_publish_ms == 0) {
        Serial.printf("  last publish : none since boot (%lu failed)\r\n",
                      (unsigned long)s_publish_failures);
    } else {
        Serial.printf("  last publish : %ld s ago, seq %lu (%lu failed)\r\n", publishAge(),
                      (unsigned long)s_publish_seq, (unsigned long)s_publish_failures);
    }
    const int32_t age = STM32UARTBridge::secondsSinceLastFrame();
    if (age < 0) {
        Serial.println("  STM32 link   : NOTHING received from the STM32");
    } else {
        Serial.printf("  STM32 link   : last frame %ld s ago\r\n", (long)age);
    }
    if (stm) {
        Serial.printf("  STM32        : setup revision %lu (ESP32 has %lu), %s, ESP32 resets %lu\r\n",
                      (unsigned long)stm_revision,
                      (unsigned long)(s_modbus ? s_modbus->revision : 0U),
                      stm_waiting ? "records waiting" : "nothing waiting",
                      (unsigned long)stm_resets);
    }
}

void readConsole() {
    static char line[96];
    static size_t length = 0;
    while (Serial.available()) {
        const char c = static_cast<char>(Serial.read());
        if (c != '\r' && c != '\n') {
            if (length + 1U < sizeof(line)) line[length++] = c;
            continue;
        }
        if (length == 0) continue;
        line[length] = '\0';
        length = 0;
        if (strcasecmp(line, "ERR") == 0 || strcasecmp(line, "STATUS") == 0) {
            printReport();
        } else if (strcasecmp(line, "HELP") == 0 || strcmp(line, "?") == 0) {
            printHelp();
        } else if (strncasecmp(line, "ETHBR", 5) == 0 && (line[5] == '\0' || line[5] == ' ')) {
            const char *arg = line + 5;
            while (*arg == ' ') ++arg;
            if (strcasecmp(arg, "PROBE") == 0) ethBridgeProbe("");
            else if (strncasecmp(arg, "PROBE ", 6) == 0) ethBridgeProbe(arg + 6);
            else if (strcasecmp(arg, "DISCOVER") == 0) ethBridgeDhcp(false);
            else if (strcasecmp(arg, "DISCOVER B") == 0) ethBridgeDhcp(true);
            else if (strcasecmp(arg, "KEEP ON") == 0) { EthNet::keepUp(true); Serial.println("Ethernet stays up even if the gateway does not answer"); }
            else if (strcasecmp(arg, "KEEP OFF") == 0) { EthNet::keepUp(false); Serial.println("Ethernet is switched off when the gateway does not answer"); }
            else if (strcasecmp(arg, "DHCP") == 0) {
                const char *why = "";
                if (s_cfg != nullptr && EthNet::setConfig(*s_cfg, 0, "", "", "", "", &why)) Serial.println("Ethernet address by DHCP (stored)");
                else Serial.printf("Not stored: %s\r\n", why);
            }
            else if (strncasecmp(arg, "IP ", 3) == 0) {
                char ip[16] = "", mask[16] = "", gw[16] = "", dns[16] = "";
                const int got = sscanf(arg + 3, "%15s %15s %15s %15s", ip, mask, gw, dns);
                const char *why = "";
                if (got < 2) Serial.println("ETHBR IP <ip> <mask> [gateway [dns]]   or   ETHBR DHCP");
                else if (s_cfg != nullptr && EthNet::setConfig(*s_cfg, 1, ip, mask, got >= 3 ? gw : "", got >= 4 ? dns : "", &why))
                    Serial.printf("Ethernet fixed address %s (stored; ETHBR DHCP goes back to the router)\r\n", ip);
                else Serial.printf("Not stored: %s\r\n", why);
            }
            else if (strcasecmp(arg, "ON") == 0) { EthFrames::setEnabled(true); EthFrames::heartbeat(); Serial.println("Bridge reporting is ON"); }
            else if (strcasecmp(arg, "OFF") == 0) { EthFrames::setEnabled(false); Serial.println("Bridge reporting is OFF (the STM32 stops passing frames within 35 s)"); }
            else if (strcasecmp(arg, "RESET") == 0) { EthFrames::resetStats(); Serial.println("Counts cleared"); }
            else printEthBridge();
        } else if (strncasecmp(line, "LINKS", 5) == 0 && (line[5] == '\0' || line[5] == ' ')) {
            const char *arg = line + 5;
            while (*arg == ' ') ++arg;
            if (strcasecmp(arg, "4G ON") == 0 || strcasecmp(arg, "4G OFF") == 0) {
                const bool on = strcasecmp(arg, "4G ON") == 0;
                if (!NetLink::switchLte(*s_cfg, on)) Serial.println("Could not store the setting");
                Serial.printf("4G is now %s\r\n", on ? "ON" : "OFF");
            }
            printLinks();
        } else if (strcasecmp(line, "NET") == 0) {
            GatewayStatus::printConnections();
        } else if (strncasecmp(line, "WIFI", 4) == 0 && (line[4] == '\0' || line[4] == ' ')) {
            const char *arg = line + 4;
            while (*arg == ' ') ++arg;
            if (strcasecmp(arg, "ON") == 0 || strcasecmp(arg, "OFF") == 0) {
                const bool on = strcasecmp(arg, "ON") == 0;
                if (!GatewayWiFi::switchStation(*s_cfg, on)) Serial.println("Could not store the setting");
                Serial.printf("Wi-Fi to the router is now %s\r\n", on ? "ON" : "OFF");
            } else {
                Serial.printf("Wi-Fi to the router is %s\r\n", GatewayWiFi::stationEnabled() ? "ON" : "OFF");
                printWifiHelp();
            }
        } else if (strncasecmp(line, "LTE", 3) == 0 && (line[3] == '\0' || line[3] == ' ')) {
            EC200::console(line + 3);
        } else {
            Serial.println("Unknown command. Type HELP for the list.");
        }
    }
}

// Seen in a serial monitor opened later: alive, since when, and why it restarted.
void logStatusLine() {
    static uint32_t s_last = 0;
    const uint32_t now = millis();
    if (now - s_last < STATUS_LINE_MS) return;
    s_last = now;
    // eth: link in use; fr = frames in/out; bad and fail = frames lost on the way; lost = other lines lost.
    // For a long run: these must stay at 0 (or rise very slowly) while fr keeps rising.
    const EthFrames::Stats &fs = EthFrames::stats();
    Serial.printf("[SYS] up=%lus reset=%s heap=%u min=%u wifi=%d mqtt=%d pub=%lds stm32=%lds eth=%s fr=%lu/%lu bad=%lu fail=%lu lost=%lu\r\n",
                  (unsigned long)(now / 1000UL), GatewayStatus::resetReasonText(),
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), wifiUp() ? 1 : 0,
                  MQTTManager::isConnected() ? 1 : 0, publishAge(),
                  (long)STM32UARTBridge::secondsSinceLastFrame(), NetLink::viaName(),
                  (unsigned long)fs.from_wire, (unsigned long)fs.to_wire, (unsigned long)fs.bad,
                  (unsigned long)fs.to_wire_failed, (unsigned long)STM32UARTBridge::linesLost());
}

}  // namespace

void GatewayStatus::init(SystemConfig &cfg, const ModbusSystemConfig &modbus) {
    s_cfg = &cfg;
    s_modbus = &modbus;
}

const char *GatewayStatus::resetReasonText() {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_EXT:      return "reset-pin";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    default:               return "other";
    }
}

void GatewayStatus::printConnections() {
    const bool station = GatewayWiFi::stationEnabled();
    const bool wifi = GatewayWiFi::isConnected();
    Serial.println("\r\nCONNECTIONS");
    if (!station) {
        Serial.println("  Wi-Fi (router) : OFF (switched off, WIFI ON to use it)");
    } else if (wifi) {
        Serial.printf("  Wi-Fi (router) : connected to '%s', IP %s, %d dBm\r\n", WiFi.SSID().c_str(),
                      WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
    } else {
        Serial.printf("  Wi-Fi (router) : NOT connected ('%s'%s)\r\n", s_cfg ? s_cfg->wifi_ssid : "",
                      GatewayWiFi::isConnecting() ? ", trying" : "");
    }
    Serial.printf("  Setup Wi-Fi    : '%s', IP %s, %u client(s)\r\n", DeviceName::apSsid(),
                  WiFi.softAPIP().toString().c_str(), (unsigned)WiFi.softAPgetStationNum());
    uint8_t eth_state = 0;
    char eth_ip[16];
    if (STM32UARTBridge::ethernetLive(eth_state, eth_ip)) {
        Serial.printf("  Ethernet cable : %s%s%s\r\n", eth_state < 5 ? ETH_STATE_TEXT[eth_state] : "?",
                      eth_state >= 3 ? ", logger chip (STM32) IP " : "", eth_state >= 3 ? eth_ip : "");
    } else {
        Serial.println("  Ethernet       : no report from the STM32 (is its firmware up to date?)");
    }
    {
        const EthNet::Info n = EthNet::info();
        Serial.printf("  Ethernet (ESP32): %s%s%s%s\r\n", n.linked ? (n.has_ip ? "IP " : "cable, no address yet") : "down",
                      n.has_ip ? n.ip : "", n.has_ip ? (n.dhcp ? " (DHCP)" : " (fixed)") : "",
                      n.has_ip ? (EthNet::usable() ? ", gateway answers" : ", gateway not answering yet") : "");
    }
    if (EC200::state() == EC200::State::READY)
        Serial.printf("  4G             : %s, %s\r\n", EC200::registered() ? "registered" : "not registered", EC200::info().op);
    else
        Serial.printf("  4G             : %s\r\n", EC200::stateName(EC200::state()));
    Serial.printf("  Data goes out  : %s%s\r\n", NetLink::online() ? "over " : "", NetLink::online() ? NetLink::viaName()
                                                                                      : "nothing connected (data waits in the logger)");
    Serial.printf("  MQTT           : %s\r\n", MQTTManager::isConnected() ? "connected" : "not connected");
    Serial.println("  Web page       :");
    if (wifi) Serial.printf("    http://%s   (router Wi-Fi)\r\n", WiFi.localIP().toString().c_str());
    Serial.printf("    http://%s   (setup Wi-Fi '%s')\r\n", WiFi.softAPIP().toString().c_str(), DeviceName::apSsid());
    {
        const EthNet::Info n = EthNet::info();
        if (n.has_ip) Serial.printf("    http://%s   (Ethernet)\r\n", n.ip);
    }
    Serial.printf("    http://%s.local   (any of the above; the name of this gateway)\r\n", DeviceName::host());
}

void GatewayStatus::tick() {
    static uint32_t s_last = 0;
    const uint32_t now = millis();
    if (s_cfg == nullptr || (s_last != 0 && now - s_last < HEARTBEAT_MS)) return;
    s_last = now | 1U;

    /* The STM32 takes the interval and the time zone from here. A new ESP32 that
     * has not yet read its settings back from the STM32 must not give it its
     * defaults: interval 0 and no time zone mean "no change" there. */
    const bool trusted = Restore::settingsTrusted();
    char payload[128];
    int n = snprintf(payload, sizeof(payload), "STAT,ESP,%lu,%s,%u,%d,%u,%u,%u,%lu,%ld,%u,%s",
             (unsigned long)(now / 1000UL), resetReasonText(), wifiUp() ? 1U : 0U,
             wifiUp() ? (int)WiFi.RSSI() : 0, MQTTManager::isConnected() ? 1U : 0U,
             (unsigned)WiFi.softAPgetStationNum(), OTAManager::isBusy() ? 1U : 0U,
             (unsigned long)ESP.getFreeHeap(), publishAge(),
             trusted ? (unsigned)s_cfg->send_interval_min : 0U, FIRMWARE_VERSION);
    if (trusted && n > 0 && (size_t)n < sizeof(payload)) {
        snprintf(payload + n, sizeof(payload) - (size_t)n, ",%d", (int)s_cfg->tz_minutes);
    }
    STM32UARTBridge::sendStatus(payload);

    /* For the console of the STM32 (command NET); an STM32 without it ignores this line. */
    char net[96];
    snprintf(net, sizeof(net), "STAT,NET,%u,%u,%s,%s,%u,%s", GatewayWiFi::stationEnabled() ? 1U : 0U,
             GatewayWiFi::isConnected() ? 1U : 0U,
             GatewayWiFi::isConnected() ? WiFi.localIP().toString().c_str() : "0.0.0.0",
             WiFi.softAPIP().toString().c_str(), MQTTManager::isConnected() ? 1U : 0U,
             EC200::stateName(EC200::state()));
    STM32UARTBridge::sendStatus(net);

    EthFrames::heartbeat();     // our MAC address on the cable: the STM32 passes frames for it
}

void GatewayStatus::notePublish(bool ok, uint32_t seq) {
    if (ok) {
        s_publish_ms = millis() | 1U;
        s_publish_seq = seq;
    } else {
        ++s_publish_failures;
    }
}

void GatewayStatus::process() {
    tick();
    logStatusLine();
    readConsole();
}
