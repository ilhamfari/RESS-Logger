#include "ethernet.h"
#include "w5500_port.h"
#include "settings_store.h"
#include "health.h"
#include "ress_util.h"
#include "trace.h"
#include "eth_raw.h"
#include "eth_bridge.h"
#include "iwdg.h"
#include "dhcp.h"
#include <stdio.h>
#include <string.h>

#define ETH_DHCP_SOCKET     7U       /* the last socket; 0..6 are for the web tunnel */
#define ETH_POLL_MS         1000U    /* link check and DHCP clock */
#define ETH_LINK_STABLE_MS  2000U    /* the link must stay up this long before we start */
#define ETH_CHIP_RETRY_MS   10000U
#define ETH_DHCP_WAIT_MS    15000U   /* then the static address, if there is one */
/* The DHCP client keeps socket 7 open on UDP port 68. While it is open the chip answers DHCP frames
 * itself and does NOT hand them to the raw socket, so the ESP32 never sees its own DHCP answers.
 * So the client is stopped once the address is in, and run again from time to time to renew it. */
#define ETH_DHCP_RENEW_MS   (20UL * 60UL * 1000UL)

static Eth_Config_t s_cfg;
static Eth_Info_t s_info;
/* The DHCP library reads a whole received packet into this buffer, as long as the
 * W5500 holds it: up to the 2 KB socket buffer, not only its own 548-byte message. */
static uint8_t s_dhcp_buf[2048 + 16];
static uint32_t s_t_chip, s_t_poll, s_t_link_since, s_t_dhcp_start;
static bool s_chip_tried;
static bool s_dhcp_active;
static bool s_conflict;      /* set inside DHCP_run(), handled right after it */
static bool s_dhcp_leased;   /* set by the DHCP callback: stop the client after DHCP_run() */
static uint32_t s_t_lease;   /* when the address was taken */
static void (*s_link_lost_hook)(void);

/* ---- raw frames (bridge stage 1) ---- */
#define ETH_RAW_POLL_MS     1U      /* look every millisecond at most */
#define ETH_RAW_PER_PASS    4U      /* frames per main-loop pass: keeps the pass short */
static Eth_RawStats_t s_raw;
static bool s_raw_on = true;
static uint32_t s_raw_poll;
static uint8_t s_raw_buf[ETH_RAW_MAX_FRAME];
static bool (*s_frame_sink)(const uint8_t *frame, uint16_t len);

static void RawOpen(void)
{
    if (!s_raw_on || s_raw.open) return;
    s_raw.open = W5500_RawOpen();
    if (!s_raw.open) RESS_LOG("ETH", "raw frame socket did not open");
}

static void RawClose(void)
{
    if (s_raw.open) W5500_RawClose();
    s_raw.open = false;
}

static void RawPoll(uint32_t now)
{
    if (!s_raw.open || (now - s_raw_poll) < ETH_RAW_POLL_MS) return;
    s_raw_poll = now;
    for (uint8_t i = 0U; i < ETH_RAW_PER_PASS; i++)
    {
        uint16_t waiting = 0U;
        int n = W5500_RawRead(s_raw_buf, sizeof(s_raw_buf), &waiting);
        if (i == 0U) EthRaw_Backlog(&s_raw, waiting);
        if (n == 0) break;
        if (n < 0) { s_raw.bad++; continue; }
        (void)EthRaw_Count(&s_raw, s_raw_buf, (uint16_t)n, s_info.mac);

        EthBridge_Look(s_raw_buf, (uint16_t)n);

        /* Stage 2: the frames meant for the ESP32 go over the UART. */
        if (s_frame_sink != NULL && EthBridge_Active(now))
        {
            EthBridge_Stats_t *b = EthBridge_Stats();
            if (!EthBridge_Wanted(s_raw_buf, (uint16_t)n)) b->ignored++;
            else if (s_frame_sink(s_raw_buf, (uint16_t)n)) b->to_esp++;
            else b->esp_fail++;
        }
    }
}

void Eth_SetFrameSink(bool (*sink)(const uint8_t *frame, uint16_t len))
{
    s_frame_sink = sink;
}

