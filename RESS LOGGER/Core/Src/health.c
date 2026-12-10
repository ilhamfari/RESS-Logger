#include "health.h"
#include "main.h"
#include "i2c.h"
#include "ds3231.h"
#include "at24c256.h"
#include "ads1115.h"
#include "w25q16.h"
#include "w5500_port.h"
#include "datalogger.h"
#include "ress_util.h"
#include <stdio.h>
#include <string.h>

#define HEALTH_DETAIL_LEN   32U
#define HEALTH_HISTORY      16U

typedef struct
{
    bool     active;
    uint8_t  reason;
    uint32_t count;
    uint32_t first_tick;
    uint32_t last_tick;
    char     detail[HEALTH_DETAIL_LEN];
} HealthSlot_t;

typedef struct
{
    uint32_t tick;
    uint16_t code;
} HealthEvent_t;

static HealthSlot_t  s_slot[HC_COUNT];
static HealthEvent_t s_hist[HEALTH_HISTORY];
static uint8_t       s_hist_next;
static uint8_t       s_hist_used;

static const char *const s_name[HC_COUNT] =
{
    "-", "RTC", "EEPROM", "FLASH", "SD", "ADS1115", "ETHERNET",
    "MODBUS1", "MODBUS2", "MODBUS3", "ESP32", "IO", "SPIBUS"
};

void Health_Init(void)
{
    memset(s_slot, 0, sizeof(s_slot));
    memset(s_hist, 0, sizeof(s_hist));
    s_hist_next = 0;
    s_hist_used = 0;
}

void Health_Report(HealthComp_t comp, uint8_t reason, const char *detail)
{
    if (comp <= HC_NONE || comp >= HC_COUNT)
    {
        return;
    }
    HealthSlot_t *s = &s_slot[comp];
    uint32_t now = HAL_GetTick();
    bool is_new = !s->active || s->reason != reason;

    if (is_new)
    {
        s->active = true;
        s->reason = reason;
        s->count = 0;
        s->first_tick = now;
        snprintf(s->detail, sizeof(s->detail), "%s", (detail != NULL) ? detail : "");

        s_hist[s_hist_next].tick = now;
        s_hist[s_hist_next].code = HEALTH_CODE(comp, reason);
        s_hist_next = (uint8_t)((s_hist_next + 1U) % HEALTH_HISTORY);
        if (s_hist_used < HEALTH_HISTORY)
        {
            s_hist_used++;
        }
        RESS_LOG("HEALTH", "E%04u %s: %s", (unsigned)HEALTH_CODE(comp, reason), s_name[comp],
                 s->detail);
    }
    s->count++;
    s->last_tick = now;
}

void Health_Ok(HealthComp_t comp)
{
    if (comp <= HC_NONE || comp >= HC_COUNT || !s_slot[comp].active)
    {
        return;
    }
    RESS_LOG("HEALTH", "%s recovered (was E%04u, %lu reports)", s_name[comp],
             (unsigned)HEALTH_CODE(comp, s_slot[comp].reason), (unsigned long)s_slot[comp].count);
    s_slot[comp].active = false;
}

bool Health_IsActive(HealthComp_t comp)
{
    return (comp > HC_NONE && comp < HC_COUNT) && s_slot[comp].active;
}

uint16_t Health_ActiveMask(void)
{
    uint16_t m = 0;
    for (uint8_t i = 1; i < (uint8_t)HC_COUNT; i++)
    {
        if (s_slot[i].active)
        {
            m |= (uint16_t)(1U << i);
        }
    }
    return m;
}

uint8_t Health_ActiveCount(void)
{
    uint8_t n = 0;
    for (uint8_t i = 1; i < (uint8_t)HC_COUNT; i++)
    {
        if (s_slot[i].active)
        {
            n++;
        }
    }
    return n;
}

void Health_Clear(void)
{
    Health_Init();
}

