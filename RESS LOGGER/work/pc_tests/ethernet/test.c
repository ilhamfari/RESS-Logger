/* The real ethernet.c with a fake W5500, fake DHCP and a fake clock. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ethernet.h"
#include "eth_bridge.h"
#include "w5500_port.h"
#include "health.h"
#include "dhcp.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* ---- fake clock and chip ---- */
volatile uint8_t g_trace_ring[24];
volatile uint8_t g_trace_pos;
static uint32_t g_tick = 1000;
static uint8_t g_version = 0x04;          /* what the chip answers */
static int g_chip_ok = 1;                 /* W5500_HardInit succeeds */
static int g_link = 0;
static int g_hardinit_calls;
static unsigned g_health_reports, g_health_ok;
uint32_t HAL_GetTick(void) { return g_tick; }
uint32_t HAL_GetUIDw0(void) { return 0x11223344u; }
uint32_t HAL_GetUIDw1(void) { return 0x55667788u; }
uint32_t HAL_GetUIDw2(void) { return 0x99AABBCCu; }
void W5500_Select(W5500_Instance_t i) { (void)i; }
void W5500_BeginBusy(void) { }

/* ---- fake raw socket: frames are queued by the test ---- */
#define MAXQ 64
static uint8_t g_q[MAXQ][1600];
static int g_ql[MAXQ], g_qn, g_qread;
static int g_raw_open, g_raw_opens, g_raw_closes, g_raw_can_open = 1, g_raw_reads;
static uint16_t g_backlog_report;
bool W5500_RawOpen(void) { if (!g_raw_can_open) return false; g_raw_open = 1; g_raw_opens++; return true; }
void W5500_RawClose(void) { g_raw_open = 0; g_raw_closes++; }
int W5500_RawRead(uint8_t *buf, uint16_t cap, uint16_t *backlog)
{
    g_raw_reads++;
    if (backlog != NULL) *backlog = g_backlog_report;
    if (!g_raw_open || g_qread >= g_qn) return 0;
    int len = g_ql[g_qread];
    if (len < 0) { g_qread++; return -1; }              /* a damaged frame the port skipped */
    if (len > cap) { g_qread++; return -1; }
    memcpy(buf, g_q[g_qread++], (size_t)len);
    return len;
}
/* what the bridge sends on: to the ESP32 (sink) and to the cable */
static int g_sunk, g_sunk_len[16], g_sink_ok = 1, g_wired, g_wired_len, g_wire_ok = 1;
static uint8_t g_sunk_buf[16][1600];
int hiwdg;
static bool Sink(const uint8_t *f, uint16_t n)
{
    if (!g_sink_ok) return false;
    if (g_sunk < 16) { memcpy(g_sunk_buf[g_sunk], f, n); g_sunk_len[g_sunk] = n; }
    g_sunk++;
    return true;
}
bool W5500_RawWrite(const uint8_t *f, uint16_t n) { (void)f; if (!g_wire_ok) return false; g_wired++; g_wired_len = n; return true; }
static void QueueFrame(const uint8_t *dst, uint16_t type, int len)
{
    memset(g_q[g_qn], 0xA5, sizeof(g_q[g_qn]));
    memcpy(g_q[g_qn], dst, 6);
    memset(g_q[g_qn] + 6, 0x11, 6);
    g_q[g_qn][12] = (uint8_t)(type >> 8); g_q[g_qn][13] = (uint8_t)type;
    g_ql[g_qn++] = len;
}
uint8_t W5500_HardInit(W5500_Instance_t i, const wiz_NetInfo *n) { (void)i; (void)n; g_hardinit_calls++; return (uint8_t)g_chip_ok; }
uint8_t WIZCHIP_READ(uint32_t a) { (void)a; return g_version; }
void WIZCHIP_WRITE(uint32_t a, uint8_t b) { (void)a; (void)b; }
int8_t wizphy_getphylink(void) { return g_link ? PHY_LINK_ON : PHY_LINK_OFF; }
static wiz_NetInfo g_net;                 /* what was written to the chip */
static int g_net_writes;
void wizchip_setnetinfo(wiz_NetInfo *n) { g_net = *n; g_net_writes++; }
void Health_Report(HealthComp_t c, unsigned r, const char *d) { (void)c; (void)r; (void)d; g_health_reports++; }
void Health_Ok(HealthComp_t c) { (void)c; g_health_ok++; }

