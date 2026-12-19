#include "eth_netif.h"

#include <Arduino.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <esp_netif_defaults.h>
#include <esp_netif_net_stack.h>
#include <lwip/dns.h>
#include <lwip/etharp.h>
#include <lwip/ip4_addr.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include <stdlib.h>
#include <string.h>

#include "eth_frames.h"
#include "gateway_wifi.h"
#include "restore.h"
#include "stm32_uart.h"

namespace EthNet {
namespace {

esp_netif_t *s_netif = nullptr;
esp_netif_driver_base_t s_driver;
bool s_started = false;     // lwIP interface is up (link)
bool s_dhcp = true;

/* The stored choice (from SystemConfig; see setConfig). Applied every time the cable comes up. */
uint8_t s_cfg_mode = 0;
char s_cfg_ip[16], s_cfg_mask[16], s_cfg_gw[16], s_cfg_dns[16];
uint32_t s_in = 0, s_out = 0;
uint32_t s_last_check = 0;

/* Ethernet is only worth using if the gateway answers through it. Behind a Wi-Fi repeater, or with a
 * cable to nothing, it does not, and every DNS or MQTT attempt that lwIP sends this way then waits for
 * seconds and holds up the web server. So: ask the gateway (ARP), and switch the interface off for a
 * while if it stays silent. */
constexpr uint32_t GATEWAY_WAIT_MS = 8000UL;    // an ARP answer takes milliseconds; asked once a second
constexpr uint32_t HOLD_FIRST_MS = 5000UL;      // pause after a silent gateway: 5, 10, 20, 40, 60 s (then 60 s)
constexpr uint32_t HOLD_MAX_MS = 60000UL;
uint8_t s_gw_fails = 0;                // silent-gateway pauses in a row; cleared when the gateway answers
volatile bool s_gw_known = false;      // set in the lwIP task
bool s_gw_ok = false;
bool s_keep = false;
uint32_t s_ip_since = 0;               // when the address was first seen; 0 = none
uint32_t s_hold_until = 0;             // 0 = not held
uint8_t s_hold_why = 0;

/* DNS. In this IDF (4.4) lwIP has one DNS list for all interfaces, and the Wi-Fi station clears it
 * while it tries to connect. So the DNS server that Ethernet got is kept here and put back while
 * Ethernet carries the data and Wi-Fi is not connected. */
uint32_t s_eth_dns = 0;                // network byte order; 0 = none yet
constexpr uint32_t BACKUP_DNS = PP_HTONL(LWIP_MAKEU32(8, 8, 8, 8));

uint32_t dnsServer(uint8_t index) {
    const ip_addr_t *d = dns_getserver(index);
    return (d != nullptr && IP_IS_V4(d)) ? ip4_addr_get_u32(ip_2_ip4(d)) : 0U;
}

// Runs in the lwIP task.
void restoreDns(void *) {
    if (s_eth_dns != 0 && dnsServer(0) != s_eth_dns) {
        ip_addr_t a = IPADDR4_INIT(s_eth_dns);
        dns_setserver(0, &a);
    }
    if (dnsServer(1) == 0) {
        ip_addr_t b = IPADDR4_INIT(BACKUP_DNS);
        dns_setserver(1, &b);
    }
}

// lwIP wants to send a frame.
esp_err_t transmit(void *, void *buffer, size_t length) {
    if (length < 14 || length > 1514) return ESP_ERR_INVALID_SIZE;
    ++s_out;
    return EthFrames::send(static_cast<const uint8_t *>(buffer), length) ? ESP_OK : ESP_FAIL;
}

// lwIP has finished with a received frame (zero copy: we gave it our own copy).
void freeRx(void *, void *buffer) { free(buffer); }

// A frame came from the STM32. The decoded frame is only valid during this call, so lwIP gets a copy.
// esp_netif_receive frees the copy itself, also when it fails.
void onFrame(const uint8_t *frame, size_t length) {
    if (s_netif == nullptr || !s_started) return;
    void *copy = malloc(length);
    if (copy == nullptr) return;
    memcpy(copy, frame, length);
    ++s_in;
    esp_netif_receive(s_netif, copy, length, copy);
}

esp_err_t postAttach(esp_netif_t *netif, esp_netif_iodriver_handle handle) {
    esp_netif_driver_ifconfig_t config = {};
    config.handle = handle;
    config.transmit = transmit;
    config.driver_free_rx_buffer = freeRx;
    return esp_netif_set_driver_config(netif, &config);
}

void ipText(uint32_t addr, char *out) {
    ip4_addr_t a;
    a.addr = addr;
    snprintf(out, 16, "%u.%u.%u.%u", ip4_addr1(&a), ip4_addr2(&a), ip4_addr3(&a), ip4_addr4(&a));
}

// Runs in the lwIP task: is the gateway in the ARP table? If not, ask.
void gatewayCheck(void *) {
    if (s_netif == nullptr) return;
    struct netif *n = static_cast<struct netif *>(esp_netif_get_netif_impl(s_netif));
    if (n == nullptr || ip4_addr_isany_val(*netif_ip4_gw(n))) { s_gw_known = true; return; }   // no gateway: nothing to ask
    struct eth_addr *mac = nullptr;
    const ip4_addr_t *ip = nullptr;
    if (etharp_find_addr(n, netif_ip4_gw(n), &mac, &ip) >= 0) s_gw_known = true;
    else etharp_request(n, netif_ip4_gw(n));
}

void linkUp() {
    if (s_started) return;
    s_started = true;
    s_gw_known = false; s_gw_ok = false; s_ip_since = 0;
    esp_netif_action_start(s_netif, nullptr, 0, nullptr);
    esp_netif_action_connected(s_netif, nullptr, 0, nullptr);       // starts DHCP
    if (s_cfg_mode == 1) {                                          // the stored fixed address: stops DHCP again
        if (!useStatic(s_cfg_ip, s_cfg_mask, s_cfg_gw, s_cfg_dns)) {
            Serial.println("[ETH] the stored fixed address is not valid: DHCP is used");
            s_dhcp = true;
        }
    } else {
        s_dhcp = true;
        s_eth_dns = 0;
    }
    Serial.println("[ETH] cable: network interface up");
}

void linkDown() {
    s_gw_ok = false; s_ip_since = 0;
    if (!s_started) return;
    s_started = false;
    esp_netif_action_disconnected(s_netif, nullptr, 0, nullptr);
    esp_netif_action_stop(s_netif, nullptr, 0, nullptr);
    Serial.println("[ETH] no cable: network interface down");
}

}  // namespace

void begin(const SystemConfig &cfg) {
    if (s_netif != nullptr) return;
    s_cfg_mode = cfg.eth_mode;
    strlcpy(s_cfg_ip, cfg.eth_ip, sizeof(s_cfg_ip));
    strlcpy(s_cfg_mask, cfg.eth_mask, sizeof(s_cfg_mask));
    strlcpy(s_cfg_gw, cfg.eth_gw, sizeof(s_cfg_gw));
    strlcpy(s_cfg_dns, cfg.eth_dns, sizeof(s_cfg_dns));
    esp_netif_init();                                                // safe when the stack is already up
    esp_event_loop_create_default();                                 // same
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
    base.route_prio = 120;                                           // Wi-Fi station is 100: Ethernet first
    base.if_key = "ETH_DEF";                                         // the key mDNS looks for (ress-gateway.local)
    esp_netif_config_t config = {};
    config.base = &base;
    config.driver = nullptr;
    config.stack = ESP_NETIF_NETSTACK_DEFAULT_ETH;
    s_netif = esp_netif_new(&config);
    if (s_netif == nullptr) {
        Serial.println("[ETH] could not create the network interface");
        return;
    }
    s_driver.post_attach = postAttach;
    esp_netif_attach(s_netif, &s_driver);
    esp_netif_set_mac(s_netif, const_cast<uint8_t *>(EthFrames::mac()));
    EthFrames::setHandler(onFrame);
    Serial.printf("[ETH] network interface created (%s), waiting for the cable\r\n",
                  s_cfg_mode == 1 ? "fixed address" : "DHCP");
}

void tick() {
    if (s_netif == nullptr) return;
    const uint32_t now = millis();
    if (now - s_last_check < 1000UL) return;
    s_last_check = now;
    uint8_t state = 0;
    char ip[16];
    // State 2 and up: the STM32 has a cable (waiting for its DHCP, or connected).
    const bool cable = STM32UARTBridge::ethernetLive(state, ip) && state >= 2 && EthFrames::enabled();
    if (!cable) {
        s_hold_until = 0;
        linkDown();
        return;
    }
    if (s_hold_until != 0) {
        if (static_cast<int32_t>(now - s_hold_until) < 0) return;     // still held off
        s_hold_until = 0;
    }
    linkUp();

    // Does the gateway answer through the cable?
    esp_netif_ip_info_t ipi;
    if (esp_netif_get_ip_info(s_netif, &ipi) != ESP_OK || ipi.ip.addr == 0) return;   // no address yet (DHCP running)
    if (s_ip_since == 0) {
        s_ip_since = now | 1U;
        const EthNet::Info n = info();
        Serial.printf("[ETH] address %s mask %s gateway %s (%s); asking the gateway ...\r\n", n.ip, n.mask, n.gw,
                      s_dhcp ? "DHCP" : "fixed");
        // The DNS server Ethernet got (DHCP, or the fixed one); none: ask the gateway.
        esp_netif_dns_info_t dns;
        const uint32_t got = esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK
                                 ? dns.ip.u_addr.ip4.addr : 0U;
        if (s_dhcp || s_eth_dns == 0) s_eth_dns = got != 0 ? got : ipi.gw.addr;
    }
    tcpip_callback(gatewayCheck, nullptr);
    if (s_gw_known) {
        if (!s_gw_ok) Serial.println("[ETH] gateway answers: Ethernet is usable");
        s_gw_ok = true;
        s_gw_fails = 0;
        if (!GatewayWiFi::isConnected()) tcpip_callback(restoreDns, nullptr);
    } else if (!s_gw_ok && !s_keep && now - s_ip_since > GATEWAY_WAIT_MS) {
        const EthFrames::Stats &fs = EthFrames::stats();
        uint32_t hold = HOLD_FIRST_MS << (s_gw_fails < 4 ? s_gw_fails : 4);
        if (hold > HOLD_MAX_MS) hold = HOLD_MAX_MS;
        if (s_gw_fails < 250) ++s_gw_fails;
        Serial.printf("[ETH] the gateway does not answer through the cable (frames to our MAC so far %lu, ARP %lu): Ethernet switched off for %lu s, then tried again (Wi-Fi is used meanwhile). ETHBR KEEP ON to keep it\r\n",
                      (unsigned long)fs.unicast, (unsigned long)fs.arp, (unsigned long)(hold / 1000UL));
        linkDown();
        s_hold_until = (now + hold) | 1U;
        s_hold_why = 1;
    }
}

void holdOff(uint32_t ms, uint8_t why) {
    linkDown();
    s_hold_until = (millis() + ms) | 1U;
    s_hold_why = why;
}

void keepUp(bool on) { s_keep = on; }

Info info() {
    Info out = {};
    out.dhcp = s_dhcp;
    out.linked = s_started;
    out.gateway_ok = s_gw_ok;
    out.held = s_hold_until != 0;
    out.hold_why = out.held ? s_hold_why : 0;
    out.hold_s = out.held ? static_cast<uint32_t>(static_cast<int32_t>(s_hold_until - millis()) > 0
                                                       ? (s_hold_until - millis()) / 1000UL : 0UL) : 0UL;
    out.frames_in = s_in;
    out.frames_out = s_out;
    strlcpy(out.ip, "0.0.0.0", sizeof(out.ip));
    strlcpy(out.mask, "0.0.0.0", sizeof(out.mask));
    strlcpy(out.gw, "0.0.0.0", sizeof(out.gw));
    strlcpy(out.dns, "0.0.0.0", sizeof(out.dns));
    if (s_netif == nullptr) return out;
    esp_netif_ip_info_t ipi;
    if (esp_netif_get_ip_info(s_netif, &ipi) == ESP_OK && ipi.ip.addr != 0) {
        out.has_ip = true;
        ipText(ipi.ip.addr, out.ip);
        ipText(ipi.netmask.addr, out.mask);
        ipText(ipi.gw.addr, out.gw);
        ipText(dnsServer(0), out.dns);
    }
    return out;
}

bool usable() {
    if (s_netif == nullptr || !s_started || !s_gw_ok) return false;
    esp_netif_ip_info_t ipi;
    return esp_netif_get_ip_info(s_netif, &ipi) == ESP_OK && ipi.ip.addr != 0;
}

bool useStatic(const char *ip, const char *mask, const char *gw, const char *dns) {
    if (s_netif == nullptr) return false;
    ip4_addr_t a, m, g, d;
    if (!ip4addr_aton(ip, &a) || !ip4addr_aton(mask, &m) || a.addr == 0 || m.addr == 0) return false;
    g.addr = 0; d.addr = 0;
    if (gw != nullptr && gw[0] != 0 && !ip4addr_aton(gw, &g)) return false;
    if (dns != nullptr && dns[0] != 0 && !ip4addr_aton(dns, &d)) return false;
    esp_netif_dhcpc_stop(s_netif);
    esp_netif_ip_info_t ipi = {};
    ipi.ip.addr = a.addr; ipi.netmask.addr = m.addr; ipi.gw.addr = g.addr;
    esp_netif_set_ip_info(s_netif, &ipi);
    if (d.addr != 0) {
        esp_netif_dns_info_t dn = {};
        dn.ip.type = IPADDR_TYPE_V4;
        dn.ip.u_addr.ip4.addr = d.addr;
        esp_netif_set_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dn);
    }
    s_eth_dns = d.addr != 0 ? d.addr : g.addr;
    s_ip_since = 0;                          // log the new address and ask the gateway again
    s_gw_known = false; s_gw_ok = false;
    s_dhcp = false;
    // A fixed address has no DHCP "got address" step: tell the others (mDNS, ress-gateway.local) ourselves.
    ip_event_got_ip_t got = {};
    got.esp_netif = s_netif;
    got.ip_info = ipi;
    got.ip_changed = true;
    esp_event_post(IP_EVENT, IP_EVENT_ETH_GOT_IP, &got, sizeof(got), 0);
    return true;
}