void Health_Print(void)
{
    printf("\r\nHEALTH: %u active error(s)\r\n", (unsigned)Health_ActiveCount());
    for (uint8_t i = 1; i < (uint8_t)HC_COUNT; i++)
    {
        const HealthSlot_t *s = &s_slot[i];
        if (s->active)
        {
            printf("  E%04u %-9s x%lu  first=%lu ms  last=%lu ms  %s\r\n",
                   (unsigned)HEALTH_CODE((HealthComp_t)i, s->reason), s_name[i],
                   (unsigned long)s->count, (unsigned long)s->first_tick,
                   (unsigned long)s->last_tick, s->detail);
        }
        else
        {
            printf("  ----- %-9s OK\r\n", s_name[i]);
        }
    }
    if (s_hist_used > 0U)
    {
        printf("  history (oldest first):\r\n");
        uint8_t idx = (s_hist_used < HEALTH_HISTORY) ? 0U : s_hist_next;
        for (uint8_t n = 0; n < s_hist_used; n++)
        {
            const HealthEvent_t *e = &s_hist[(idx + n) % HEALTH_HISTORY];
            printf("    %lu ms  E%04u\r\n", (unsigned long)e->tick, (unsigned)e->code);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* One-time boot probes                                                       */
/* ------------------------------------------------------------------------- */

static bool I2cAck(uint16_t addr8)
{
    return HAL_I2C_IsDeviceReady(&hi2c1, addr8, 2U, 20U) == HAL_OK;
}

void Health_BootProbe(void)
{
    /* RTC (time validity is checked later by the application) */
    if (I2cAck(DS3231_ADDR))
    {
        Health_Ok(HC_RTC);
    }
    else
    {
        Health_Report(HC_RTC, 1U, "DS3231 0x68 no ACK (check I2C pull-ups)");
    }

    /* EEPROM: configured address first, then report where it really is */
    if (I2cAck(AT24C256_ADDR))
    {
        Health_Ok(HC_EEPROM);
    }
    else
    {
        char msg[HEALTH_DETAIL_LEN];
        snprintf(msg, sizeof(msg), "24C256 0x%02X no ACK", (unsigned)(AT24C256_ADDR >> 1));
        for (uint8_t a = 0x50U; a <= 0x57U; a++)
        {
            if (((uint16_t)a << 1) != AT24C256_ADDR && I2cAck((uint16_t)(a << 1)))
            {
                snprintf(msg, sizeof(msg), "24C256 found at 0x%02X, expect 0x%02X", (unsigned)a,
                         (unsigned)(AT24C256_ADDR >> 1));
                break;
            }
        }
        Health_Report(HC_EEPROM, 1U, msg);
    }

    /* ADS1115 */
    if (I2cAck(ADS1115_ADDR))
    {
        Health_Ok(HC_ADS);
    }
    else
    {
        Health_Report(HC_ADS, 1U, "ADS1115 0x48 no ACK");
    }

    /* Flash JEDEC id: EF 40 18 = W25Q128 */
    {
        W25Q16_Handle_t flash;
        uint8_t id[3] = {0};
        W25Q16_Init(&flash, &hspi3, FLASH_CS_GPIO_Port, FLASH_CS_Pin);
        if (W25Q16_ReadJedecId(&flash, id) == HAL_OK && id[0] == W25Q16_JEDEC_MANUFACTURER &&
            id[1] == W25Q16_JEDEC_MEMTYPE && id[2] == W25Q16_JEDEC_CAPACITY)
        {
            Health_Ok(HC_FLASH);
        }
        else
        {
            char msg[HEALTH_DETAIL_LEN];
            snprintf(msg, sizeof(msg), "JEDEC %02X %02X %02X, want EF 40 18", id[0], id[1], id[2]);
            Health_Report(HC_FLASH, 1U, msg);
        }
    }

    /* SD card (mounted by DataLogger_Init) */
    if (DataLogger_IsMounted())
    {
        Health_Ok(HC_SD);
    }
    else
    {
        Health_Report(HC_SD, 1U, "SD not mounted (card/format)");
    }

    /* W5500 version register */
    W5500_Select(W5500_LAN);
    W5500_Reset(W5500_LAN);
    if (getVERSIONR() == 0x04U)
    {
        Health_Ok(HC_ETH);
    }
    else
    {
        Health_Report(HC_ETH, 1U, "W5500 version register != 0x04");
    }

    RESS_LOG("HEALTH", "boot probe done: %u active error(s)", (unsigned)Health_ActiveCount());
}