/* ---- fake settings storage ---- */
static Eth_Config_t g_stored;
static int g_have_stored, g_save_ok = 1;
bool Settings_LoadEth(Eth_Config_t *c) { if (!g_have_stored) return false; *c = g_stored; return true; }
bool Settings_SaveEth(const Eth_Config_t *c) { if (!g_save_ok) return false; g_stored = *c; g_have_stored = 1; return true; }

/* ---- fake DHCP: gives an address after 'g_dhcp_answer_ticks' seconds, or never (-1) ---- */
static void (*g_assign)(void), (*g_conflict)(void);
static int g_dhcp_active, g_dhcp_ticks, g_dhcp_answer_ticks = -1, g_dhcp_inits, g_dhcp_stops, g_assigned;
void reg_dhcp_cbfunc(void (*a)(void), void (*u)(void), void (*c)(void)) { g_assign = a; (void)u; g_conflict = c; }
void DHCP_init(uint8_t s, uint8_t *b) { (void)s; (void)b; g_dhcp_active = 1; g_dhcp_ticks = 0; g_assigned = 0; g_dhcp_inits++; }
void DHCP_stop(void) { g_dhcp_active = 0; g_dhcp_stops++; }
void DHCP_time_handler(void) { g_dhcp_ticks++; }
uint8_t DHCP_run(void)
{
    if (!g_dhcp_active) return DHCP_STOPPED;
    if (!g_assigned && g_dhcp_answer_ticks >= 0 && g_dhcp_ticks >= g_dhcp_answer_ticks) { g_assigned = 1; g_assign(); return DHCP_IP_ASSIGN; }
    return g_assigned ? DHCP_IP_LEASED : DHCP_RUNNING;
}
void getIPfromDHCP(uint8_t *ip) { static const uint8_t v[4] = { 192, 168, 1, 77 }; memcpy(ip, v, 4); }
void getGWfromDHCP(uint8_t *ip) { static const uint8_t v[4] = { 192, 168, 1, 1 }; memcpy(ip, v, 4); }
void getSNfromDHCP(uint8_t *ip) { static const uint8_t v[4] = { 255, 255, 255, 0 }; memcpy(ip, v, 4); }
void getDNSfromDHCP(uint8_t *ip) { static const uint8_t v[4] = { 8, 8, 8, 8 }; memcpy(ip, v, 4); }

static int g_lost_hook;
static void LostHook(void) { g_lost_hook++; }

static void Run(uint32_t ms) { for (uint32_t t = 0; t < ms; t += 10) { g_tick += 10; Eth_Process(); } }
static Eth_Info_t Info(void) { Eth_Info_t i; Eth_GetInfo(&i); return i; }
static void Reset(void)
{
    g_chip_ok = 1; g_version = 0x04; g_link = 0; g_dhcp_answer_ticks = -1; g_dhcp_active = 0; g_have_stored = 0;
    g_dhcp_inits = g_dhcp_stops = g_hardinit_calls = g_lost_hook = 0; g_health_reports = g_health_ok = 0;
    Eth_Init();
    Eth_SetLinkLostHook(LostHook);
}
static const Eth_Config_t *Static(uint8_t mode)
{
    static Eth_Config_t c;
    memset(&c, 0, sizeof(c));
    c.mode = mode;
    uint8_t ip[4] = { 192, 168, 1, 50 }, mask[4] = { 255, 255, 255, 0 }, gw[4] = { 192, 168, 1, 1 };
    memcpy(c.ip, ip, 4); memcpy(c.mask, mask, 4); memcpy(c.gw, gw, 4); memcpy(c.dns, gw, 4);
    return &c;
}

