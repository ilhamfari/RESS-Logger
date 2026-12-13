#include "modbus_master.h"
#include "iwdg.h"
#include "ress_util.h"
#include "ress_config.h"
#include "modbus_core.h"
#include "health.h"
#include <string.h>

/* Set to 1 to dump every TX/RX frame as hex on the serial monitor. */
#ifndef MB_DEBUG_HEX
#define MB_DEBUG_HEX 0
#endif

typedef struct
{
    UART_HandleTypeDef *huart;
    ModbusFormat_t      format;
    uint32_t            baud_rate;
    uint8_t             rx[5U + 2U * MB_MAX_REGS];
} ModbusChannel_t;

static ModbusChannel_t     s_ch[MB_CHANNELS];
static uint8_t             s_cur;              /* channel used by the calls below */
static ModbusDevice_t     *s_devices[MB_MAX_DEVICES];
static uint8_t             s_device_count;
static uint8_t             s_poll_cursor;

/* The transaction code below works on "the selected channel". These names keep
 * it readable; Modbus_SelectChannel() changes what they refer to. */
#define s_huart     (s_ch[s_cur].huart)
#define s_format    (s_ch[s_cur].format)
#define s_baud_rate (s_ch[s_cur].baud_rate)
#define s_rx        (s_ch[s_cur].rx)

static const char *FormatStr(ModbusFormat_t fmt)
{
    switch (fmt)
    {
    case MB_FMT_8N1: return "8N1";
    case MB_FMT_8N2: return "8N2";
    case MB_FMT_8E1: return "8E1";
    default:         return "?";
    }
}

uint16_t Modbus_CRC16(const uint8_t *data, uint16_t len)
{
    return MbCore_Crc16(data, len);
}

const char *Modbus_StatusStr(ModbusStatus_t st)
{
    switch (st)
    {
    case MB_OK:            return "OK";
    case MB_ERR_PARAM:     return "bad parameter";
    case MB_ERR_UART:      return "UART transmit error";
    case MB_ERR_TIMEOUT:   return "timeout (no response)";
    case MB_ERR_FRAME:     return "short/malformed frame";
    case MB_ERR_CRC:       return "CRC error";
    case MB_ERR_EXCEPTION: return "Modbus exception";
    default:               return "unknown";
    }
}

static void HexDump(const char *tag, const uint8_t *p, uint16_t n)
{
    char line[3U * 24U + 1U];
    uint16_t pos = 0;

    printf("[%8lu] MODBUS  %s (%u bytes):", (unsigned long)HAL_GetTick(), tag, (unsigned)n);
    for (uint16_t i = 0; i < n; i++)
    {
        pos += (uint16_t)snprintf(&line[pos], sizeof(line) - pos, " %02X", p[i]);
        if (pos >= 3U * 20U || i == (uint16_t)(n - 1U))
        {
            printf("%s", line);
            pos = 0;
        }
    }
    printf("\r\n");
}

static void FlushRx(void)
{
    /* Reading DR also clears ORE/FE/NE/PE. */
    while (__HAL_UART_GET_FLAG(s_huart, UART_FLAG_RXNE) != RESET)
    {
        (void)s_huart->Instance->DR;
    }
    __HAL_UART_CLEAR_OREFLAG(s_huart);
}

uint16_t Modbus_U16(const uint8_t *data, uint16_t reg_index)
{
    return (uint16_t)(((uint16_t)data[2U * reg_index] << 8) | data[2U * reg_index + 1U]);
}

void Modbus_SetLineSettings(uint32_t baud_rate, ModbusFormat_t fmt)
{
    if (s_huart == NULL)
    {
        return;
    }

    if (baud_rate < 1200U || baud_rate > 115200U) baud_rate = RESS_MODBUS_BAUD;
    if (fmt == s_format && baud_rate == s_baud_rate) return;

    s_huart->Init.BaudRate = baud_rate;
    if (fmt == MB_FMT_8E1)
    {
        s_huart->Init.WordLength = UART_WORDLENGTH_9B; /* parity bit counts in the word */
        s_huart->Init.StopBits = UART_STOPBITS_1;
        s_huart->Init.Parity = UART_PARITY_EVEN;
    }
    else
    {
        s_huart->Init.WordLength = UART_WORDLENGTH_8B;
        s_huart->Init.StopBits = (fmt == MB_FMT_8N2) ? UART_STOPBITS_2 : UART_STOPBITS_1;
        s_huart->Init.Parity = UART_PARITY_NONE;
    }

    if (HAL_UART_Init(s_huart) != HAL_OK)
    {
        RESS_LOG("MODBUS", "format switch FAILED");
        return;
    }
    s_format = fmt;
    s_baud_rate = baud_rate;
    RESS_LOG("MODBUS", "bus -> %lu %s", (unsigned long)baud_rate, FormatStr(fmt));
}

