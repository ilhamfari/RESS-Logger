#pragma once
#include <stddef.h>
#include <stdint.h>

/* Ethernet frames over the cable of the STM32 (bridge stage 2).
 *
 * The W5500 chip sits on the STM32. It hands the frames meant for this ESP32 over the UART
 * ($NETF,RX,<hex>), and sends the frames we give it on the cable ($NETF,TX,<hex>). The ESP32
 * has its own MAC address on that cable; the STM32 learns it from $CMD,NETMAC with every
 * heartbeat and passes on only the frames for it (plus ARP and DHCP answers).
 *
 * Stage 2 counts the frames and has a console test (ETHBR PROBE). Stage 3 sets a handler that
 * feeds them to an lwIP network interface. */
namespace EthFrames {

struct Stats {
    uint32_t from_wire;      // frames received from the STM32
    uint32_t bytes;
    uint32_t unicast;        // addressed to our MAC
    uint32_t broadcast;
    uint32_t arp, ipv4, other;
    uint32_t dhcp;           // UDP to port 68
    uint32_t mdns;           // to the mDNS group (01:00:5E:00:00:FB): questions for ress-gateway.local
    uint32_t bad;            // damaged or the wrong size
    uint32_t to_wire;        // frames given to the STM32 to send
    uint32_t to_wire_failed;
    uint32_t probes, probe_replies;
    uint32_t dhcp_sent, dhcp_offers;   // ETHBR DHCP: requests sent, answers to them
    uint32_t to_us_unicast_dhcp;       // of the answers, those addressed to our MAC (not broadcast)
    uint8_t offer_ip[4], offer_server[4];
};

typedef void (*Handler)(const uint8_t *frame, size_t length);

// Set once at start, from esp_read_mac(ESP_MAC_ETH).
void setMac(const uint8_t mac[6]);
const uint8_t *mac();

// Off: no MAC address is reported, so the STM32 passes nothing on.
void setEnabled(bool on);
bool enabled();

// $CMD,NETMAC,... with every heartbeat.
void heartbeat();

// A frame arrived from the STM32. 'length' 14..1514.
void onFrame(const uint8_t *frame, size_t length);
void setHandler(Handler handler);

// Send a frame on the cable (14..1514 bytes). False if it could not be handed to the STM32.
bool send(const uint8_t *frame, size_t length);

// Console test: an ARP request to this IP address, "who has <ip>", sent as a probe (own IP 0.0.0.0).
// The router answers to our MAC; the answer must come back through onFrame().
bool probe(const uint8_t target_ip[4]);

// Console test: a DHCP DISCOVER from our MAC. The router answers with an OFFER (it only reserves the
// address for a short time). With broadcast=false the answer comes addressed to our MAC, the way a
// real client gets it. Returns false if the frame could not be handed over.
bool dhcpDiscover(bool broadcast);

const Stats &stats();
void resetStats();

}  // namespace EthFrames