bool Eth_RawSend(const uint8_t *frame, uint16_t len)
{
    if (!s_raw.open) return false;
    HAL_IWDG_Refresh(&hiwdg);
    return W5500_RawWrite(frame, len);
}

/* ------------------------------------------------------------------------- */
/* Setting                                                                    */
/* ------------------------------------------------------------------------- */

void Eth_ConfigDefaults(Eth_Config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode = ETH_MODE_DHCP;
}

static bool IsZero(const uint8_t *a)
{
    return (a[0] | a[1] | a[2] | a[3]) == 0U;
}

static uint32_t Be32(const uint8_t *a)
{
    return ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
}

bool Eth_ConfigValid(const Eth_Config_t *cfg, const char **why)
{
    const char *dummy;
    if (why == NULL) why = &dummy;
    *why = "";

    if (cfg->mode > ETH_MODE_STATIC) { *why = "unknown mode"; return false; }
    if (IsZero(cfg->ip) && IsZero(cfg->mask) && IsZero(cfg->gw) && IsZero(cfg->dns) &&
        cfg->mode == ETH_MODE_DHCP)
    {
        return true;        /* DHCP only, no fallback address */
    }
    uint32_t ip = Be32(cfg->ip), mask = Be32(cfg->mask), gw = Be32(cfg->gw);
    if (cfg->ip[0] == 0U || cfg->ip[0] == 127U || cfg->ip[0] > 223U) { *why = "address is not usable"; return false; }
    if (mask == 0U || (~mask & (~mask + 1U)) != 0U || mask == 0xFFFFFFFFUL) { *why = "subnet mask is not valid"; return false; }
    if ((ip & ~mask) == 0U || (ip & ~mask) == ~mask) { *why = "address is the network or broadcast address"; return false; }
    if (!IsZero(cfg->gw))
    {
        if ((gw & mask) != (ip & mask) || gw == ip || (gw & ~mask) == 0U || (gw & ~mask) == ~mask)
        {
            *why = "gateway must be another address in the same network";
            return false;
        }
    }
    return true;
}

static bool HasStatic(void)
{
    return !IsZero(s_cfg.ip);
}

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* ------------------------------------------------------------------------- */

/* Locally administered address made from the unique chip number: the same
 * board always gets the same MAC, and two boards never share one. */
static void MakeMac(uint8_t mac[6])
{
    uint32_t uid[3] = { HAL_GetUIDw0(), HAL_GetUIDw1(), HAL_GetUIDw2() };
    uint32_t h = 2166136261UL;
    const uint8_t *p = (const uint8_t *)uid;
    for (uint8_t i = 0U; i < sizeof(uid); i++) h = (h ^ p[i]) * 16777619UL;
    mac[0] = 0x02U;         /* locally administered, unicast */
    mac[1] = 0x52U;
    mac[2] = (uint8_t)(h >> 24);
    mac[3] = (uint8_t)(h >> 16);
    mac[4] = (uint8_t)(h >> 8);
    mac[5] = (uint8_t)h;
}

static void SetChipAddress(const uint8_t ip[4], const uint8_t mask[4], const uint8_t gw[4],
                           const uint8_t dns[4], bool dhcp)
{
    wiz_NetInfo ni;
    memset(&ni, 0, sizeof(ni));
    memcpy(ni.mac, s_info.mac, 6);
    memcpy(ni.ip, ip, 4);
    memcpy(ni.sn, mask, 4);
    memcpy(ni.gw, gw, 4);
    memcpy(ni.dns, dns, 4);
    ni.dhcp = dhcp ? NETINFO_DHCP : NETINFO_STATIC;
    W5500_Select(W5500_LAN);
    wizchip_setnetinfo(&ni);
}

static void ClearAddress(void)
{
    static const uint8_t zero[4] = { 0, 0, 0, 0 };
    SetChipAddress(zero, zero, zero, zero, false);
    memset(s_info.ip, 0, 4);
    memset(s_info.mask, 0, 4);
    memset(s_info.gw, 0, 4);
    memset(s_info.dns, 0, 4);
    s_info.fallback = false;
}