void Modbus_SetFormat(ModbusFormat_t fmt)
{
    Modbus_SetLineSettings(s_baud_rate, fmt);
}

void Modbus_InitChannel(uint8_t channel, UART_HandleTypeDef *huart)
{
    if (channel >= MB_CHANNELS || huart == NULL)
    {
        return;
    }
    ModbusChannel_t *c = &s_ch[channel];
    c->huart = huart;
    if (huart->Init.Parity == UART_PARITY_EVEN)
    {
        c->format = MB_FMT_8E1;
    }
    else
    {
        c->format = (huart->Init.StopBits == UART_STOPBITS_2) ? MB_FMT_8N2 : MB_FMT_8N1;
    }
    c->baud_rate = huart->Init.BaudRate;
    RESS_LOG("MODBUS", "channel %u: baud=%lu, %s, timeout=%u ms", (unsigned)(channel + 1U),
             (unsigned long)huart->Init.BaudRate, FormatStr(c->format),
             (unsigned)MB_RESPONSE_TIMEOUT_MS);
}

bool Modbus_SelectChannel(uint8_t channel)
{
    if (channel >= MB_CHANNELS || s_ch[channel].huart == NULL)
    {
        return false;
    }
    s_cur = channel;
    return true;
}

bool Modbus_RegisterDevice(ModbusDevice_t *dev)
{
    if (dev == NULL || s_device_count >= MB_MAX_DEVICES || dev->channel >= MB_CHANNELS)
    {
        RESS_LOG("MODBUS", "register FAILED (table full or NULL)");
        return false;
    }

    dev->is_online = false;
    dev->has_polled = false;
    dev->fail_streak = 0;
    dev->ok_count = 0;
    dev->err_count = 0;
    s_devices[s_device_count++] = dev;

    if (dev->baud_rate == 0U) dev->baud_rate = RESS_MODBUS_BAUD;
    RESS_LOG("MODBUS", "registered '%s' ch=%u slave=0x%02X %lu %s every %lu ms", dev->name,
             (unsigned)(dev->channel + 1U), dev->slave_id, (unsigned long)dev->baud_rate, FormatStr(dev->format),
             (unsigned long)dev->poll_interval_ms);
    return true;
}

ModbusStatus_t Modbus_ReadRegisters(uint8_t slave, uint8_t fc, uint16_t start,
                                    uint16_t count, uint8_t *out,
                                    uint8_t *exc_code)
{
    uint8_t tx[8];

    if (s_huart == NULL || out == NULL || count == 0U || count > MB_MAX_REGS)
    {
        return MB_ERR_PARAM;
    }

    tx[0] = slave;
    tx[1] = fc;
    tx[2] = (uint8_t)(start >> 8);
    tx[3] = (uint8_t)(start & 0xFFU);
    tx[4] = (uint8_t)(count >> 8);
    tx[5] = (uint8_t)(count & 0xFFU);
    uint16_t crc = Modbus_CRC16(tx, 6);
    tx[6] = (uint8_t)(crc & 0xFFU);   /* CRC low byte first */
    tx[7] = (uint8_t)(crc >> 8);

    /* Standard Modbus RTU silence is at least 3.5 character times. */
    uint32_t bits_per_char = (s_format == MB_FMT_8N2 || s_format == MB_FMT_8E1) ? 11U : 10U;
    uint32_t interframe_ms = (3500UL * bits_per_char + s_baud_rate - 1U) / s_baud_rate;
    if (interframe_ms < 2U) interframe_ms = 2U;
    HAL_Delay(interframe_ms);
    FlushRx();

#if MB_DEBUG_HEX
    HexDump("TX", tx, sizeof(tx));
#endif

    if (HAL_UART_Transmit(s_huart, tx, sizeof(tx), 100U) != HAL_OK)
    {
        return MB_ERR_UART;
    }

    uint16_t expected = (uint16_t)(5U + 2U * count);
    /* Include the complete response wire time plus a bounded slave margin.
     * This keeps large reads valid at 9600 bps without using an unbounded wait. */
    uint32_t wire_ms = ((uint32_t)expected * bits_per_char * 1000UL + s_baud_rate - 1U) / s_baud_rate;
    uint32_t timeout_ms = wire_ms + 100U;
    if (timeout_ms < 50U) timeout_ms = 50U;
    if (timeout_ms > 1000U) timeout_ms = 1000U;
    HAL_StatusTypeDef hs = HAL_UART_Receive(s_huart, s_rx, expected, timeout_ms);
    HAL_IWDG_Refresh(&hiwdg);

    uint16_t got = (hs == HAL_OK) ? expected : (uint16_t)(expected - s_huart->RxXferCount);

#if MB_DEBUG_HEX
    HexDump("RX", s_rx, got);
#endif

    /* Exception frame: slave | 0x83 | code | crc16 (5 bytes). */
    if (got >= 5U && s_rx[0] == slave && s_rx[1] == (uint8_t)(0x80U | fc))
    {
        uint16_t ecrc = Modbus_CRC16(s_rx, 3);
        if (s_rx[3] == (uint8_t)(ecrc & 0xFFU) && s_rx[4] == (uint8_t)(ecrc >> 8))
        {
            if (exc_code != NULL)
            {
                *exc_code = s_rx[2];
            }
            return MB_ERR_EXCEPTION;
        }
    }

    if (hs != HAL_OK)
    {
        if (got == 0U)
        {
            return MB_ERR_TIMEOUT;
        }
        HexDump("partial RX", s_rx, got);
        return MB_ERR_FRAME;
    }

    uint16_t rcrc = Modbus_CRC16(s_rx, (uint16_t)(expected - 2U));
    if (s_rx[expected - 2U] != (uint8_t)(rcrc & 0xFFU) ||
        s_rx[expected - 1U] != (uint8_t)(rcrc >> 8))
    {
        HexDump("bad-CRC RX", s_rx, expected);
        return MB_ERR_CRC;
    }

    if (s_rx[0] != slave || s_rx[1] != fc || s_rx[2] != (uint8_t)(2U * count))
    {
        HexDump("bad-header RX", s_rx, expected);
        return MB_ERR_FRAME;
    }

    memcpy(out, &s_rx[3], 2U * count);
    return MB_OK;
}