void useDhcp() {
    if (s_netif == nullptr) return;
    s_dhcp = true;
    s_eth_dns = 0;
    s_ip_since = 0;
    s_gw_known = false; s_gw_ok = false;
    esp_netif_dhcpc_stop(s_netif);
    esp_netif_dhcpc_start(s_netif);
}

namespace {

// A host address in a proper network, a mask like 255.255.255.0, a gateway inside that network.
bool addressOk(const char *ip, const char *mask, const char *gw, const char *dns, const char **why) {
    ip4_addr_t a, m, g, d;
    if (!ip4addr_aton(ip, &a) || !ip4addr_aton(mask, &m)) {
        *why = "Address and mask must look like 192.168.1.50 and 255.255.255.0";
        return false;
    }
    const uint32_t A = lwip_ntohl(a.addr), M = lwip_ntohl(m.addr), inv = ~M;
    if (M == 0U || (inv & (inv + 1U)) != 0U || inv < 3U) {
        *why = "The network mask is not valid (for example 255.255.255.0)";
        return false;
    }
    const uint32_t host = A & inv;
    if (A == 0U || host == 0U || host == inv || (A >> 24) >= 224U || (A >> 24) == 127U) {
        *why = "That is not an address a device can have in this network";
        return false;
    }
    if (gw[0] != '\0') {
        if (!ip4addr_aton(gw, &g)) { *why = "The gateway must look like 192.168.1.1"; return false; }
        const uint32_t G = lwip_ntohl(g.addr);
        if (G == A || (G & M) != (A & M)) {
            *why = "The gateway must be in the same network and not the same as the address";
            return false;
        }
    }
    if (dns[0] != '\0' && !ip4addr_aton(dns, &d)) { *why = "The DNS server must look like 8.8.8.8"; return false; }
    return true;
}

}  // namespace