static void StopDhcp(void)
{
    if (s_dhcp_active)
    {
        W5500_Select(W5500_LAN);
        DHCP_stop();
        s_dhcp_active = false;
    }
}

static void ApplyStatic(bool fallback)
{
    Trace_Mark(TR_ETH_STATIC);
    SetChipAddress(s_cfg.ip, s_cfg.mask, s_cfg.gw, s_cfg.dns, false);
    memcpy(s_info.ip, s_cfg.ip, 4);
    memcpy(s_info.mask, s_cfg.mask, 4);
    memcpy(s_info.gw, s_cfg.gw, 4);
    memcpy(s_info.dns, s_cfg.dns, 4);
    s_info.state = ETH_UP_STATIC;
    s_info.fallback = fallback;
    RESS_LOG("ETH", "static address %u.%u.%u.%u%s", s_info.ip[0], s_info.ip[1], s_info.ip[2], s_info.ip[3],
             fallback ? " (no answer from DHCP)" : "");
}

static void StartDhcp(void)
{
    ClearAddress();
    W5500_Select(W5500_LAN);
    Trace_Mark(TR_ETH_DHCP_START);
    DHCP_init(ETH_DHCP_SOCKET, s_dhcp_buf);
    s_dhcp_active = true;
    s_dhcp_leased = false;
    s_t_dhcp_start = HAL_GetTick();
    s_info.state = ETH_DHCP;
}

/* Renew the address: the same request again, the state stays "connected". The chip address is blank
 * for the second this takes. */
static void RenewDhcp(void)
{
    W5500_Select(W5500_LAN);
    DHCP_init(ETH_DHCP_SOCKET, s_dhcp_buf);
    s_dhcp_active = true;
    s_dhcp_leased = false;
    s_t_dhcp_start = HAL_GetTick();
}

static void StartNetwork(void)
{
    RawOpen();
    if (s_cfg.mode == ETH_MODE_STATIC && HasStatic())
    {
        ApplyStatic(false);
    }
    else
    {
        RESS_LOG("ETH", "link up, asking the router for an address");
        StartDhcp();
    }
}

static void LinkLost(void)
{
    Trace_Mark(TR_ETH_LINK_LOST);
    RESS_LOG("ETH", "link down");
    StopDhcp();
    RawClose();
    ClearAddress();
    s_info.state = ETH_NO_LINK;
    s_t_link_since = 0U;
    if (s_link_lost_hook != NULL) s_link_lost_hook();
}

static void OnDhcpAssign(void)
{
    Trace_Mark(TR_ETH_ASSIGN);
    uint8_t ip[4], mask[4], gw[4], dns[4];
    getIPfromDHCP(ip);
    getSNfromDHCP(mask);
    getGWfromDHCP(gw);
    getDNSfromDHCP(dns);
    SetChipAddress(ip, mask, gw, dns, true);
    memcpy(s_info.ip, ip, 4);
    memcpy(s_info.mask, mask, 4);
    memcpy(s_info.gw, gw, 4);
    memcpy(s_info.dns, dns, 4);
    s_info.state = ETH_UP_DHCP;
    s_info.fallback = false;
    s_dhcp_leased = true;
    RESS_LOG("ETH", "address from the router: %u.%u.%u.%u gateway %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3],
             gw[0], gw[1], gw[2], gw[3]);
}

static void OnDhcpConflict(void)
{
    s_conflict = true;
}

/* ------------------------------------------------------------------------- */
/* Public                                                                     */
/* ------------------------------------------------------------------------- */

void Eth_Init(void)
{
    memset(&s_info, 0, sizeof(s_info));
    memset(&s_raw, 0, sizeof(s_raw));
    s_raw_on = true;
    EthBridge_Init();
    Eth_ConfigDefaults(&s_cfg);
    Eth_Config_t stored;
    if (Settings_LoadEth(&stored) && Eth_ConfigValid(&stored, NULL)) s_cfg = stored;
    MakeMac(s_info.mac);
    s_info.state = ETH_NO_CHIP;
    s_chip_tried = false;
    s_dhcp_active = false;
    reg_dhcp_cbfunc(OnDhcpAssign, OnDhcpAssign, OnDhcpConflict);
}