ModbusStatus_t Modbus_WriteRegister(uint8_t slave, uint16_t reg, uint16_t value,
                                    uint8_t *exc_code)
{
    uint8_t tx[11];
    const uint16_t expected = 8U; /* slave, 0x10, addr(2), qty(2), crc(2) */

    if (s_huart == NULL)
    {
        return MB_ERR_PARAM;
    }

    tx[0] = slave;
    tx[1] = 0x10U;
    tx[2] = (uint8_t)(reg >> 8);
    tx[3] = (uint8_t)(reg & 0xFFU);
    tx[4] = 0x00U;
    tx[5] = 0x01U; /* one register */
    tx[6] = 0x02U; /* byte count */
    tx[7] = (uint8_t)(value >> 8);
    tx[8] = (uint8_t)(value & 0xFFU);
    uint16_t crc = Modbus_CRC16(tx, 9);
    tx[9] = (uint8_t)(crc & 0xFFU);
    tx[10] = (uint8_t)(crc >> 8);

    uint32_t bits_per_char = (s_format == MB_FMT_8N2 || s_format == MB_FMT_8E1) ? 11U : 10U;
    uint32_t interframe_ms = (3500UL * bits_per_char + s_baud_rate - 1U) / s_baud_rate;
    if (interframe_ms < 2U) interframe_ms = 2U;
    HAL_Delay(interframe_ms);
    FlushRx();

    if (HAL_UART_Transmit(s_huart, tx, sizeof(tx), 100U) != HAL_OK)
    {
        return MB_ERR_UART;
    }

    uint32_t wire_ms = ((uint32_t)expected * bits_per_char * 1000UL + s_baud_rate - 1U) / s_baud_rate;
    uint32_t timeout_ms = wire_ms + 200U; /* writes may take the slave longer */
    if (timeout_ms > 1000U) timeout_ms = 1000U;
    HAL_StatusTypeDef hs = HAL_UART_Receive(s_huart, s_rx, expected, timeout_ms);
    HAL_IWDG_Refresh(&hiwdg);
    uint16_t got = (hs == HAL_OK) ? expected : (uint16_t)(expected - s_huart->RxXferCount);

    if (got >= 5U && s_rx[0] == slave && s_rx[1] == 0x90U)
    {
        uint16_t ecrc = Modbus_CRC16(s_rx, 3);
        if (s_rx[3] == (uint8_t)(ecrc & 0xFFU) && s_rx[4] == (uint8_t)(ecrc >> 8))
        {
            if (exc_code != NULL)
            {
                *exc_code = s_rx[2];
            }
            return MB_ERR_EXCEPTION;
        }
    }

    if (hs != HAL_OK)
    {
        return (got == 0U) ? MB_ERR_TIMEOUT : MB_ERR_FRAME;
    }

    uint16_t rcrc = Modbus_CRC16(s_rx, 6);
    if (s_rx[6] != (uint8_t)(rcrc & 0xFFU) || s_rx[7] != (uint8_t)(rcrc >> 8))
    {
        return MB_ERR_CRC;
    }
    /* A correct echo repeats slave, FC, register and quantity. */
    if (s_rx[0] != slave || s_rx[1] != 0x10U || s_rx[2] != tx[2] || s_rx[3] != tx[3] ||
        s_rx[4] != 0x00U || s_rx[5] != 0x01U)
    {
        return MB_ERR_FRAME;
    }
    return MB_OK;
}

