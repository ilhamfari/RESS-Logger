#include "esp_bridge.h"
#include "iwdg.h"
#include "ress_util.h"
#include "configurable_modbus.h"
#include "modbus_core.h"
#include "ress_sensors.h"
#include "ress_config.h"
#include "settings_store.h"
#include "trace.h"
#include "eth_bridge.h"
#include <stdlib.h>
#include <string.h>

/* The ring must hold what arrives while a long frame is being sent (a full Ethernet frame
 * takes 66 ms at 460800 baud, 3 KB of input): 8 KB is 180 ms. */
#define RX_RING_SIZE   8192U  /* power of 2 */
#define LINE_MAX_LEN   3200U  /* a whole Ethernet frame as hex text, plus the framing */
#define TX_BUF_SIZE    320U

static UART_HandleTypeDef  *s_huart;
static ESP_Handlers_t       s_h;

static uint8_t              s_rx_byte;
static uint8_t              s_ring[RX_RING_SIZE];
static volatile uint16_t    s_head;
static volatile uint16_t    s_tail;
static volatile uint32_t    s_overflow;

static char     s_line[LINE_MAX_LEN];
static uint16_t s_line_len;
static bool     s_in_frame;

static char     s_tx[TX_BUF_SIZE];
static ESP_EthHooks_t s_eth;
static ESP_NetInfo_t s_net;
static uint32_t s_net_tick;         /* 0 = nothing received */

/* ------------------------------------------------------------------------- */
/* Checksum / framing                                                         */
/* ------------------------------------------------------------------------- */

static uint8_t Xor(const char *s, size_t len)
{
    uint8_t x = 0;
    for (size_t i = 0; i < len; i++)
    {
        x ^= (uint8_t)s[i];
    }
    return x;
}

static bool s_quiet; /* suppresses the console copy of live-view frames */

