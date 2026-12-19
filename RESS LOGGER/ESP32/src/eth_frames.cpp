#include "eth_frames.h"

#include <Arduino.h>
#include <string.h>

#include "stm32_uart.h"

namespace EthFrames {
namespace {

uint8_t s_mac[6];
bool s_on = true;
Handler s_handler = nullptr;
Stats s_stats;
uint8_t s_probe_ip[4];
bool s_probe_wait = false;
uint32_t s_xid = 0;
bool s_dhcp_wait = false;

constexpr size_t MIN_FRAME = 14;
constexpr size_t MAX_FRAME = 1514;

}  // namespace

void setMac(const uint8_t mac[6]) { memcpy(s_mac, mac, 6); }
const uint8_t *mac() { return s_mac; }
void setEnabled(bool on) { s_on = on; }
bool enabled() { return s_on; }
void setHandler(Handler handler) { s_handler = handler; }
const Stats &stats() { return s_stats; }
void resetStats() { memset(&s_stats, 0, sizeof(s_stats)); }

void heartbeat() {
    if (!s_on) return;
    char payload[32];
    snprintf(payload, sizeof(payload), "CMD,NETMAC,%02X%02X%02X%02X%02X%02X", s_mac[0], s_mac[1], s_mac[2],
             s_mac[3], s_mac[4], s_mac[5]);
    STM32UARTBridge::sendStatus(payload);
}

void onFrame(const uint8_t *f, size_t n) {
    if (n < MIN_FRAME || n > MAX_FRAME) {
        ++s_stats.bad;
        return;
    }
    ++s_stats.from_wire;
    s_stats.bytes += static_cast<uint32_t>(n);
    static const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (memcmp(f, s_mac, 6) == 0) ++s_stats.unicast;
    else if (memcmp(f, bcast, 6) == 0) ++s_stats.broadcast;
    else if (f[0] == 0x01 && f[1] == 0x00 && f[2] == 0x5E && f[3] == 0x00 && f[4] == 0x00 && f[5] == 0xFB) ++s_stats.mdns;

    const uint16_t type = static_cast<uint16_t>((f[12] << 8) | f[13]);
    if (type == 0x0806) {
        ++s_stats.arp;
        // The answer to our probe: an ARP reply (2) from the address we asked about.
        if (s_probe_wait && n >= 42 && f[20] == 0 && f[21] == 2 && memcmp(&f[28], s_probe_ip, 4) == 0) {
            ++s_stats.probe_replies;
            s_probe_wait = false;
        }
    } else if (type == 0x0800 && n >= 14 + 20 + 8) {
        ++s_stats.ipv4;
        const size_t ihl = static_cast<size_t>(f[14] & 0x0F) * 4;
        if (f[23] == 17 && ihl >= 20 && n >= 14 + ihl + 8 && f[14 + ihl + 2] == 0 && f[14 + ihl + 3] == 68) {
            ++s_stats.dhcp;
            // BOOTP starts after the UDP header: op, htype, hlen, hops, xid(4), ..., yiaddr at 16, chaddr at 28
            const uint8_t *b = &f[14 + ihl + 8];
            if (s_dhcp_wait && n >= 14 + ihl + 8 + 240 && b[0] == 2 &&
                ((uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7]) == s_xid &&
                memcmp(&b[28], s_mac, 6) == 0) {
                ++s_stats.dhcp_offers;
                if (memcmp(f, s_mac, 6) == 0) ++s_stats.to_us_unicast_dhcp;
                memcpy(s_stats.offer_ip, &b[16], 4);
                memcpy(s_stats.offer_server, &f[26], 4);
                s_dhcp_wait = false;
            }
        }
    } else {
        ++s_stats.other;
    }
    if (s_handler != nullptr) s_handler(f, n);
}

bool send(const uint8_t *frame, size_t length) {
    if (length < MIN_FRAME || length > MAX_FRAME) {
        ++s_stats.to_wire_failed;
        return false;
    }
    const bool ok = STM32UARTBridge::sendEthFrame(frame, length);
    if (ok) ++s_stats.to_wire;
    else ++s_stats.to_wire_failed;
    return ok;
}

// Ones' complement sum over 16-bit words (an odd last byte is padded with zero).
static uint32_t sum16(const uint8_t *p, size_t n, uint32_t sum) {
    for (size_t i = 0; i + 1 < n; i += 2) sum += static_cast<uint32_t>((p[i] << 8) | p[i + 1]);
    if (n & 1) sum += static_cast<uint32_t>(p[n - 1] << 8);
    return sum;
}
static uint16_t fold(uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

bool dhcpDiscover(bool broadcast) {
    // Options as a normal client sends them: type, client id, host name, max size, request list.
    static const char host[] = "RESS-ETH";
    constexpr size_t HOST = sizeof(host) - 1;
    constexpr size_t BOOTP = 236;
    constexpr size_t OPTIONS = 3 + 9 + (2 + HOST) + 4 + 6 + 1;
    // At least 300 bytes (RFC 1542): some servers drop shorter requests. The rest is padding (0).
    constexpr size_t DHCP = (BOOTP + 4 + OPTIONS) < 300 ? 300 : (BOOTP + 4 + OPTIONS);
    uint8_t f[14 + 20 + 8 + DHCP];
    memset(f, 0, sizeof(f));
    memset(&f[0], 0xFF, 6);
    memcpy(&f[6], s_mac, 6);
    f[12] = 0x08; f[13] = 0x00;

    uint8_t *b = &f[42];
    b[0] = 1; b[1] = 1; b[2] = 6;                  // request, Ethernet, 6 bytes
    s_xid = millis() * 2654435761u + 0x5249u;
    b[4] = s_xid >> 24; b[5] = s_xid >> 16; b[6] = s_xid >> 8; b[7] = s_xid;
    if (broadcast) b[10] = 0x80;                   // "answer by broadcast"
    memcpy(&b[28], s_mac, 6);
    b[236] = 0x63; b[237] = 0x82; b[238] = 0x53; b[239] = 0x63;
    uint8_t *o = &b[240];
    *o++ = 53; *o++ = 1; *o++ = 1;                                   // DISCOVER
    *o++ = 61; *o++ = 7; *o++ = 1; memcpy(o, s_mac, 6); o += 6;      // client id: Ethernet + MAC
    *o++ = 12; *o++ = HOST; memcpy(o, host, HOST); o += HOST;        // host name
    *o++ = 57; *o++ = 2; *o++ = 0x05; *o++ = 0xDC;                   // max message 1500
    *o++ = 55; *o++ = 4; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 51;    // mask, router, DNS, lease time
    *o++ = 255;

    uint8_t *udp = &f[34];
    const uint16_t ulen = static_cast<uint16_t>(8 + DHCP);
    udp[1] = 68; udp[3] = 67;                      // port 68 to port 67
    udp[4] = ulen >> 8; udp[5] = ulen & 0xFF;
    // UDP checksum over the pseudo header (0.0.0.0 -> 255.255.255.255, UDP, length) and the datagram.
    uint32_t s = 0xFFFF + 0xFFFF + 17 + ulen;
    uint16_t uc = fold(sum16(udp, ulen, s));
    if (uc == 0) uc = 0xFFFF;
    udp[6] = uc >> 8; udp[7] = uc & 0xFF;

    uint8_t *ip = &f[14];
    ip[0] = 0x45;
    const uint16_t total = static_cast<uint16_t>(20 + 8 + DHCP);
    ip[2] = total >> 8; ip[3] = total & 0xFF;
    ip[4] = 0x12; ip[5] = 0x34;
    ip[8] = 64; ip[9] = 17;                        // TTL, UDP; source 0.0.0.0
    memset(&ip[16], 0xFF, 4);                      // to 255.255.255.255
    const uint16_t check = fold(sum16(ip, 20, 0));
    ip[10] = check >> 8; ip[11] = check & 0xFF;

    s_dhcp_wait = true;
    ++s_stats.dhcp_sent;
    return send(f, sizeof(f));
}

bool probe(const uint8_t target_ip[4]) {
    uint8_t f[42];
    memset(f, 0, sizeof(f));
    memset(&f[0], 0xFF, 6);            // to everyone
    memcpy(&f[6], s_mac, 6);           // from us
    f[12] = 0x08; f[13] = 0x06;        // ARP
    f[15] = 0x01;                      // hardware type Ethernet (0x0001)
    f[16] = 0x08; f[17] = 0x00;        // protocol IPv4
    f[18] = 6; f[19] = 4;
    f[21] = 1;                         // request
    memcpy(&f[22], s_mac, 6);          // sender MAC
    // sender IP 0.0.0.0: a probe, so no one learns an address we do not own yet
    memcpy(&f[38], target_ip, 4);      // target IP
    memcpy(s_probe_ip, target_ip, 4);
    s_probe_wait = true;
    ++s_stats.probes;
    return send(f, sizeof(f));
}

}  // namespace EthFrames