ModbusStatus_t Modbus_RawTransaction(uint8_t channel, const uint8_t *tx, uint16_t tx_len,
                                     uint8_t *rx, uint16_t rx_cap, uint16_t *rx_len,
                                     uint32_t timeout_ms)
{
    if (rx_len != NULL)
    {
        *rx_len = 0U;
    }
    if (tx == NULL || rx == NULL || rx_len == NULL || tx_len == 0U || rx_cap == 0U ||
        !Modbus_SelectChannel(channel))
    {
        return MB_ERR_PARAM;
    }

    uint32_t bits_per_char = (s_format == MB_FMT_8N2 || s_format == MB_FMT_8E1) ? 11U : 10U;
    uint32_t interframe_ms = (3500UL * bits_per_char + s_baud_rate - 1U) / s_baud_rate;
    if (interframe_ms < 2U) interframe_ms = 2U;
    /* a response ends when no further byte arrives within this gap */
    uint32_t gap_ms = interframe_ms * 3U + 5U;

    HAL_Delay(interframe_ms);
    FlushRx();
    if (HAL_UART_Transmit(s_huart, (uint8_t *)tx, tx_len, 200U) != HAL_OK)
    {
        return MB_ERR_UART;
    }

    uint16_t n = 0U;
    uint32_t waited = 0U;
    while (n < rx_cap)
    {
        uint8_t b;
        /* The first byte is awaited in short slices: the watchdog expires after
         * about 0.5 s, so one long wait for a silent slave would reset us. */
        uint32_t slice = (n == 0U) ? 50U : gap_ms;
        HAL_IWDG_Refresh(&hiwdg);
        if (HAL_UART_Receive(s_huart, &b, 1U, slice) == HAL_OK)
        {
            rx[n++] = b;
            continue;
        }
        waited += slice;
        if (n > 0U || waited >= timeout_ms)
        {
            break;
        }
    }
    *rx_len = n;
    return (n > 0U) ? MB_OK : MB_ERR_TIMEOUT;
}

static void PollDevice(ModbusDevice_t *dev)
{
    uint32_t t0 = HAL_GetTick();

    bool ok = false;
    if (Modbus_SelectChannel(dev->channel))
    {
        Modbus_SetLineSettings(dev->baud_rate, dev->format);
        ok = (dev->poll != NULL) ? dev->poll(dev) : false;
    }
    else
    {
        RESS_LOG("MODBUS", "%s: channel %u has no UART", dev->name, (unsigned)(dev->channel + 1U));
    }
    uint32_t dt = HAL_GetTick() - t0;

    if (ok)
    {
        dev->ok_count++;
        dev->fail_streak = 0;
        if (!dev->is_online)
        {
            RESS_LOG("MODBUS", "%s: now ONLINE (%lu ms)", dev->name, (unsigned long)dt);
            Health_Ok((HealthComp_t)(HC_MB1 + dev->channel));
        }
        dev->is_online = true;
    }
    else
    {
        dev->err_count++;
        if (dev->fail_streak < 255U)
        {
            dev->fail_streak++;
        }
        RESS_LOG("MODBUS", "%s: poll FAILED (%lu ms, streak %u)", dev->name,
                 (unsigned long)dt, (unsigned)dev->fail_streak);
        if (dev->is_online && dev->fail_streak >= MB_OFFLINE_THRESHOLD)
        {
            dev->is_online = false;
            RESS_LOG("MODBUS", "%s: now OFFLINE", dev->name);
            Health_Report((HealthComp_t)(HC_MB1 + dev->channel), 4U, dev->name);
        }
    }
}

void Modbus_Poll(void)
{
    uint32_t now = HAL_GetTick();

    for (uint8_t n = 0; n < s_device_count; n++)
    {
        uint8_t idx = (uint8_t)((s_poll_cursor + n) % s_device_count);
        ModbusDevice_t *dev = s_devices[idx];

        if (!dev->enabled)
        {
            continue;
        }

        uint32_t period = dev->poll_interval_ms;
        if (!dev->is_online && dev->offline_retry_ms > period)
        {
            period = dev->offline_retry_ms; /* do not let a dead slave eat the bus */
        }

        if (!dev->has_polled || (now - dev->last_poll_tick) >= period)
        {
            dev->has_polled = true;
            dev->last_poll_tick = now;
            s_poll_cursor = (uint8_t)((idx + 1U) % s_device_count);
            PollDevice(dev);
            return; /* one device per call keeps the main loop responsive */
        }
    }
}