static bool SendFrame(const char *payload)
{
    int n = snprintf(s_tx, sizeof(s_tx), "$%s*%02X\r\n", payload,
                     (unsigned)Xor(payload, strlen(payload)));
    if (n <= 0 || (size_t)n >= sizeof(s_tx))
    {
        RESS_LOG("ESP", "frame too long, dropped");
        return false;
    }

    HAL_IWDG_Refresh(&hiwdg);
    if (HAL_UART_Transmit(s_huart, (uint8_t *)s_tx, (uint16_t)n, 100U) != HAL_OK)
    {
        RESS_LOG("ESP", "TX failed");
        return false;
    }

    /* strip CRLF for the debug print. The value and point lines are left out:
     * a record has up to 256 of them and printing would stall the loop. */
    if (!s_quiet && strncmp(payload, "DATA,VAL", 8) != 0 && strcmp(payload, "ACK,CFGPT") != 0 &&
        strncmp(payload, "CFGR,PT", 7) != 0 && strncmp(payload, "BKD,", 4) != 0 &&
        strncmp(payload, "ACK,BKDAT", 9) != 0)
        RESS_LOG("ESP", "TX %.*s", n - 2, s_tx);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Ethernet frames for the ESP32 (bridge stage 2)                             */
/* ------------------------------------------------------------------------- */

static char    s_netf[2U * ETH_BRIDGE_MAX_FRAME + 32U];
static uint8_t s_netf_in[ETH_BRIDGE_MAX_FRAME];

/* $NETF,RX,<frame as hex>*XX: one frame from the cable to the ESP32. Not logged: there can be many. */
bool ESP_Bridge_SendEthFrame(const uint8_t *frame, uint16_t len)
{
    if (s_huart == NULL || len < ETH_BRIDGE_MIN_FRAME || len > ETH_BRIDGE_MAX_FRAME) return false;

    memcpy(s_netf, "$NETF,RX,", 9U);
    EthBridge_BytesToHex(frame, len, &s_netf[9]);
    size_t n = 9U + 2U * (size_t)len;
    uint8_t sum = Xor(&s_netf[1], n - 1U);
    n += (size_t)snprintf(&s_netf[n], 8U, "*%02X\r\n", (unsigned)sum);

    /* 46 characters per millisecond at 460800 baud; a long frame must not run into the limit. */
    HAL_IWDG_Refresh(&hiwdg);
    return HAL_UART_Transmit(s_huart, (uint8_t *)s_netf, (uint16_t)n, 100U + (uint32_t)(n / 30U)) == HAL_OK;
}

/* $NETF,TX,<frame as hex>: the ESP32 wants this frame on the cable. */
static void HandleNetFrame(const char *hex)
{
    EthBridge_Stats_t *b = EthBridge_Stats();
    int n = EthBridge_HexToBytes(hex, s_netf_in, sizeof(s_netf_in));
    if (n < (int)ETH_BRIDGE_MIN_FRAME)
    {
        b->bad_frame++;
        return;
    }
    b->from_esp++;
    if (s_eth.write_frame != NULL && s_eth.write_frame(s_netf_in, (uint16_t)n)) b->to_wire++;
    else b->wire_fail++;
}

/* $CMD,NETMAC,<12 hex digits>: the MAC address the ESP32 uses on the cable. Every heartbeat. */
static void HandleNetMac(const char *hex)
{
    uint8_t mac[6];
    if (EthBridge_HexToBytes(hex, mac, sizeof(mac)) == 6) EthBridge_SetMac(mac, HAL_GetTick());
}

/* ------------------------------------------------------------------------- */
/* Receive path                                                               */
/* ------------------------------------------------------------------------- */

static void StartRx(void)
{
    (void)HAL_UART_Receive_IT(s_huart, &s_rx_byte, 1);
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (s_huart != NULL && huart == s_huart)
    {
        uint16_t next = (uint16_t)((s_head + 1U) & (RX_RING_SIZE - 1U));
        if (next != s_tail)
        {
            s_ring[s_head] = s_rx_byte;
            s_head = next;
        }
        else
        {
            s_overflow++;
        }
        StartRx();
    }
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    if (s_huart != NULL && huart == s_huart)
    {
        __HAL_UART_CLEAR_OREFLAG(huart);
        huart->ErrorCode = HAL_UART_ERROR_NONE;
        StartRx();
    }
}

void ESP_Bridge_Init(UART_HandleTypeDef *huart, const ESP_Handlers_t *handlers)
{
    s_huart = huart;
    s_h = *handlers;
    s_head = s_tail = 0;
    s_line_len = 0;
    s_in_frame = false;

    /* Faster than the CubeMX default: a record can be 12 KB. */
    huart->Init.BaudRate = RESS_ESP_BAUD;
    if (HAL_UART_Init(huart) != HAL_OK) RESS_LOG("ESP", "cannot set USART2 baud rate");

    HAL_NVIC_SetPriority(USART2_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(USART2_IRQn);
    StartRx();

    RESS_LOG("ESP", "init: USART2 baud=%lu 8N1, IT receive, waiting for $REQ/$CMD/$ACK",
             (unsigned long)huart->Init.BaudRate);
}

/* ------------------------------------------------------------------------- */
/* "Test a request" from the web page                                         */
/* ------------------------------------------------------------------------- */

/* CMD,RAW,<id>,<channel 0..2>,<baud>,<format>,<request hex without CRC>
 * Only the read functions 01..04 are passed on: the web page has no login, so
 * a write here would let anyone on the network control the inverter. */
static void HandleRawRequest(char *tok[])
{
    static uint8_t rx[5U + 2U * CM_MAX_READ_REGS];
    static char reply[2U * sizeof(rx) + 24U];
    uint8_t tx[16];
    uint16_t rx_len = 0U;
    unsigned long id = strtoul(tok[2], NULL, 10);
    int n = MbCore_BuildRawRequest(tok[6], tx, sizeof(tx));
    uint16_t quantity = (n == 8) ? (uint16_t)(((uint16_t)tx[4] << 8) | tx[5]) : 0U;
    const char *error = NULL;

    if (n != 8 || tx[0] == 0U || tx[0] > 247U || tx[1] < 1U || tx[1] > 4U ||
        quantity == 0U || quantity > CM_MAX_READ_REGS)
    {
        error = "INVALID";
    }
    else if (!Modbus_SelectChannel((uint8_t)strtoul(tok[3], NULL, 10)))
    {
        error = "NOPORT";
    }
    else
    {
        Modbus_SetLineSettings((uint32_t)strtoul(tok[4], NULL, 10),
                               (ModbusFormat_t)strtoul(tok[5], NULL, 10));
        HAL_IWDG_Refresh(&hiwdg);
        if (Modbus_RawTransaction((uint8_t)strtoul(tok[3], NULL, 10), tx, (uint16_t)n,
                                  rx, sizeof(rx), &rx_len, 500U) != MB_OK)
        {
            error = "TIMEOUT";
        }
        HAL_IWDG_Refresh(&hiwdg);
    }

    if (error != NULL)
    {
        snprintf(reply, sizeof(reply), "ERR,RAW,%lu,%s", id, error);
    }
    else
    {
        int pos = snprintf(reply, sizeof(reply), "ACK,RAW,%lu,", id);
        for (uint16_t i = 0U; i < rx_len; i++)
        {
            pos += snprintf(&reply[pos], sizeof(reply) - (size_t)pos, "%02X", rx[i]);
        }
    }
    SendFrame(reply);
}

/* ------------------------------------------------------------------------- */
/* Backup copies and reading the setup back (for a new ESP32)                 */
/* ------------------------------------------------------------------------- */

static int HexToBytes(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = 0U;
    while (hex[0] != '\0' && hex[1] != '\0')
    {
        char pair[3] = { hex[0], hex[1], '\0' };
        char *end = NULL;
        unsigned long v = strtoul(pair, &end, 16);
        if (*end != '\0' || n >= cap) return -1;
        out[n++] = (uint8_t)v;
        hex += 2;
    }
    return (hex[0] == '\0') ? (int)n : -1;     /* an odd digit is an error */
}

static void BytesToHex(const uint8_t *data, size_t n, char *out)
{
    static const char h[] = "0123456789ABCDEF";
    for (size_t i = 0U; i < n; i++)
    {
        out[2U * i] = h[data[i] >> 4];
        out[2U * i + 1U] = h[data[i] & 0x0FU];
    }
    out[2U * n] = '\0';
}

static uint32_t FloatBits(float f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

/* CMD,BKPUT,<id>,<len>,<crc hex>,<stamp> then CMD,BKDAT,<id>,<offset>,<hex> ... then CMD,BKEND,<id> */
static void HandleBackup(char *tok[], size_t nt)
{
    char reply[48];
    uint8_t id = (uint8_t)strtoul(tok[2], NULL, 10);
    bool ok = false;

    if (strcmp(tok[1], "BKPUT") == 0 && nt >= 6U)
    {
        ok = Backup_Begin(id, (uint16_t)strtoul(tok[3], NULL, 10),
                          (uint32_t)strtoul(tok[4], NULL, 16), (uint32_t)strtoul(tok[5], NULL, 10));
        snprintf(reply, sizeof(reply), "%s,BKPUT,%u", ok ? "ACK" : "ERR", (unsigned)id);
    }
    else if (strcmp(tok[1], "BKDAT") == 0 && nt >= 5U)
    {
        uint8_t data[BACKUP_CHUNK];
        unsigned long offset = strtoul(tok[3], NULL, 10);
        int n = HexToBytes(tok[4], data, sizeof(data));
        ok = n > 0 && Backup_Write(id, (uint16_t)offset, data, (uint16_t)n);
        snprintf(reply, sizeof(reply), "%s,BKDAT,%u,%lu", ok ? "ACK" : "ERR", (unsigned)id, offset);
    }
    else if (strcmp(tok[1], "BKEND") == 0)
    {
        ok = Backup_End(id);
        snprintf(reply, sizeof(reply), "%s,BKEND,%u", ok ? "ACK" : "ERR", (unsigned)id);
    }
    else if (strcmp(tok[1], "BKINFO") == 0)
    {
        uint16_t len = 0U;
        uint32_t crc = 0U, stamp = 0U;
        if (!Backup_Info(id, &len, &crc, &stamp)) len = 0U;       /* length 0 = none */
        snprintf(reply, sizeof(reply), "BKI,%u,%u,%08lX,%lu", (unsigned)id, (unsigned)len,
                 (unsigned long)crc, (unsigned long)stamp);
        SendFrame(reply);
        return;
    }
    else if (strcmp(tok[1], "BKRD") == 0 && nt >= 4U)
    {
        uint8_t data[BACKUP_CHUNK];
        char payload[2U * BACKUP_CHUNK + 32U];
        uint16_t len = 0U;
        unsigned long offset = strtoul(tok[3], NULL, 10);
        if (Backup_Info(id, &len, NULL, NULL) && offset < len)
        {
            uint16_t n = (uint16_t)((len - offset) < BACKUP_CHUNK ? (len - offset) : BACKUP_CHUNK);
            if (Backup_Read(id, (uint16_t)offset, data, n))
            {
                int pos = snprintf(payload, sizeof(payload), "BKD,%u,%lu,", (unsigned)id, offset);
                BytesToHex(data, n, &payload[pos]);
                s_quiet = true;
                SendFrame(payload);
                s_quiet = false;
                return;
            }
        }
        snprintf(reply, sizeof(reply), "ERR,BKRD,%u", (unsigned)id);
    }
    else
    {
        snprintf(reply, sizeof(reply), "ERR,%s,%u", tok[1], (unsigned)id);
    }
    SendFrame(reply);
}

const ESP_NetInfo_t *ESP_Bridge_NetInfo(void)
{
    /* signed: the stamp is "now | 1", which can be one tick ahead */
    if (s_net_tick == 0U || (int32_t)(HAL_GetTick() - s_net_tick) > 35000L) return NULL;
    return &s_net;
}

void ESP_Bridge_SetEthHooks(const ESP_EthHooks_t *hooks)
{
    memset(&s_eth, 0, sizeof(s_eth));
    if (hooks != NULL) s_eth = *hooks;
}

/* "a.b.c.d" -> 4 bytes. False for anything else. */
static bool ParseIp(const char *text, uint8_t ip[4])
{
    for (uint8_t i = 0U; i < 4U; i++)
    {
        char *end = NULL;
        unsigned long v = strtoul(text, &end, 10);
        if (end == text || v > 255UL || (i < 3U && *end != '.') || (i == 3U && *end != '\0')) return false;
        ip[i] = (uint8_t)v;
        text = end + 1;
    }
    return true;
}

/* CMD,ETHGET -> ETH,...   CMD,ETHCFG,<mode>,<ip>,<mask>,<gw>,<dns> -> ACK,ETHCFG | ERR,ETHCFG,<reason> */
static void HandleEthernet(char *tok[], size_t nt)
{
    char payload[220];
    if (strcmp(tok[1], "ETHGET") == 0)
    {
        if (s_eth.get != NULL && s_eth.get(payload, sizeof(payload)) > 0U) SendFrame(payload);
        else SendFrame("ERR,ETHGET");
        return;
    }
    Eth_Config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    const char *why = "bad frame";
    bool ok = nt >= 7U && s_eth.set != NULL;
    if (ok)
    {
        cfg.mode = (uint8_t)strtoul(tok[2], NULL, 10);
        ok = ParseIp(tok[3], cfg.ip) && ParseIp(tok[4], cfg.mask) && ParseIp(tok[5], cfg.gw) &&
             ParseIp(tok[6], cfg.dns);
    }
    if (ok) ok = s_eth.set(&cfg, &why);
    if (ok) SendFrame("ACK,ETHCFG");
    else
    {
        snprintf(payload, sizeof(payload), "ERR,ETHCFG,%s", why);
        SendFrame(payload);
    }
}

/* CMD,CFGINFO -> CFGR,INFO,<revision>,<points>  (revision 0: no setup stored) */
static void SendConfigInfo(void)
{
    char reply[40];
    uint16_t points = 0U;
    (void)CM_GetPoints(&points);
    snprintf(reply, sizeof(reply), "CFGR,INFO,%lu,%u", (unsigned long)CM_GetRevision(), (unsigned)points);
    SendFrame(reply);
}

/* CMD,CFGGET,<slot> -> CFGR,DEV ..., CFGR,PT ... (one per point), CFGR,END
 * The numbers of CFGR,DEV and CFGR,PT follow CFGDEV and CFGPT. Floats go as
 * their 32 bits in hex: exact, and no float printf is needed. */
static void SendConfigSlot(uint8_t slot)
{
    char payload[200];
    uint16_t total = 0U;
    const CM_PointConfig_t *points = CM_GetPoints(&total);
    const CM_DeviceConfig_t *d = &CM_GetDevices()[slot];
    unsigned long rev = (unsigned long)CM_GetRevision();
    uint8_t count = d->point_count;
    if ((uint32_t)d->first_point + count > total) count = 0U;      /* never read outside the table */

    snprintf(payload, sizeof(payload), "CFGR,DEV,%lu,%u,%u,%s,%u,%lu,%u,%lu,%lu,%u,%u", rev,
             (unsigned)slot, d->enabled ? 1U : 0U, d->device_key, (unsigned)d->slave_id,
             (unsigned long)d->baud_rate, (unsigned)d->format, (unsigned long)d->poll_interval_ms,
             (unsigned long)d->offline_retry_ms, (unsigned)count, (unsigned)d->channel);
    SendFrame(payload);

    s_quiet = true;     /* up to 64 lines: no console copy */
    for (uint8_t i = 0U; i < count; i++)
    {
        const CM_PointConfig_t *p = &points[d->first_point + i];
        snprintf(payload, sizeof(payload),
                 "CFGR,PT,%lu,%u,%u,%u,%u,%s,%u,%u,%u,%u,%08lX,%08lX,%u,%u,%u,%d,%d,%d,%d", rev,
                 (unsigned)slot, (unsigned)i, p->enabled ? 1U : 0U, p->publish ? 1U : 0U, p->key,
                 (unsigned)p->function_code, (unsigned)p->address, (unsigned)p->register_count,
                 (unsigned)p->data_type, (unsigned long)FloatBits(p->scale),
                 (unsigned long)FloatBits(p->offset), (unsigned)p->decimals, (unsigned)p->transform,
                 (unsigned)p->auxiliary_address, (int)p->transform_parameter, (int)p->source_a,
                 (int)p->source_b, (int)p->source_c);
        SendFrame(payload);
        HAL_IWDG_Refresh(&hiwdg);
    }
    s_quiet = false;

    snprintf(payload, sizeof(payload), "CFGR,END,%lu,%u,%u", rev, (unsigned)slot, (unsigned)count);
    SendFrame(payload);
}

/* CMD,IOGET -> CFGR,IO for every channel, then CFGR,IOEND */
static void SendInputSetup(void)
{
    char payload[120];
    const IO_ChannelConfig_t *c = RESS_IO_GetConfig();
    unsigned long rev = (unsigned long)CM_GetRevision();
    for (uint8_t ch = 0U; ch < IO_COUNT; ch++)
    {
        snprintf(payload, sizeof(payload), "CFGR,IO,%lu,%u,%u,%u,%u,%s,%08lX,%08lX,%08lX", rev,
                 (unsigned)ch, (unsigned)c[ch].mode, (unsigned)c[ch].invert, (unsigned)c[ch].decimals,
                 c[ch].key, (unsigned long)FloatBits(c[ch].low), (unsigned long)FloatBits(c[ch].high),
                 (unsigned long)FloatBits(c[ch].param));
        SendFrame(payload);
    }
    snprintf(payload, sizeof(payload), "CFGR,IOEND,%lu,%u", rev, (unsigned)IO_COUNT);
    SendFrame(payload);
}

/* ------------------------------------------------------------------------- */
/* Frame dispatch                                                             */
/* ------------------------------------------------------------------------- */

static void SendLive(void);

/* STAT,ESP,<up>,<reset>,<wifi>,<rssi>,<mqtt>,<ap>,<ota>,<heap>,<pubage>,<interval>,<fw>,<timezone> */
static void HandleStatus(char *line)
{
    char *tok[14];
    size_t nt = 0;
    char *p = line;
    while (nt < 14U)
    {
        tok[nt++] = p;
        char *comma = strchr(p, ',');
        if (comma == NULL) break;
        *comma = '\0';
        p = comma + 1;
    }
    if (nt >= 8U && strcmp(tok[1], "NET") == 0)
    {
        s_net.wifi_enabled = atoi(tok[2]) != 0;
        s_net.wifi_up = atoi(tok[3]) != 0;
        snprintf(s_net.wifi_ip, sizeof(s_net.wifi_ip), "%s", tok[4]);
        snprintf(s_net.ap_ip, sizeof(s_net.ap_ip), "%s", tok[5]);
        s_net.mqtt = atoi(tok[6]) != 0;
        snprintf(s_net.lte, sizeof(s_net.lte), "%s", tok[7]);
        s_net_tick = HAL_GetTick() | 1U;
        return;
    }
    if (nt < 13U || strcmp(tok[1], "ESP") != 0 || s_h.on_stat == NULL) return;

    EspStatus_t st;
    memset(&st, 0, sizeof(st));
    st.uptime_s = (uint32_t)strtoul(tok[2], NULL, 10);
    snprintf(st.reset_reason, sizeof(st.reset_reason), "%s", tok[3]);
    st.wifi = atoi(tok[4]) != 0;
    st.rssi = (int16_t)atoi(tok[5]);
    st.mqtt = atoi(tok[6]) != 0;
    st.ap_clients = (uint8_t)atoi(tok[7]);
    st.ota_busy = atoi(tok[8]) != 0;
    st.heap = (uint32_t)strtoul(tok[9], NULL, 10);
    st.publish_age_s = (int32_t)strtol(tok[10], NULL, 10);
    st.interval_min = (uint16_t)strtoul(tok[11], NULL, 10);
    snprintf(st.fw, sizeof(st.fw), "%s", tok[12]);
    st.tz_valid = nt >= 14U;
    if (st.tz_valid) st.tz_minutes = (int16_t)atoi(tok[13]);
    s_h.on_stat(&st);
}

static void HandleFrame(char *line)
{
    /* line = "<payload>*XX" (without leading '$' and trailing CRLF) */
    char *star = strrchr(line, '*');
    if (star == NULL || strlen(star) != 3U)
    {
        RESS_LOG("ESP", "RX bad frame (no checksum): %.60s", line);
        return;
    }

    unsigned rx_sum = 0;
    char *endp = NULL;
    rx_sum = (unsigned)strtoul(star + 1, &endp, 16);
    if (endp == NULL || *endp != '\0')
    {
        RESS_LOG("ESP", "RX bad checksum text: %.60s", line);
        return;
    }

    size_t plen = (size_t)(star - line);
    uint8_t calc = Xor(line, plen);
    if (calc != (uint8_t)rx_sum)
    {
        RESS_LOG("ESP", "RX checksum MISMATCH (got %02X, calc %02X): %.*s", rx_sum, (unsigned)calc,
                 (int)(plen > 60U ? 60U : plen), line);
        return;
    }
    *star = '\0';

    /* The network frames come first and are never logged. */
    if (strncmp(line, "NETF,TX,", 8) == 0)
    {
        HandleNetFrame(line + 8);
        return;
    }
    if (strncmp(line, "CMD,NETMAC,", 11) == 0)
    {
        HandleNetMac(line + 11);
        return;
    }

    if (strcmp(line, "REQ,LIVE") == 0)
    {
        SendLive();
        return;
    }

    if (strncmp(line, "STAT,", 5) == 0) /* every 10 s: not logged */
    {
        HandleStatus(line);
        return;
    }

    if (strncmp(line, "CMD,CFGPT", 9) != 0) RESS_LOG("ESP", "RX %s", line);

    char *tok[24];
    size_t nt = 0;
    char *p = line;
    while (nt < 24U)
    {
        tok[nt++] = p;
        char *comma = strchr(p, ',');
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        p = comma + 1;
    }

    Trace_Mark(TR_FRAME_IN);
    if (nt >= 2U && strcmp(tok[0], "CMD") == 0)
    {
        if (strncmp(tok[1], "BK", 2) == 0) Trace_Mark(TR_FRAME_BACKUP);
        else if (strncmp(tok[1], "CFG", 3) == 0 || strcmp(tok[1], "IOGET") == 0) Trace_Mark(TR_FRAME_CONFIG);
        else if (strncmp(tok[1], "ETH", 3) == 0) Trace_Mark(TR_FRAME_ETH);
        else Trace_Mark(TR_FRAME_OTHER);
    }
    if (strcmp(tok[0], "CMD") == 0 && nt >= 3U && strcmp(tok[1], "CFGBEGIN") == 0)
    {
        uint32_t rev = (uint32_t)strtoul(tok[2], NULL, 10);
        RESS_IO_StageBegin(rev);
        SendFrame(CM_StageBegin(rev) ? "ACK,CFGBEGIN" : "ERR,CFGBEGIN");
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 13U && strcmp(tok[1], "CFGDEV") == 0)
    {
        uint32_t rev = (uint32_t)strtoul(tok[2], NULL, 10);
        uint8_t slot = (uint8_t)strtoul(tok[3], NULL, 10);
        CM_DeviceConfig_t d;
        memset(&d, 0, sizeof(d));
        d.enabled = atoi(tok[4]) != 0;
        snprintf(d.device_key, sizeof(d.device_key), "%s", tok[5]);
        d.slave_id = (uint8_t)strtoul(tok[6], NULL, 10);
        d.channel = (uint8_t)strtoul(tok[12], NULL, 10);
        d.baud_rate = (uint32_t)strtoul(tok[7], NULL, 10);
        d.format = (ModbusFormat_t)strtoul(tok[8], NULL, 10);
        d.poll_interval_ms = (uint32_t)strtoul(tok[9], NULL, 10);
        d.offline_retry_ms = (uint32_t)strtoul(tok[10], NULL, 10);
        d.point_count = (uint8_t)strtoul(tok[11], NULL, 10);
        SendFrame(CM_StageDevice(rev, slot, &d) ? "ACK,CFGDEV" : "ERR,CFGDEV");
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 21U && strcmp(tok[1], "CFGPT") == 0)
    {
        uint32_t rev = (uint32_t)strtoul(tok[2], NULL, 10);
        uint8_t slot = (uint8_t)strtoul(tok[3], NULL, 10);
        uint8_t index = (uint8_t)strtoul(tok[4], NULL, 10);
        CM_PointConfig_t pnt;
        memset(&pnt, 0, sizeof(pnt));
        pnt.enabled = atoi(tok[5]) != 0;
        pnt.publish = atoi(tok[6]) != 0;
        snprintf(pnt.key, sizeof(pnt.key), "%s", tok[7]);
        pnt.function_code = (uint8_t)strtoul(tok[8], NULL, 10);
        pnt.address = (uint16_t)strtoul(tok[9], NULL, 10);
        pnt.register_count = (uint8_t)strtoul(tok[10], NULL, 10);
        pnt.data_type = (CM_DataType_t)strtoul(tok[11], NULL, 10);
        pnt.scale = strtof(tok[12], NULL);
        pnt.offset = strtof(tok[13], NULL);
        pnt.decimals = (uint8_t)strtoul(tok[14], NULL, 10);
        pnt.transform = (CM_Transform_t)strtoul(tok[15], NULL, 10);
        pnt.auxiliary_address = (uint16_t)strtoul(tok[16], NULL, 10);
        pnt.transform_parameter = (int8_t)strtol(tok[17], NULL, 10);
        pnt.source_a = (int8_t)strtol(tok[18], NULL, 10);
        pnt.source_b = (int8_t)strtol(tok[19], NULL, 10);
        pnt.source_c = (int8_t)strtol(tok[20], NULL, 10);
        SendFrame(CM_StagePoint(rev, slot, index, &pnt) ? "ACK,CFGPT" : "ERR,CFGPT");
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 11U && strcmp(tok[1], "CFGIO") == 0)
    {
        /* CMD,CFGIO,<rev>,<channel>,<mode>,<invert>,<decimals>,<key>,<low>,<high>,<param> */
        IO_ChannelConfig_t c;
        memset(&c, 0, sizeof(c));
        c.mode = (uint8_t)strtoul(tok[4], NULL, 10);
        c.invert = (uint8_t)strtoul(tok[5], NULL, 10);
        c.decimals = (uint8_t)strtoul(tok[6], NULL, 10);
        snprintf(c.key, sizeof(c.key), "%s", tok[7]);
        c.low = strtof(tok[8], NULL);
        c.high = strtof(tok[9], NULL);
        c.param = strtof(tok[10], NULL);
        bool ok = RESS_IO_Stage((uint32_t)strtoul(tok[2], NULL, 10),
                                (uint8_t)strtoul(tok[3], NULL, 10), &c);
        SendFrame(ok ? "ACK,CFGIO" : "ERR,CFGIO");
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 4U && strcmp(tok[1], "IOSET") == 0)
    {
        char reply[24];
        unsigned channel = (unsigned)strtoul(tok[2], NULL, 10);
        bool ok = channel < IO_COUNT && RESS_IO_SetCounter((uint8_t)channel, strtod(tok[3], NULL));
        snprintf(reply, sizeof(reply), "%s,IOSET,%u", ok ? "ACK" : "ERR", channel);
        SendFrame(reply);
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 3U &&
             (strcmp(tok[1], "BKPUT") == 0 || strcmp(tok[1], "BKDAT") == 0 ||
              strcmp(tok[1], "BKEND") == 0 || strcmp(tok[1], "BKINFO") == 0 ||
              strcmp(tok[1], "BKRD") == 0))
    {
        HandleBackup(tok, nt);
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 2U &&
             (strcmp(tok[1], "ETHGET") == 0 || strcmp(tok[1], "ETHCFG") == 0))
    {
        HandleEthernet(tok, nt);
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 2U && strcmp(tok[1], "CFGINFO") == 0)
    {
        SendConfigInfo();
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 3U && strcmp(tok[1], "CFGGET") == 0)
    {
        unsigned long slot = strtoul(tok[2], NULL, 10);
        if (slot < CM_MAX_DEVICES) SendConfigSlot((uint8_t)slot);
        else SendFrame("ERR,CFGGET");
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 2U && strcmp(tok[1], "IOGET") == 0)
    {
        SendInputSetup();
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 3U && strcmp(tok[1], "CFGEND") == 0)
    {
        uint32_t rev = (uint32_t)strtoul(tok[2], NULL, 10);
        char reason[64], response[96];
        CM_AllowNoDevices(RESS_IO_StageAnyEnabled());
        bool ok = CM_StageCommit(rev, reason, sizeof(reason));
        if (ok) RESS_IO_Commit();
        snprintf(response, sizeof(response), "%s,CFG,%lu,%s", ok ? "ACK" : "ERR",
                 (unsigned long)rev, reason);
        SendFrame(response);
        if (ok && s_h.on_config_applied != NULL) s_h.on_config_applied();
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 7U && strcmp(tok[1], "RAW") == 0)
    {
        HandleRawRequest(tok);
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 3U && strcmp(tok[1], "INV") == 0)
    {
        CM_CtrlResult_t res;
        char reply[48];
        bool value_ok = (tok[2][0] >= '0' && tok[2][0] <= '2' && tok[2][1] == '\0');
        int action = value_ok ? atoi(tok[2]) : 0;

        if (!value_ok || s_h.on_cmd_inv == NULL)
        {
            SendFrame("ERR,INV,0,INVALID,NA");
            return;
        }

        HAL_IWDG_Refresh(&hiwdg);
        s_h.on_cmd_inv((uint8_t)action, &res);
        HAL_IWDG_Refresh(&hiwdg);
        if (res.ok)
        {
            snprintf(reply, sizeof(reply), "ACK,INV,%d,%s", action, res.detail);
        }
        else
        {
            snprintf(reply, sizeof(reply), "ERR,INV,%d,%s,%s", action, res.reason, res.detail);
        }
        SendFrame(reply);
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 4U && strcmp(tok[1], "RELAY") == 0)
    {
        int ch = atoi(tok[2]);
        int st = atoi(tok[3]);
        bool st_ok = (strcmp(tok[3], "0") == 0) || (strcmp(tok[3], "1") == 0);

        if (ch < 1 || ch > (int)RESS_RELAY_COUNT || !st_ok || s_h.on_cmd_relay == NULL)
        {
            RESS_LOG("ESP", "relay command rejected (ch=%s state=%s)", tok[2], tok[3]);
            SendFrame("ERR,RELAY,INVALID");
            return;
        }

        int result = s_h.on_cmd_relay((uint8_t)ch, (uint8_t)st);
        if (result < 0)
        {
            SendFrame("ERR,RELAY,FAILED");
            return;
        }
        char ack[24];
        snprintf(ack, sizeof(ack), "ACK,RELAY,%d,%d", ch, result);
        SendFrame(ack);
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 3U && strcmp(tok[1], "GOODWE") == 0)
    {
        bool value_ok = (strcmp(tok[2], "0") == 0) || (strcmp(tok[2], "1") == 0);
        if (!value_ok || s_h.on_cmd_goodwe == NULL)
        {
            SendFrame("ERR,GOODWE,INVALID");
            return;
        }

        bool enabled = (tok[2][0] == '1');
        s_h.on_cmd_goodwe(enabled);
        SendFrame(enabled ? "ACK,GOODWE,1" : "ACK,GOODWE,0");
    }
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 8U && strcmp(tok[1], "TIME") == 0)
    {
        uint16_t year = (uint16_t)atoi(tok[2]);
        uint8_t month = (uint8_t)atoi(tok[3]);
        uint8_t date  = (uint8_t)atoi(tok[4]);
        uint8_t hour  = (uint8_t)atoi(tok[5]);
        uint8_t min   = (uint8_t)atoi(tok[6]);
        uint8_t sec   = (uint8_t)atoi(tok[7]);
        uint32_t epoch = (nt >= 9U) ? (uint32_t)strtoul(tok[8], NULL, 10) : 0U;

        RESS_LOG("NTP", "RX $CMD,TIME from ESP32 -> %04u-%02u-%02u %02u:%02u:%02u UTC (epoch=%lu)",
                 (unsigned)year, (unsigned)month, (unsigned)date,
                 (unsigned)hour, (unsigned)min, (unsigned)sec, (unsigned long)epoch);

        if (s_h.on_cmd_time != NULL && s_h.on_cmd_time(year, month, date, hour, min, sec, epoch))
        {
            RESS_LOG("NTP", "Time synchronization VALID & APPLIED successfully! -> Sending ACK");
            SendFrame("ACK,TIME,SUCCESS");
        }
        else
        {
            RESS_LOG("NTP", "Time synchronization REJECTED or FAILED! -> Sending ERR");
            SendFrame("ERR,TIME,FAILED");
        }
    }
    else if (strcmp(tok[0], "ACK") == 0 && nt >= 4U && strcmp(tok[1], "TELE") == 0)
    {
        uint32_t seq = (uint32_t)strtoul(tok[2], NULL, 10);
        bool ok = (strcmp(tok[3], "SUCCESS") == 0);
        if (s_h.on_ack_tele != NULL)
        {
            s_h.on_ack_tele(seq, ok);
        }
    }
    else
    {
        RESS_LOG("ESP", "RX unknown frame: %s", tok[0]);
    }
}

void ESP_Bridge_Process(void)
{
    EthBridge_Stats()->uart_lost = s_overflow;
    while (s_tail != s_head)
    {
        char c = (char)s_ring[s_tail];
        s_tail = (uint16_t)((s_tail + 1U) & (RX_RING_SIZE - 1U));

        if (c == '$')
        {
            s_in_frame = true;
            s_line_len = 0;
        }
        else if (!s_in_frame || c == '\r')
        {
            continue;
        }
        else if (c == '\n')
        {
            s_line[s_line_len] = '\0';
            s_in_frame = false;
            HandleFrame(s_line);
        }
        else if (s_line_len < (LINE_MAX_LEN - 1U))
        {
            s_line[s_line_len++] = c;
        }
        else
        {
            s_in_frame = false; /* too long: drop until next '$' */
            RESS_LOG("ESP", "RX frame too long, dropped");
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Telemetry batch                                                            */
/* ------------------------------------------------------------------------- */

bool ESP_Bridge_SendReqTime(void)
{
    if (s_huart == NULL)
    {
        return false;
    }
    return SendFrame("REQ,TIME");
}

bool ESP_Bridge_SendStatAck(uint32_t revision, bool data_waiting, uint32_t resets)
{
    char payload[96];
    if (s_huart == NULL) return false;
    int n = snprintf(payload, sizeof(payload), "ACK,STAT,%lu,%u,%lu", (unsigned long)revision,
                     data_waiting ? 1U : 0U, (unsigned long)resets);
    /* Ethernet state at the end: an ESP32 that does not know it ignores the extra fields. */
    if (s_eth.stat_suffix != NULL && n > 0 && (size_t)n < sizeof(payload))
    {
        (void)s_eth.stat_suffix(&payload[n], sizeof(payload) - (size_t)n);
    }
    s_quiet = true;
    bool ok = SendFrame(payload);
    s_quiet = false;
    return ok;
}

static bool SendGroup(const char *name, uint32_t seq, char *field[], size_t first, size_t count)
{
    char payload[TX_BUF_SIZE];
    int n = snprintf(payload, sizeof(payload), "DATA,%s,%lu", name, (unsigned long)seq);
    if (n <= 0 || (size_t)n >= sizeof(payload)) return false;
    size_t pos = (size_t)n;
    for (size_t i = 0U; i < count; i++)
    {
        n = snprintf(&payload[pos], sizeof(payload) - pos, ",%s", field[first + i]);
        if (n <= 0 || pos + (size_t)n >= sizeof(payload)) return false;
        pos += (size_t)n;
    }
    return SendFrame(payload);
}

static void HexEncode(const char *src, char *dst, size_t dst_size)
{
    static const char h[] = "0123456789ABCDEF";
    size_t pos = 0U;
    while (src != NULL && *src != '\0' && pos + 2U < dst_size)
    {
        uint8_t c = (uint8_t)*src++;
        dst[pos++] = h[c >> 4];
        dst[pos++] = h[c & 0x0FU];
    }
    dst[pos] = '\0';
}

static bool SendDevLine(uint32_t seq, uint8_t slot, const char *key, bool online)
{
    char payload[64];
    snprintf(payload, sizeof(payload), "DATA,DEV,%lu,%u,%s,%u", (unsigned long)seq,
             (unsigned)slot, key, online ? 1U : 0U);
    return SendFrame(payload);
}

/* One DATA,VAL line. A missing value sends nothing. */
static bool SendValue(uint32_t seq, uint8_t slot, const char *key, const CM_PointValue_t *v,
                      uint16_t *sent)
{
    if (!v->valid) return true;

    char payload[TX_BUF_SIZE];
    char value[CM_TEXT_LENGTH * 2U + 1U];
    char type = '?';
    switch (v->type)
    {
    case CM_VALUE_U32:
        type = 'U'; snprintf(value, sizeof(value), "%lu", (unsigned long)v->value.u32); break;
    case CM_VALUE_I32:
        type = 'I'; snprintf(value, sizeof(value), "%ld", (long)v->value.i32); break;
    case CM_VALUE_FLOAT:
        type = 'F'; RESS_FmtFixed(value, sizeof(value), v->value.real, v->decimals); break;
    case CM_VALUE_TEXT:
        type = 'S'; HexEncode(v->value.text, value, sizeof(value)); break;
    case CM_VALUE_FIXED:
        type = 'D'; IO_FmtScaled(value, sizeof(value), v->value.u32, v->decimals); break;
    default: return true;
    }
    snprintf(payload, sizeof(payload), "DATA,VAL,%lu,%u,%s,%c,%s", (unsigned long)seq,
             (unsigned)slot, key, type, value);
    (*sent)++;
    return SendFrame(payload);
}

/* The board inputs are one more device after the Modbus ones. */
static bool SendInputs(uint32_t seq, const IO_Snapshot_t *io, uint16_t *sent)
{
    if (io->count == 0U) return true;
    bool ok = SendDevLine(seq, IO_LINK_SLOT, IO_DEVICE_KEY, true);
    for (uint8_t i = 0U; i < io->count; i++)
    {
        ok &= SendValue(seq, IO_LINK_SLOT, io->points[i].key, &io->points[i].value, sent);
    }
    return ok;
}

/* REQ,LIVE: current values for the open web page. No SD write, no MQTT, and no
 * console log, because it repeats every few seconds. */
static void SendLive(void)
{
    s_quiet = true;
    (void)SendFrame("DATA,LIVE");
    for (uint8_t slot = 0U; slot < CM_MAX_DEVICES; slot++)
    {
        CM_DeviceView_t d;
        if (!CM_GetDeviceView(slot, &d)) continue;
        (void)SendDevLine(0U, slot, d.device_key, d.online);
        for (uint8_t i = 0U; d.online && i < d.point_count; i++)
        {
            uint16_t sent = 0U;
            if (d.points[i].enabled && d.points[i].publish)
                (void)SendValue(0U, slot, d.points[i].key, &d.values[i], &sent);
        }
    }
    IO_Snapshot_t io;
    uint16_t sent = 0U;
    RESS_IO_GetSnapshot(&io);
    (void)SendInputs(0U, &io, &sent);
    (void)SendFrame("DATA,LIVEEND");
    s_quiet = false;
}

static bool SendGenericSnapshot(const RessSnapshot_t *s)
{
    char payload[TX_BUF_SIZE];
    bool ok = true;
    uint16_t values = 0U;

    snprintf(payload, sizeof(payload), "DATA,BEGIN,%lu,%lu,%u,%lu", (unsigned long)s->seq,
             (unsigned long)s->epoch, s->replayed ? 1U : 0U,
             (unsigned long)s->modbus.revision);
    ok &= SendFrame(payload);

    for (uint8_t slot = 0U; slot < CM_MAX_DEVICES; slot++)
    {
        const CM_DeviceSnapshot_t *d = &s->modbus.devices[slot];
        if (!d->enabled) continue;
        ok &= SendDevLine(s->seq, slot, d->device_key, d->online);
        for (uint8_t i = 0U; d->online && i < d->point_count; i++)
        {
            const CM_SnapshotPoint_t *p = &s->modbus.points[d->first_point + i];
            ok &= SendValue(s->seq, slot, p->key, &p->value, &values);
        }
    }
    ok &= SendInputs(s->seq, &s->io, &values);

    if (s->gateway_health_valid)
    {
        snprintf(payload, sizeof(payload), "DATA,GWHEALTH,%lu,%d,%lu,%s", (unsigned long)s->seq,
                 (int)s->gateway_rssi, (unsigned long)s->gateway_uptime,
                 s->gateway_fw_version[0] != '\0' ? s->gateway_fw_version : "NA");
    }
    else
    {
        snprintf(payload, sizeof(payload), "DATA,GWHEALTH,%lu,NA,NA,NA", (unsigned long)s->seq);
    }
    ok &= SendFrame(payload);

    snprintf(payload, sizeof(payload), "DATA,RELAY,%lu,%u,%u,%u,%u", (unsigned long)s->seq,
             (unsigned)(s->relays & 1U), (unsigned)((s->relays >> 1) & 1U),
             (unsigned)((s->relays >> 2) & 1U), (unsigned)((s->relays >> 3) & 1U));
    ok &= SendFrame(payload);

    /* The count lets the ESP32 reject a record that lost lines on the way. */
    snprintf(payload, sizeof(payload), "DATA,END,%lu,%u", (unsigned long)s->seq, (unsigned)values);
    ok &= SendFrame(payload);
    return ok;
}

bool ESP_Bridge_SendSnapshot(const RessSnapshot_t *s)
{
    char fields[GOODWE_FIELD_COUNT * 25U];
    char *field[GOODWE_FIELD_COUNT];
    char payload[TX_BUF_SIZE];
    bool ok = true;

    if (s_huart == NULL)
    {
        return false;
    }

    if (s->modbus.revision != 0U || s->modbus.device_count != 0U || s->io.count != 0U)
    {
        return SendGenericSnapshot(s);
    }

    if (GoodWe_FormatFields(fields, sizeof(fields), &s->goodwe) < 0) return false;
    char *p = fields;
    for (size_t i = 0U; i < GOODWE_FIELD_COUNT; i++)
    {
        field[i] = p;
        char *comma = strchr(p, ',');
        if (comma != NULL) { *comma = '\0'; p = comma + 1; }
        else if (i + 1U != GOODWE_FIELD_COUNT) return false;
    }

    snprintf(payload, sizeof(payload), "DATA,BEGIN,%lu,%lu,%u", (unsigned long)s->seq,
             (unsigned long)s->epoch, s->replayed ? 1U : 0U);
    ok &= SendFrame(payload);
    ok &= SendGroup("GWID", s->seq, field, 0U, 2U);
    ok &= SendGroup("GWSTATUS", s->seq, field, 2U, 5U);
    ok &= SendGroup("GWDC", s->seq, field, 7U, 9U);
    ok &= SendGroup("GWAC1", s->seq, field, 16U, 9U);
    ok &= SendGroup("GWAC2", s->seq, field, 25U, 7U);
    ok &= SendGroup("GWENERGY", s->seq, field, 32U, 2U);

    if (s->gateway_health_valid)
    {
        snprintf(payload, sizeof(payload), "DATA,GWHEALTH,%lu,%d,%lu,%s", (unsigned long)s->seq,
                 (int)s->gateway_rssi, (unsigned long)s->gateway_uptime,
                 s->gateway_fw_version[0] != '\0' ? s->gateway_fw_version : "NA");
    }
    else
    {
        snprintf(payload, sizeof(payload), "DATA,GWHEALTH,%lu,NA,NA,NA", (unsigned long)s->seq);
    }
    ok &= SendFrame(payload);

    /* Relays */
    snprintf(payload, sizeof(payload), "DATA,RELAY,%lu,%u,%u,%u,%u", (unsigned long)s->seq,
             (unsigned)(s->relays & 1U), (unsigned)((s->relays >> 1) & 1U),
             (unsigned)((s->relays >> 2) & 1U), (unsigned)((s->relays >> 3) & 1U));
    ok &= SendFrame(payload);

    snprintf(payload, sizeof(payload), "DATA,END,%lu", (unsigned long)s->seq);
    ok &= SendFrame(payload);

    return ok;
}
