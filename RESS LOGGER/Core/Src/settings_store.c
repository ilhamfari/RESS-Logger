#include "settings_store.h"
#include "at24c256.h"
#include "configurable_modbus.h"
#include "health.h"
#include "i2c.h"
#include "iwdg.h"
#include "ress_config.h"
#include "ress_util.h"
#include <string.h>

#define ADDR_INTERVAL   0x0000U
#define ADDR_TIMEZONE   0x0010U
#define ADDR_RELAYS     0x0020U
#define ADDR_HEADER     0x0040U
#define ADDR_DEVICES    0x0080U
#define CHUNK           64U          /* EEPROM page size */
#define MAGIC_CONFIG    0x32464352UL /* "RCF2": shared point pool */
#define MAGIC_INTERVAL  0x52494E54UL /* "RINT" */
#define MAGIC_RELAYS    0x52524C59UL /* "RRLY" */
#define MAGIC_TIMEZONE  0x52545A4EUL /* "RTZN" */
#define DEVICES_SIZE    ((uint32_t)CM_MAX_DEVICES * sizeof(CM_DeviceConfig_t))
#define ADDR_POINTS     (ADDR_DEVICES + DEVICES_SIZE)   /* only the used points */

_Static_assert(ADDR_DEVICES + CM_MAX_DEVICES * sizeof(CM_DeviceConfig_t) +
               CM_MAX_POINTS * sizeof(CM_PointConfig_t) <= 32768U,
               "Modbus setup does not fit in the EEPROM");

typedef struct
{
    uint32_t magic;
    uint32_t revision;
    uint16_t size;      /* of the device table: guards against a changed layout */
    uint16_t points;
    uint32_t crc;
} ConfigHeader_t;

typedef struct
{
    uint32_t magic;
    uint16_t minutes;
    uint16_t inverted;
} IntervalRecord_t;

typedef struct
{
    uint32_t magic;
    int16_t minutes;
    int16_t inverted;
} TimezoneRecord_t;

typedef struct
{
    uint32_t magic;
    uint8_t mask;
    uint8_t inverted;
    uint16_t reserved;
} RelayRecord_t;

static AT24C256_Handle_t s_eeprom;

static uint32_t Hash(uint32_t h, const uint8_t *data, uint32_t len)
{
    while (len-- > 0U)
    {
        h = (h ^ *data++) * 16777619UL;
    }
    return h;
}

static bool Read(uint16_t addr, void *data, uint32_t len)
{
    uint8_t *p = data;
    while (len > 0U)
    {
        uint16_t n = (uint16_t)(len < 256U ? len : 256U);
        HAL_IWDG_Refresh(&hiwdg);
        if (AT24C256_Read(&s_eeprom, addr, p, n) != HAL_OK) return false;
        addr = (uint16_t)(addr + n);
        p += n;
        len -= n;
    }
    return true;
}

/* Write only the pages that differ, to spare the EEPROM. */
static bool Update(uint16_t addr, const void *data, uint32_t len)
{
    const uint8_t *p = data;
    uint8_t old[CHUNK];
    while (len > 0U)
    {
        uint16_t n = (uint16_t)(len < CHUNK ? len : CHUNK);
        HAL_IWDG_Refresh(&hiwdg);
        if (AT24C256_Read(&s_eeprom, addr, old, n) != HAL_OK) return false;
        if (memcmp(old, p, n) != 0 && AT24C256_Write(&s_eeprom, addr, p, n) != HAL_OK) return false;
        addr = (uint16_t)(addr + n);
        p += n;
        len -= n;
    }
    return true;
}

void Settings_Init(void)
{
    AT24C256_Init(&s_eeprom, &hi2c1);
}

