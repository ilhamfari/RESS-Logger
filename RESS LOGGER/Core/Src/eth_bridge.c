#include "eth_bridge.h"
#include <string.h>

static EthBridge_Stats_t s_stats;
static uint8_t s_mac[6];
static bool s_mac_known;
static uint32_t s_mac_tick;

void EthBridge_Init(void)
{
    memset(&s_stats, 0, sizeof(s_stats));
    memset(s_mac, 0, sizeof(s_mac));
    s_mac_known = false;
    s_mac_tick = 0U;
}

void EthBridge_SetMac(const uint8_t mac[6], uint32_t now_ms)
{
    memcpy(s_mac, mac, 6U);
    s_mac_known = true;
    s_mac_tick = now_ms;
}

bool EthBridge_Active(uint32_t now_ms)
{
    return s_mac_known && (uint32_t)(now_ms - s_mac_tick) < ETH_BRIDGE_MAC_TIMEOUT;
}

bool EthBridge_GetMac(uint8_t mac[6])
{
    if (s_mac_known) memcpy(mac, s_mac, 6U);
    return s_mac_known;
}

EthBridge_Stats_t *EthBridge_Stats(void)
{
    return &s_stats;
}

/* The UDP destination port of an IPv4 UDP frame; 0 for anything else. */
static uint16_t UdpPort(const uint8_t *f, uint16_t len)
{
    if (len < 14U + 20U + 8U || f[12] != 0x08U || f[13] != 0x00U) return 0U;
    uint16_t ihl = (uint16_t)((f[14] & 0x0FU) * 4U);
    if (ihl < 20U || len < 14U + ihl + 8U || f[23] != 17U) return 0U;
    return (uint16_t)((f[14U + ihl + 2U] << 8) | f[14U + ihl + 3U]);
}

/* IPv4 UDP to port 68 (a DHCP answer), whatever the address. */
static bool IsDhcpAnswer(const uint8_t *f, uint16_t len)
{
    return UdpPort(f, len) == 68U;
}

/* mDNS (ress-gateway.local): to 224.0.0.251, MAC 01:00:5E:00:00:FB, UDP port 5353. */
static bool IsMdns(const uint8_t *f, uint16_t len)
{
    static const uint8_t group[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB };
    return memcmp(f, group, 6U) == 0 && UdpPort(f, len) == 5353U;
}

void EthBridge_Look(const uint8_t *f, uint16_t len)
{
    if (len < ETH_BRIDGE_MIN_FRAME) return;
    if (s_mac_known && memcmp(f, s_mac, 6U) == 0) s_stats.seen_for_esp++;
    if (IsDhcpAnswer(f, len)) s_stats.seen_dhcp++;
}

bool EthBridge_Wanted(const uint8_t *f, uint16_t len)
{
    if (len < ETH_BRIDGE_MIN_FRAME || len > ETH_BRIDGE_MAX_FRAME || !s_mac_known) return false;
    if (memcmp(f, s_mac, 6U) == 0) return true;                 /* meant for the ESP32 */
    if (IsMdns(f, len)) return true;                            /* "who is ress-gateway.local?" */

    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    if (memcmp(f, bcast, 6U) != 0) return false;                /* other multicast and other stations: no */

    uint16_t type = (uint16_t)((f[12] << 8) | f[13]);
    if (type == 0x0806U) return true;                           /* ARP */
    return IsDhcpAnswer(f, len);                                /* DHCP answer: UDP to port 68 */
}

static int HexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int EthBridge_HexToBytes(const char *hex, uint8_t *out, uint16_t capacity)
{
    uint16_t n = 0U;
    while (hex[0] != '\0')
    {
        int hi = HexValue(hex[0]);
        int lo = (hi < 0) ? -1 : HexValue(hex[1]);      /* hex[1] is only read after hex[0] is not the end */
        if (hi < 0 || lo < 0 || n >= capacity) return -1;
        out[n++] = (uint8_t)((hi << 4) | lo);
        hex += 2;
    }
    return (int)n;
}

void EthBridge_BytesToHex(const uint8_t *in, uint16_t len, char *out)
{
    static const char digits[] = "0123456789ABCDEF";
    for (uint16_t i = 0U; i < len; i++)
    {
        out[2U * i] = digits[in[i] >> 4];
        out[2U * i + 1U] = digits[in[i] & 0x0FU];
    }
    out[2U * len] = '\0';
}