static bool InitChip(void)
{
    wiz_NetInfo ni;
    memset(&ni, 0, sizeof(ni));
    memcpy(ni.mac, s_info.mac, 6);
    ni.dhcp = NETINFO_STATIC;
    return W5500_HardInit(W5500_LAN, &ni) != 0U;
}

void Eth_Process(void)
{
    uint32_t now = HAL_GetTick();
    W5500_BeginBusy();

    if (s_info.state == ETH_NO_CHIP)
    {
        Trace_Mark(TR_ETH_CHIP_INIT);
        if (s_chip_tried && (now - s_t_chip) < ETH_CHIP_RETRY_MS) return;
        s_chip_tried = true;
        s_t_chip = now;
        if (InitChip())
        {
            Trace_Mark(TR_ETH_CHIP_OK);
            Health_Ok(HC_ETH);
            s_info.state = ETH_NO_LINK;
            s_t_link_since = 0U;
            RESS_LOG("ETH", "W5500 found, MAC %02X:%02X:%02X:%02X:%02X:%02X", s_info.mac[0], s_info.mac[1],
                     s_info.mac[2], s_info.mac[3], s_info.mac[4], s_info.mac[5]);
        }
        else
        {
            Health_Report(HC_ETH, 1U, "W5500 not found");
        }
        return;
    }

    if ((now - s_t_poll) >= ETH_POLL_MS)
    {
        s_t_poll = now;
        Trace_Mark(TR_ETH_POLL);
        W5500_Select(W5500_LAN);
        if (getVERSIONR() != 0x04U)         /* the chip stopped answering */
        {
            if (s_info.state != ETH_NO_LINK) LinkLost();
            s_info.link = false;
            s_info.state = ETH_NO_CHIP;
            s_chip_tried = false;
            Health_Report(HC_ETH, 1U, "W5500 stopped answering");
            return;
        }
        s_info.link = (wizphy_getphylink() == PHY_LINK_ON);
        if (s_dhcp_active) DHCP_time_handler();

        switch (s_info.state)
        {
        case ETH_NO_LINK:
            if (!s_info.link)
            {
                s_t_link_since = 0U;
            }
            else if (s_t_link_since == 0U)
            {
                s_t_link_since = now | 1U;
            }
            else if ((now - s_t_link_since) >= ETH_LINK_STABLE_MS)
            {
                s_t_link_since = 0U;
                StartNetwork();
            }
            break;

        case ETH_DHCP:
            if (!s_info.link) LinkLost();
            else if ((now - s_t_dhcp_start) >= ETH_DHCP_WAIT_MS && HasStatic())
            {
                StopDhcp();
                ApplyStatic(true);
            }
            break;

        case ETH_UP_DHCP:
            if (!s_info.link) LinkLost();
            else if (!s_dhcp_active && (now - s_t_lease) >= ETH_DHCP_RENEW_MS) RenewDhcp();
            break;

        case ETH_UP_STATIC:
            if (!s_info.link) LinkLost();
            break;

        default:
            break;
        }
    }

    RawPoll(now);

    if (s_dhcp_active && (s_info.state == ETH_DHCP || s_info.state == ETH_UP_DHCP))
    {
        W5500_Select(W5500_LAN);
        Trace_Mark(TR_ETH_DHCP_RUN);
        uint8_t r = DHCP_run();
        Trace_Mark(TR_ETH_DHCP_DONE);
        if (r == DHCP_FAILED)
        {
            if (HasStatic())
            {
                StopDhcp();
                ApplyStatic(true);
            }
            else if (s_info.state == ETH_UP_DHCP)
            {
                RESS_LOG("ETH", "lease lost: asking again");
                StartDhcp();
            }
        }
        if (s_dhcp_leased && s_info.state == ETH_UP_DHCP)
        {
            s_dhcp_leased = false;
            StopDhcp();                 /* frees socket 7: DHCP answers for the ESP32 now reach the raw socket */
            s_t_lease = now;
        }
        if (s_conflict)
        {
            s_conflict = false;
            RESS_LOG("ETH", "address conflict: starting again");
            LinkLost();     /* the link is still up: it starts again after the stable time */
        }
    }
}

