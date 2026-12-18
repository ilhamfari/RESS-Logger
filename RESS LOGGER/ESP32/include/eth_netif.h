#pragma once
#include <stdint.h>

#include "nvs_config.h"

/* The ESP32's own network interface on the cable of the STM32 (bridge stage 3).
 *
 * An lwIP interface ("eth") whose driver is EthFrames: every frame lwIP sends goes through the UART
 * to the W5500, every frame for our MAC that the STM32 passes on is given to lwIP. The ESP32 asks for
 * its own address by DHCP (or uses a fixed one). The web server, MQTT, NTP and OTA need no change:
 * they use whatever interface lwIP routes through. Ethernet has a higher route priority than Wi-Fi,
 * so it is used first while it is up. */
namespace EthNet {

struct Info {
    bool linked;        // the STM32 reports a cable and the bridge is on
    bool has_ip;
    bool gateway_ok;    // the gateway answered an ARP request through the cable: Ethernet really reaches the network
    bool held;          // switched off for a while (see hold_why)
    uint8_t hold_why;   // 0 none, 1 the gateway did not answer, 2 no internet through it (MQTT could not connect)
    uint32_t hold_s;    // seconds left of the pause
    bool dhcp;          // false: fixed address
    char ip[16], mask[16], gw[16], dns[16];   // dns: the server lwIP really uses now
    uint32_t frames_in, frames_out;
};

void begin(const SystemConfig &cfg);   // once, after the network stack is up; the stored address (DHCP or fixed) is used from then on
void tick();            // from the main loop: follows the cable state reported by the STM32
Info info();
// Up, with an address, and the gateway answers: worth sending data this way.
bool usable();

// Fixed address instead of DHCP (empty gw/dns: none). Returns false for a bad address.
bool useStatic(const char *ip, const char *mask, const char *gw, const char *dns);
void useDhcp();

/* Choose and STORE the gateway's address: mode 0 = DHCP, 1 = fixed address (the boxes are checked: a
 * proper host address, a mask like 255.255.255.0, the gateway inside the network). Saved in NVS with a
 * new revision and backed up in the STM32 EEPROM (a new ESP32 gets it back). Applies at once when the
 * cable is in. On a bad value returns false and sets *why. */
bool setConfig(SystemConfig &cfg, uint8_t mode, const char *ip, const char *mask, const char *gw,
               const char *dns, const char **why);

// Switch the interface off for ms (cable and DHCP stay as they are, it comes back by itself). why: Info::hold_why.
// Used by NetLink when Ethernet has a cable and a gateway but no internet and another link works.
void holdOff(uint32_t ms, uint8_t why);

// Test override: keep the interface up although the gateway does not answer (default off).
void keepUp(bool on);

}  // namespace EthNet