bool setConfig(SystemConfig &cfg, uint8_t mode, const char *ip, const char *mask, const char *gw,
               const char *dns, const char **why) {
    static const char *unused;
    if (why == nullptr) why = &unused;
    if (mode > 1U) { *why = "Unknown mode"; return false; }
    if (mode == 1U && !addressOk(ip, mask, gw, dns, why)) return false;
    cfg.eth_mode = mode;
    if (mode == 1U) {                      // DHCP keeps the old boxes, so switching back and forth loses nothing
        strlcpy(cfg.eth_ip, ip, sizeof(cfg.eth_ip));
        strlcpy(cfg.eth_mask, mask, sizeof(cfg.eth_mask));
        strlcpy(cfg.eth_gw, gw, sizeof(cfg.eth_gw));
        strlcpy(cfg.eth_dns, dns, sizeof(cfg.eth_dns));
    }
    ++cfg.revision;                        // newer than the backup in the STM32
    if (!NVSConfigManager::saveConfig(cfg)) { *why = "Could not store the setting"; return false; }
    Restore::settingsChanged();            // backup in the STM32 EEPROM
    s_cfg_mode = cfg.eth_mode;
    strlcpy(s_cfg_ip, cfg.eth_ip, sizeof(s_cfg_ip));
    strlcpy(s_cfg_mask, cfg.eth_mask, sizeof(s_cfg_mask));
    strlcpy(s_cfg_gw, cfg.eth_gw, sizeof(s_cfg_gw));
    strlcpy(s_cfg_dns, cfg.eth_dns, sizeof(s_cfg_dns));
    if (s_started) {
        if (s_cfg_mode == 1U) useStatic(s_cfg_ip, s_cfg_mask, s_cfg_gw, s_cfg_dns);
        else useDhcp();
    } else {
        s_dhcp = s_cfg_mode == 0U;
    }
    return true;
}

}  // namespace EthNet