bool Settings_LoadConfig(void)
{
    ConfigHeader_t h;
    if (!Read(ADDR_HEADER, &h, sizeof(h)))
    {
        Health_Report(HC_EEPROM, 1U, "cannot read stored setup");
        return false;
    }
    if (h.magic != MAGIC_CONFIG || h.size != DEVICES_SIZE || h.points > CM_MAX_POINTS)
    {
        RESS_LOG("SET", "no stored Modbus setup yet");
        return false;
    }

    (void)CM_StageBegin(h.revision);
    CM_DeviceConfig_t *devices = CM_StageDevices();
    CM_PointConfig_t *points = CM_StagePoints();
    uint32_t points_size = (uint32_t)h.points * sizeof(*points);
    if (!Read(ADDR_DEVICES, devices, DEVICES_SIZE) || !Read(ADDR_POINTS, points, points_size))
    {
        return false;
    }
    uint32_t crc = Hash(2166136261UL, (const uint8_t *)devices, DEVICES_SIZE);
    crc = Hash(crc, (const uint8_t *)points, points_size);
    if (crc != h.crc)
    {
        Health_Report(HC_EEPROM, 2U, "stored setup CRC bad");
        return false;
    }

    char reason[64] = "bad point table";
    if (!CM_StageLoaded(h.points) || !CM_StageCommit(h.revision, reason, sizeof(reason)))
    {
        RESS_LOG("SET", "stored setup rejected: %s", reason);
        return false;
    }
    RESS_LOG("SET", "Modbus setup revision %lu restored from EEPROM", (unsigned long)h.revision);
    return true;
}

bool Settings_SaveConfig(void)
{
    uint16_t count = 0U;
    const CM_DeviceConfig_t *devices = CM_GetDevices();
    const CM_PointConfig_t *points = CM_GetPoints(&count);
    uint32_t points_size = (uint32_t)count * sizeof(*points);

    ConfigHeader_t h = { MAGIC_CONFIG, CM_GetRevision(), (uint16_t)DEVICES_SIZE, count, 0U };
    h.crc = Hash(2166136261UL, (const uint8_t *)devices, DEVICES_SIZE);
    h.crc = Hash(h.crc, (const uint8_t *)points, points_size);

    bool ok = Update(ADDR_DEVICES, devices, DEVICES_SIZE) &&
              Update((uint16_t)ADDR_POINTS, points, points_size);
    /* Header last: an interrupted save fails the CRC instead of loading halves. */
    ok = ok && Update(ADDR_HEADER, &h, sizeof(h));
    if (ok)
    {
        RESS_LOG("SET", "Modbus setup revision %lu stored", (unsigned long)h.revision);
    }
    else
    {
        Health_Report(HC_EEPROM, 3U, "setup write failed (check WP jumper J10)");
    }
    return ok;
}

int16_t Settings_LoadTimezone(int16_t fallback)
{
    TimezoneRecord_t r;
    if (!Read(ADDR_TIMEZONE, &r, sizeof(r)) || r.magic != MAGIC_TIMEZONE ||
        r.inverted != (int16_t)~r.minutes)
    {
        return fallback;
    }
    return r.minutes;
}

bool Settings_SaveTimezone(int16_t minutes)
{
    TimezoneRecord_t r = { MAGIC_TIMEZONE, minutes, (int16_t)~minutes };
    bool ok = Update(ADDR_TIMEZONE, &r, sizeof(r));
    if (!ok) Health_Report(HC_EEPROM, 3U, "time zone write failed (check WP jumper J10)");
    return ok;
}

bool Settings_LoadRelays(uint8_t *mask)
{
    RelayRecord_t r;
    if (!Read(ADDR_RELAYS, &r, sizeof(r)) || r.magic != MAGIC_RELAYS ||
        r.inverted != (uint8_t)~r.mask)
    {
        return false;
    }
    if (mask != NULL) *mask = r.mask;
    return true;
}

bool Settings_SaveRelays(uint8_t mask)
{
    RelayRecord_t r = { MAGIC_RELAYS, mask, (uint8_t)~mask, 0U };
    bool ok = Update(ADDR_RELAYS, &r, sizeof(r));
    if (!ok) Health_Report(HC_EEPROM, 3U, "relay state write failed (check WP jumper J10)");
    return ok;
}

uint16_t Settings_LoadInterval(uint16_t fallback)
{
    IntervalRecord_t r;
    if (!Read(ADDR_INTERVAL, &r, sizeof(r)) || r.magic != MAGIC_INTERVAL ||
        r.inverted != (uint16_t)~r.minutes || r.minutes == 0U)
    {
        return fallback;
    }
    return r.minutes;
}

bool Settings_SaveInterval(uint16_t minutes)
{
    IntervalRecord_t r = { MAGIC_INTERVAL, minutes, (uint16_t)~minutes };
    bool ok = Update(ADDR_INTERVAL, &r, sizeof(r));
    if (!ok) Health_Report(HC_EEPROM, 3U, "interval write failed (check WP jumper J10)");
    return ok;
}