bool Eth_IsUp(void)
{
    return s_info.state == ETH_UP_DHCP || s_info.state == ETH_UP_STATIC;
}

void Eth_GetInfo(Eth_Info_t *info)
{
    *info = s_info;
}

void Eth_GetConfig(Eth_Config_t *cfg)
{
    *cfg = s_cfg;
}

bool Eth_SetConfig(const Eth_Config_t *cfg, const char **why)
{
    if (!Eth_ConfigValid(cfg, why)) return false;
    if (!Settings_SaveEth(cfg))
    {
        if (why != NULL) *why = "could not store the setting";
        return false;
    }
    s_cfg = *cfg;
    if (s_info.state != ETH_NO_CHIP && s_info.state != ETH_NO_LINK)
    {
        LinkLost();                 /* the link is up: start again with the new setting */
        s_t_link_since = (HAL_GetTick() - ETH_LINK_STABLE_MS) | 1U;
    }
    return true;
}

void Eth_GetRaw(Eth_RawStats_t *stats)
{
    *stats = s_raw;
}

void Eth_SetRaw(bool on)
{
    s_raw_on = on;
    if (!on) RawClose();
    else if (Eth_IsUp() || s_info.state == ETH_DHCP) RawOpen();
}

const char *Eth_StateText(Eth_State_t state)
{
    switch (state)
    {
    case ETH_NO_CHIP:   return "no W5500";
    case ETH_NO_LINK:   return "no cable";
    case ETH_DHCP:      return "waiting for DHCP";
    case ETH_UP_DHCP:   return "connected (DHCP)";
    case ETH_UP_STATIC: return "connected (static)";
    default:            return "?";
    }
}

void Eth_SetLinkLostHook(void (*hook)(void))
{
    s_link_lost_hook = hook;
}