int main(void)
{
    Eth_Info_t i;

    /* the MAC comes from the chip number and is a local, unicast address */
    Reset();
    i = Info();
    CHECK(i.mac[0] == 0x02 && i.mac[1] == 0x52 && (i.mac[2] | i.mac[3] | i.mac[4] | i.mac[5]) != 0);
    uint8_t mac1[6]; memcpy(mac1, i.mac, 6);
    Eth_Init(); i = Info();
    CHECK(memcmp(mac1, i.mac, 6) == 0);

    /* no chip: an error, tried again every 10 s; no error for a missing cable */
    Reset();
    g_chip_ok = 0;
    Run(100);
    CHECK(Info().state == ETH_NO_CHIP && g_hardinit_calls == 1 && g_health_reports == 1);
    Run(9000);
    CHECK(g_hardinit_calls == 1);
    Run(1500);
    CHECK(g_hardinit_calls == 2);
    g_chip_ok = 1;
    Run(10500);
    CHECK(Info().state == ETH_NO_LINK && g_health_ok == 1);
    g_health_reports = 0;
    Run(20000);
    CHECK(Info().state == ETH_NO_LINK && g_health_reports == 0 && g_dhcp_inits == 0);   /* no cable is normal */
    printf("no chip is an error, no cable is not\n");

    /* cable in: DHCP starts only after the link was stable, then the router answers */
    Reset();
    Run(100);
    g_link = 1;
    g_dhcp_answer_ticks = 3;
    Run(1200);
    CHECK(Info().state == ETH_NO_LINK && g_dhcp_inits == 0);
    g_link = 0;                                  /* a short flap does not start anything */
    Run(1500);
    g_link = 1;
    Run(1000);
    CHECK(Info().state == ETH_NO_LINK && g_dhcp_inits == 0);
    Run(3000);
    CHECK(Info().state == ETH_DHCP && g_dhcp_inits == 1);
    Run(4000);
    i = Info();
    CHECK(i.state == ETH_UP_DHCP && Eth_IsUp() && i.link && !i.fallback);
    CHECK(i.ip[0] == 192 && i.ip[3] == 77 && i.gw[3] == 1 && i.mask[2] == 255 && i.dns[0] == 8);
    CHECK(g_net.ip[3] == 77 && g_net.dhcp == NETINFO_DHCP && memcmp(g_net.mac, i.mac, 6) == 0);
    printf("cable in -> DHCP -> connected\n");

    /* cable out: dropped, the hook runs; cable in again: starts again by itself */
    g_link = 0;
    Run(1200);
    i = Info();
    CHECK(i.state == ETH_NO_LINK && !Eth_IsUp() && i.ip[0] == 0 && g_lost_hook == 1 && g_dhcp_stops >= 1);
    CHECK(g_net.ip[0] == 0);
    g_link = 1;
    g_dhcp_answer_ticks = 1;
    Run(8000);
    CHECK(Info().state == ETH_UP_DHCP && g_dhcp_inits == 2);
    printf("cable out and in again ok\n");

    /* the router does not answer: DHCP only keeps waiting, with a fixed address as backup it is used */
    Reset();
    g_link = 1;
    Run(5000);
    CHECK(Info().state == ETH_DHCP);
    Run(40000);
    CHECK(Info().state == ETH_DHCP && !Eth_IsUp());                         /* no fixed address: keeps asking */
    const char *why = NULL;
    CHECK(Eth_SetConfig(Static(ETH_MODE_DHCP), &why));
    Run(1000);
    CHECK(Info().state == ETH_NO_LINK || Info().state == ETH_DHCP);
    Run(10000);
    CHECK(Info().state == ETH_DHCP);
    Run(8000);
    i = Info();
    CHECK(i.state == ETH_UP_STATIC && i.fallback && i.ip[3] == 50 && g_net.ip[3] == 50 && g_net.dhcp == NETINFO_STATIC);
    CHECK(g_dhcp_stops >= 1 && !g_dhcp_active);
    printf("no DHCP answer: the fixed address is used as backup\n");

    /* the router answers in time: the fixed address stays unused */
    Reset();
    g_have_stored = 1; g_stored = *Static(ETH_MODE_DHCP);
    Eth_Init();
    Eth_SetLinkLostHook(LostHook);
    g_link = 1; g_dhcp_answer_ticks = 4;
    Run(12000);
    i = Info();
    CHECK(i.state == ETH_UP_DHCP && i.ip[3] == 77 && !i.fallback);

    /* fixed address only: no DHCP at all; the stored setting is read at start */
    Reset();
    g_have_stored = 1; g_stored = *Static(ETH_MODE_STATIC);
    Eth_Init();
    g_link = 1;
    Run(6000);
    i = Info();
    CHECK(i.state == ETH_UP_STATIC && !i.fallback && g_dhcp_inits == 0 && i.ip[3] == 50);
    printf("fixed address only ok\n");

    /* changing the setting while connected starts the cycle again */
    Reset();
    g_link = 1; g_dhcp_answer_ticks = 1;
    Run(8000);
    CHECK(Info().state == ETH_UP_DHCP);
    CHECK(Eth_SetConfig(Static(ETH_MODE_STATIC), &why));
    Run(4000);
    CHECK(Info().state == ETH_UP_STATIC && Info().ip[3] == 50 && g_stored.mode == ETH_MODE_STATIC);
    Eth_Config_t cfg; Eth_GetConfig(&cfg);
    CHECK(cfg.mode == ETH_MODE_STATIC);

    /* setting checks */
    Eth_Config_t c = *Static(ETH_MODE_STATIC);
    CHECK(Eth_ConfigValid(&c, &why));
    c = *Static(ETH_MODE_STATIC); c.mask[2] = 0; c.mask[3] = 255; CHECK(!Eth_ConfigValid(&c, &why));       /* 255.255.0.255 */
    c = *Static(ETH_MODE_STATIC); c.gw[2] = 9; CHECK(!Eth_ConfigValid(&c, &why));                          /* gateway elsewhere */
    c = *Static(ETH_MODE_STATIC); c.ip[3] = 255; CHECK(!Eth_ConfigValid(&c, &why));                        /* broadcast */
    c = *Static(ETH_MODE_STATIC); c.ip[3] = 0; CHECK(!Eth_ConfigValid(&c, &why));                          /* network address */
    c = *Static(ETH_MODE_STATIC); c.ip[0] = 127; CHECK(!Eth_ConfigValid(&c, &why));
    c = *Static(ETH_MODE_STATIC); c.ip[0] = 224; CHECK(!Eth_ConfigValid(&c, &why));
    c = *Static(ETH_MODE_STATIC); memset(c.ip, 0, 4); CHECK(!Eth_ConfigValid(&c, &why));                   /* static needs an address */
    c = *Static(ETH_MODE_STATIC); c.gw[3] = 50; CHECK(!Eth_ConfigValid(&c, &why));                         /* gateway = own address */
    c = *Static(ETH_MODE_STATIC); memset(c.gw, 0, 4); CHECK(Eth_ConfigValid(&c, &why));                    /* no gateway: a closed network */
    c = *Static(ETH_MODE_DHCP); CHECK(Eth_ConfigValid(&c, &why));
    Eth_ConfigDefaults(&c); CHECK(Eth_ConfigValid(&c, &why));
    c.mode = 7; CHECK(!Eth_ConfigValid(&c, &why));
    g_save_ok = 0;
    CHECK(!Eth_SetConfig(Static(ETH_MODE_DHCP), &why) && why != NULL);                                     /* EEPROM write failed */
    g_save_ok = 1;
    printf("setting checks ok\n");

    /* the chip stops answering while connected */
    Reset();
    g_link = 1; g_dhcp_answer_ticks = 1;
    Run(8000);
    CHECK(Eth_IsUp());
    g_version = 0; g_chip_ok = 0;                  /* the real HardInit reads the version too */
    Run(1500);
    CHECK(Info().state == ETH_NO_CHIP && !Eth_IsUp() && g_health_reports >= 1);
    g_version = 0x04; g_chip_ok = 1;
    Run(12000);
    CHECK(Info().state == ETH_NO_LINK || Info().state == ETH_DHCP);

    /* text for the ESP32 */
    Reset();
    g_link = 1; g_dhcp_answer_ticks = 1;
    Run(8000);
    char text[220];
    CHECK(Eth_FormatStatus(text, sizeof(text)) > 0);
    static const char want[] = "ETH,3,1,0,0,192.168.1.77,255.255.255.0,192.168.1.1,8.8.8.8,0.0.0.0,";
    CHECK(strncmp(text, want, sizeof(want) - 1) == 0);
    CHECK(strlen(text) < 200 && strchr(text, '\n') == NULL);
    char tail[40];
    CHECK(Eth_FormatStatSuffix(tail, sizeof(tail)) > 0 && strcmp(tail, ",3,192.168.1.77") == 0);
    CHECK(Eth_FormatStatSuffix(tail, 5) == 0);                       /* too small: nothing half-written is reported as success */
    Eth_Print();

    /* raw frames: the socket follows the cable, frames are classified and counted */
    Reset();
    g_qn = g_qread = 0; g_raw_opens = g_raw_closes = g_raw_reads = 0; g_raw_open = 0; g_backlog_report = 0;
    {
        Eth_RawStats_t r;
        Eth_GetRaw(&r);
        CHECK(!r.open && r.frames == 0);
        g_link = 1; g_dhcp_answer_ticks = 1;
        Run(8000);
        Eth_GetRaw(&r);
        CHECK(r.open && g_raw_opens == 1 && Info().state == ETH_UP_DHCP);
        Eth_Info_t me = Info();
        const uint8_t bcast[6] = { 255, 255, 255, 255, 255, 255 }, mcast[6] = { 0x01, 0x00, 0x5E, 0, 0, 0xFB }, other[6] = { 2, 0x52, 9, 9, 9, 9 };
        QueueFrame(bcast, 0x0806, 60);                    /* ARP request */
        QueueFrame(me.mac, 0x0800, 74);                   /* ping to the STM32 */
        QueueFrame(mcast, 0x0800, 90);                    /* mDNS */
        QueueFrame(other, 0x0800, 1514);                  /* for another station */
        QueueFrame(bcast, 0x86DD, 100);                   /* IPv6 */
        QueueFrame(other, 0x88CC, 60);                    /* some other protocol */
        g_ql[g_qn] = 10; g_qn++;                          /* too short */
        g_ql[g_qn++] = -1;                                /* skipped by the port */
        Run(100);
        Eth_GetRaw(&r);
        CHECK(r.frames == 6 && r.bytes == 60 + 74 + 90 + 1514 + 100 + 60);
        CHECK(r.broadcast == 2 && r.to_us == 1 && r.multicast == 1 && r.other_unicast == 2);
        CHECK(r.arp == 1 && r.ipv4 == 3 && r.ipv6 == 1 && r.other_type == 1);
        CHECK(r.bad == 2);
        /* a backlog close to the chip's 8 KB is a warning; the largest value is kept */
        g_backlog_report = 5000; Run(20);
        g_backlog_report = 7900; Run(20);
        g_backlog_report = 100; Run(20);
        Eth_GetRaw(&r);
        CHECK(r.max_backlog == 7900 && r.near_full > 0);
        /* at most four frames per main-loop pass */
        g_qn = g_qread = 0;
        for (int i = 0; i < 20; i++) QueueFrame(bcast, 0x0806, 60);
        unsigned before = (unsigned)r.frames;
        g_tick += 10; Eth_Process();
        Eth_GetRaw(&r);
        CHECK(r.frames - before <= 4);
        Run(100);
        Eth_GetRaw(&r);
        CHECK(r.frames - before == 20);
        /* switched off: closed, nothing counted; on again: opens at once while connected */
        Eth_SetRaw(false);
        CHECK(!g_raw_open && g_raw_closes >= 1);
        QueueFrame(bcast, 0x0806, 60);
        Run(100);
        Eth_GetRaw(&r);
        CHECK(!r.open && r.frames - before == 20);
        Eth_SetRaw(true);
        CHECK(g_raw_open);
        /* cable out: closed; cable in: opened again */
        g_link = 0; Run(1500);
        CHECK(!g_raw_open);
        g_link = 1; Run(8000);
        CHECK(g_raw_open);
        /* the socket cannot open: reported, and everything else still works */
        g_link = 0; Run(1500);
        g_raw_can_open = 0; g_link = 1; g_dhcp_answer_ticks = 1; Run(8000);
        Eth_GetRaw(&r);
        CHECK(!r.open && Eth_IsUp());
        g_raw_can_open = 1;
    }
    printf("raw frames counted and classified ok\n");

    /* the DHCP client is stopped once the address is in (it would keep the DHCP answers away from the
     * raw socket, so from the ESP32), and run again every 20 minutes to renew the address */
    Reset();
    g_link = 1; g_dhcp_answer_ticks = 1;
    Run(8000);
    CHECK(Info().state == ETH_UP_DHCP && !g_dhcp_active && g_dhcp_stops == 1 && g_dhcp_inits == 1);
    Run(19 * 60 * 1000);
    CHECK(g_dhcp_inits == 1 && Info().state == ETH_UP_DHCP);
    Run(2 * 60 * 1000);
    CHECK(g_dhcp_inits == 2 && Info().state == ETH_UP_DHCP);     /* asked again */
    Run(8000);
    CHECK(!g_dhcp_active && g_dhcp_stops == 2 && Info().state == ETH_UP_DHCP && Info().ip[3] == 77);
    printf("DHCP client stopped after the lease, renewed after 20 minutes ok\n");

    /* bridge to the ESP32: which frames go over the UART, and frames the other way */
    Reset();
    g_qn = g_qread = 0; g_raw_open = 0;
    {
        const uint8_t esp[6] = { 0x24, 0x6F, 0x28, 0x11, 0x22, 0x33 };
        const uint8_t bcast[6] = { 255, 255, 255, 255, 255, 255 }, mcast[6] = { 0x01, 0x00, 0x5E, 0, 0, 0xFB };
        Eth_Info_t me;
        g_link = 1; g_dhcp_answer_ticks = 1;
        Eth_SetFrameSink(Sink);
        Run(8000);
        me = Info();
        CHECK(g_raw_open);
        EthBridge_Stats_t *b = EthBridge_Stats();

        /* the ESP32 has not reported its MAC: nothing is passed on */
        QueueFrame(esp, 0x0800, 100);
        QueueFrame(bcast, 0x0806, 60);
        Run(50);
        CHECK(g_sunk == 0 && b->to_esp == 0 && b->ignored == 0 && b->seen_for_esp == 0);

        /* it has: the frames meant for it are passed, the others are held back */
        EthBridge_SetMac(esp, g_tick);
        CHECK(EthBridge_Active(g_tick));
        g_sunk = 0;
        QueueFrame(esp, 0x0800, 100);                       /* unicast to the ESP32 */
        QueueFrame(bcast, 0x0806, 60);                      /* ARP request */
        QueueFrame(me.mac, 0x0800, 74);                     /* for the STM32 itself: it answers that */
        QueueFrame(mcast, 0x0800, 90);                      /* mDNS */
        QueueFrame(bcast, 0x0800, 200);                     /* broadcast, not DHCP (type 0x0800, filled with A5) */
        QueueFrame(bcast, 0x86DD, 100);
        Run(100);
        CHECK(g_sunk == 2 && b->to_esp == 2 && b->ignored == 4 && b->esp_fail == 0);
        CHECK(b->seen_for_esp == 1 && b->seen_dhcp == 0);
        CHECK(g_sunk_len[0] == 100 && g_sunk_len[1] == 60 && memcmp(g_sunk_buf[0], esp, 6) == 0);

        /* the UART is busy: counted */
        g_sink_ok = 0;
        QueueFrame(esp, 0x0800, 100);
        Run(50);
        CHECK(b->esp_fail == 1);
        g_sink_ok = 1;

        /* the ESP32 stops reporting: after 35 s nothing is passed on again */
        g_sunk = 0;
        Run(36000);
        CHECK(!EthBridge_Active(g_tick));
        QueueFrame(esp, 0x0800, 100);
        Run(50);
        CHECK(g_sunk == 0);

        /* the other way: a frame goes on the cable only while the socket is open */
        uint8_t frame[100];
        memset(frame, 0x5A, sizeof(frame));
        g_wire_ok = 1; g_wired = 0;
        CHECK(Eth_RawSend(frame, sizeof(frame)) && g_wired == 1 && g_wired_len == 100);
        g_wire_ok = 0;
        CHECK(!Eth_RawSend(frame, sizeof(frame)));
        g_wire_ok = 1;
        g_link = 0; Run(1500);
        CHECK(!g_raw_open);
        CHECK(!Eth_RawSend(frame, sizeof(frame)) && g_wired == 1);
    }
    printf("bridge to the ESP32 ok\n");

    /* the filter on its own: DHCP answers and the odd frame shapes */
    {
        const uint8_t esp[6] = { 0x24, 0x6F, 0x28, 0x11, 0x22, 0x33 };
        const uint8_t bc[6] = { 255, 255, 255, 255, 255, 255 };
        uint8_t f[400];
        EthBridge_Init();
        memset(f, 0, sizeof(f));
        memcpy(f, bc, 6); f[12] = 0x08; f[13] = 0x06;
        CHECK(!EthBridge_Wanted(f, 60));                    /* no MAC reported yet */
        EthBridge_SetMac(esp, 1000);
        CHECK(EthBridge_Wanted(f, 60));                     /* ARP */
        CHECK(!EthBridge_Wanted(f, 13));                    /* too short */
        CHECK(!EthBridge_Wanted(f, 1515));                  /* too long */
        f[12] = 0x08; f[13] = 0x00; f[14] = 0x45; f[23] = 17; f[14 + 20 + 2] = 0; f[14 + 20 + 3] = 68;
        CHECK(EthBridge_Wanted(f, 342));                    /* DHCP offer in a broadcast */
        f[14 + 20 + 3] = 67;
        CHECK(!EthBridge_Wanted(f, 342));                   /* a DHCP request from someone else */
        f[14 + 20 + 3] = 68; f[23] = 6;
        CHECK(!EthBridge_Wanted(f, 342));                   /* TCP */
        f[23] = 17; f[14] = 0x4F;                           /* header length 60: the port moves */
        CHECK(!EthBridge_Wanted(f, 342));
        f[14] = 0x45;
        CHECK(!EthBridge_Wanted(f, 14 + 20 + 7));           /* UDP header cut off */
        memcpy(f, esp, 6); f[12] = 0x88; f[13] = 0xCC;
        CHECK(EthBridge_Wanted(f, 60));                     /* anything for the ESP32's own MAC */

        /* multicast: only mDNS (ress-gateway.local) passes */
        {
            const uint8_t mdns[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB };
            const uint8_t ssdp[6] = { 0x01, 0x00, 0x5E, 0x7F, 0xFF, 0xFA };
            memset(f, 0, sizeof(f));
            memcpy(f, mdns, 6); f[12] = 0x08; f[13] = 0x00; f[14] = 0x45; f[23] = 17;
            f[14 + 20 + 2] = 0x14; f[14 + 20 + 3] = 0xE9;  /* port 5353 */
            CHECK(EthBridge_Wanted(f, 100));                /* mDNS question */
            f[14 + 20 + 3] = 0xEA;
            CHECK(!EthBridge_Wanted(f, 100));               /* same group, other port */
            f[14 + 20 + 3] = 0xE9; f[23] = 6;
            CHECK(!EthBridge_Wanted(f, 100));               /* not UDP */
            f[23] = 17; memcpy(f, ssdp, 6); f[14 + 20 + 2] = 0x07; f[14 + 20 + 3] = 0x6C;
            CHECK(!EthBridge_Wanted(f, 100));               /* SSDP (239.255.255.250:1900) */
            f[14 + 20 + 2] = 0x14; f[14 + 20 + 3] = 0xE9;
            CHECK(!EthBridge_Wanted(f, 100));               /* port 5353 to another group */
        }

        /* hex, both ways */
        uint8_t raw[8] = { 0x00, 0x0F, 0xA5, 0xFF, 1, 2, 3, 4 }, back[8];
        char hex[32];
        EthBridge_BytesToHex(raw, 8, hex);
        CHECK(strcmp(hex, "000FA5FF01020304") == 0);
        CHECK(EthBridge_HexToBytes(hex, back, 8) == 8 && memcmp(raw, back, 8) == 0);
        CHECK(EthBridge_HexToBytes("0f", back, 8) == 1 && back[0] == 0x0F);
        CHECK(EthBridge_HexToBytes("abc", back, 8) == -1);          /* odd length */
        CHECK(EthBridge_HexToBytes("0G", back, 8) == -1);
        CHECK(EthBridge_HexToBytes(hex, back, 7) == -1);            /* too little room */
        CHECK(EthBridge_HexToBytes("", back, 8) == 0);
    }
    printf("bridge filter and hex ok\n");

    printf("ethernet state machine ok\n");
    return 0;
}
