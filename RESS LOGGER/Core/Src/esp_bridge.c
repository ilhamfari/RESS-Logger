#include "esp_bridge.h"
#include "iwdg.h"
#include "ress_util.h"
#include "configurable_modbus.h"
#include "ress_config.h"
#include <stdlib.h>
#include <string.h>

#define RX_RING_SIZE   512U   /* power of 2 */
#define LINE_MAX_LEN   256U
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

    /* strip CRLF for the debug print */
    RESS_LOG("ESP", "TX %.*s", n - 2, s_tx);
    return true;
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

    HAL_NVIC_SetPriority(USART2_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(USART2_IRQn);
    StartRx();

    RESS_LOG("ESP", "init: USART2 baud=%lu 8N1, IT receive, waiting for $REQ/$CMD/$ACK",
             (unsigned long)huart->Init.BaudRate);
}

/* ------------------------------------------------------------------------- */
/* Frame dispatch                                                             */
/* ------------------------------------------------------------------------- */

static void HandleFrame(char *line)
{
    /* line = "<payload>*XX" (without leading '$' and trailing CRLF) */
    char *star = strrchr(line, '*');
    if (star == NULL || strlen(star) != 3U)
    {
        RESS_LOG("ESP", "RX bad frame (no checksum): %s", line);
        return;
    }

    unsigned rx_sum = 0;
    char *endp = NULL;
    rx_sum = (unsigned)strtoul(star + 1, &endp, 16);
    if (endp == NULL || *endp != '\0')
    {
        RESS_LOG("ESP", "RX bad checksum text: %s", line);
        return;
    }

    size_t plen = (size_t)(star - line);
    uint8_t calc = Xor(line, plen);
    if (calc != (uint8_t)rx_sum)
    {
        RESS_LOG("ESP", "RX checksum MISMATCH (got %02X, calc %02X): %.*s", rx_sum, (unsigned)calc,
                 (int)plen, line);
        return;
    }
    *star = '\0';

    RESS_LOG("ESP", "RX %s", line);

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

    if (strcmp(tok[0], "CMD") == 0 && nt >= 3U && strcmp(tok[1], "CFGBEGIN") == 0)
    {
        uint32_t rev = (uint32_t)strtoul(tok[2], NULL, 10);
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
    else if (strcmp(tok[0], "CMD") == 0 && nt >= 3U && strcmp(tok[1], "CFGEND") == 0)
    {
        uint32_t rev = (uint32_t)strtoul(tok[2], NULL, 10);
        char reason[64], response[96];
        bool ok = CM_StageCommit(rev, reason, sizeof(reason));
        snprintf(response, sizeof(response), "%s,CFG,%lu,%s", ok ? "ACK" : "ERR",
                 (unsigned long)rev, reason);
        SendFrame(response);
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
    else if (strcmp(tok[0], "REQ") == 0 && nt >= 2U && strcmp(tok[1], "TELE") == 0)
    {
        if (s_h.on_req_tele != NULL)
        {
            uint32_t scheduled_epoch = (nt >= 3U) ? (uint32_t)strtoul(tok[2], NULL, 10) : 0U;
            int16_t rssi = (nt >= 4U) ? (int16_t)strtol(tok[3], NULL, 10) : 0;
            uint32_t uptime = (nt >= 5U) ? (uint32_t)strtoul(tok[4], NULL, 10) : 0U;
            const char *fw = (nt >= 6U) ? tok[5] : "";
            s_h.on_req_tele(scheduled_epoch, rssi, uptime, fw);
        }
    }
    else if (strcmp(tok[0], "REQ") == 0 && nt >= 2U && strcmp(tok[1], "PENDING") == 0)
    {
        if (s_h.on_req_pending != NULL) s_h.on_req_pending();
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

bool ESP_Bridge_SendPendingNone(void)
{
    return s_huart != NULL && SendFrame("ACK,PENDING,NONE");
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

static bool SendGenericSnapshot(const RessSnapshot_t *s)
{
    char payload[TX_BUF_SIZE];
    bool ok = true;

    snprintf(payload, sizeof(payload), "DATA,BEGIN,%lu,%lu,%u,%lu", (unsigned long)s->seq,
             (unsigned long)s->epoch, s->replayed ? 1U : 0U,
             (unsigned long)s->modbus.revision);
    ok &= SendFrame(payload);

    for (uint8_t slot = 0U; slot < CM_MAX_DEVICES; slot++)
    {
        const CM_DeviceSnapshot_t *d = &s->modbus.devices[slot];
        if (!d->enabled) continue;
        snprintf(payload, sizeof(payload), "DATA,DEV,%lu,%u,%s,%u", (unsigned long)s->seq,
                 (unsigned)slot, d->device_key, d->online ? 1U : 0U);
        ok &= SendFrame(payload);

        for (uint8_t i = 0U; i < d->point_count; i++)
        {
            const CM_PointConfig_t *cfg = &d->points[i];
            const CM_PointValue_t *v = &d->values[i];
            if (!cfg->enabled || !cfg->publish || !v->valid) continue;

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
            default: continue;
            }
            snprintf(payload, sizeof(payload), "DATA,VAL,%lu,%u,%s,%c,%s", (unsigned long)s->seq,
                     (unsigned)slot, cfg->key, type, value);
            ok &= SendFrame(payload);
        }
    }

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

    snprintf(payload, sizeof(payload), "DATA,END,%lu", (unsigned long)s->seq);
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

    if (s->modbus.revision != 0U || s->modbus.device_count != 0U)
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