void Eth_Print(void)
{
    printf("\r\nETHERNET:\r\n");
    printf("  State  : %s%s\r\n", Eth_StateText(s_info.state), s_info.fallback ? " (DHCP had no answer)" : "");
    printf("  Link   : %s\r\n", s_info.link ? "up" : "down");
    printf("  MAC    : %02X:%02X:%02X:%02X:%02X:%02X\r\n", s_info.mac[0], s_info.mac[1], s_info.mac[2],
           s_info.mac[3], s_info.mac[4], s_info.mac[5]);
    printf("  IP     : %u.%u.%u.%u   mask %u.%u.%u.%u\r\n", s_info.ip[0], s_info.ip[1], s_info.ip[2], s_info.ip[3],
           s_info.mask[0], s_info.mask[1], s_info.mask[2], s_info.mask[3]);
    printf("  Gateway: %u.%u.%u.%u   DNS %u.%u.%u.%u\r\n", s_info.gw[0], s_info.gw[1], s_info.gw[2], s_info.gw[3],
           s_info.dns[0], s_info.dns[1], s_info.dns[2], s_info.dns[3]);
    printf("  Setting: %s", s_cfg.mode == ETH_MODE_STATIC ? "static only" : "DHCP");
    if (HasStatic())
    {
        printf(", %s %u.%u.%u.%u mask %u.%u.%u.%u gw %u.%u.%u.%u dns %u.%u.%u.%u",
               s_cfg.mode == ETH_MODE_STATIC ? "address" : "fallback", s_cfg.ip[0], s_cfg.ip[1], s_cfg.ip[2],
               s_cfg.ip[3], s_cfg.mask[0], s_cfg.mask[1], s_cfg.mask[2], s_cfg.mask[3], s_cfg.gw[0], s_cfg.gw[1],
               s_cfg.gw[2], s_cfg.gw[3], s_cfg.dns[0], s_cfg.dns[1], s_cfg.dns[2], s_cfg.dns[3]);
    }
    printf("\r\n  Raw frames (bridge stage 1): %s\r\n", s_raw.open ? "socket open" : (s_raw_on ? "closed (no link)" : "switched off"));
    printf("    seen %lu frames, %lu bytes; for this STM32 %lu, broadcast %lu, multicast %lu, other station %lu\r\n",
           (unsigned long)s_raw.frames, (unsigned long)s_raw.bytes, (unsigned long)s_raw.to_us,
           (unsigned long)s_raw.broadcast, (unsigned long)s_raw.multicast, (unsigned long)s_raw.other_unicast);
    printf("    ARP %lu, IPv4 %lu, IPv6 %lu, other %lu; damaged %lu; most waiting in the chip %u of %u bytes, nearly full %lu times\r\n",
           (unsigned long)s_raw.arp, (unsigned long)s_raw.ipv4, (unsigned long)s_raw.ipv6,
           (unsigned long)s_raw.other_type, (unsigned long)s_raw.bad, (unsigned)s_raw.max_backlog,
           (unsigned)ETH_RAW_BUF_SIZE, (unsigned long)s_raw.near_full);

    const EthBridge_Stats_t *b = EthBridge_Stats();
    uint8_t em[6];
    if (EthBridge_GetMac(em))
    {
        printf("  Bridge to the ESP32 (stage 2): %s, its MAC %02X:%02X:%02X:%02X:%02X:%02X\r\n",
               EthBridge_Active(HAL_GetTick()) ? "active" : "ESP32 silent", em[0], em[1], em[2], em[3], em[4], em[5]);
    }
    else
    {
        printf("  Bridge to the ESP32 (stage 2): waiting for the ESP32 to report its MAC\r\n");
    }
    printf("    seen on the cable: for the ESP32's MAC %lu, DHCP answers %lu\r\n", (unsigned long)b->seen_for_esp,
           (unsigned long)b->seen_dhcp);
    printf("    to the ESP32 %lu (failed %lu), held back %lu; from the ESP32 %lu: on the cable %lu, not sent %lu, bad %lu; UART bytes lost %lu\r\n",
           (unsigned long)b->to_esp, (unsigned long)b->esp_fail, (unsigned long)b->ignored,
           (unsigned long)b->from_esp, (unsigned long)b->to_wire, (unsigned long)b->wire_fail,
           (unsigned long)b->bad_frame, (unsigned long)b->uart_lost);
    printf("\r\n  Commands: ETH, ETH DHCP, ETH STATIC <ip> <mask> <gw> [dns], ETH FALLBACK <ip> <mask> <gw> [dns]\r\n");
}

#define IP_FMT "%u.%u.%u.%u"
#define IP_ARG(a) (unsigned)(a)[0], (unsigned)(a)[1], (unsigned)(a)[2], (unsigned)(a)[3]

size_t Eth_FormatStatus(char *text, size_t size)
{
    int n = snprintf(text, size,
                     "ETH,%u,%u,%u,%u," IP_FMT "," IP_FMT "," IP_FMT "," IP_FMT "," IP_FMT "," IP_FMT "," IP_FMT ","
                     IP_FMT ",%02X%02X%02X%02X%02X%02X",
                     (unsigned)s_info.state, s_info.link ? 1U : 0U, s_info.fallback ? 1U : 0U, (unsigned)s_cfg.mode,
                     IP_ARG(s_info.ip), IP_ARG(s_info.mask), IP_ARG(s_info.gw), IP_ARG(s_info.dns),
                     IP_ARG(s_cfg.ip), IP_ARG(s_cfg.mask), IP_ARG(s_cfg.gw), IP_ARG(s_cfg.dns),
                     s_info.mac[0], s_info.mac[1], s_info.mac[2], s_info.mac[3], s_info.mac[4], s_info.mac[5]);
    return (n > 0 && (size_t)n < size) ? (size_t)n : 0U;
}

size_t Eth_FormatStatSuffix(char *text, size_t size)
{
    int n = snprintf(text, size, ",%u," IP_FMT, (unsigned)s_info.state, IP_ARG(s_info.ip));
    return (n > 0 && (size_t)n < size) ? (size_t)n : 0U;
}
