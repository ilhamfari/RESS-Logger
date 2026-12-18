#include "settings_store.h"
#include "at24c256.h"
#include "configurable_modbus.h"
#include "health.h"
#include "i2c.h"
#include "iwdg.h"
#include "ress_sensors.h"
#include "ress_config.h"
#include "ress_util.h"
#include <stddef.h>
#include <string.h>

#define ADDR_INTERVAL   0x0000U
#define ADDR_TIMEZONE   0x0010U
#define ADDR_RELAYS     0x0020U
#define ADDR_HEADER     0x0040U
#define ADDR_ETH        0x0060U      /* between the Modbus header and the device table */
#define MAGIC_ETH       0x48544552UL /* "RETH" */
#define ADDR_DEVICES    0x0080U
#define ADDR_IO         0x7E00U
#define ADDR_COUNTERS   0x7F00U      /* two copies, one EEPROM page apart */
#define MAGIC_IO        0x52494F43UL /* "RIOC" */
#define MAGIC_COUNTERS  0x52504C53UL /* "RPLS" */
#define CHUNK           64U          /* EEPROM page size */
#define MAGIC_CONFIG    0x32464352UL /* "RCF2": shared point pool */
#define MAGIC_INTERVAL  0x52494E54UL /* "RINT" */
#define MAGIC_RELAYS    0x52524C59UL /* "RRLY" */
#define MAGIC_TIMEZONE  0x52545A4EUL /* "RTZN" */
#define DEVICES_SIZE    ((uint32_t)CM_MAX_DEVICES * sizeof(CM_DeviceConfig_t))
#define ADDR_POINTS     (ADDR_DEVICES + DEVICES_SIZE)   /* only the used points */

/* The ESP32's backup copies sit just below the input setup:
 * [Modbus setup] ... [net header + data] [names header + data] [IO] [counters] */
#define MAGIC_BACKUP    0x504B4252UL /* "RBKP" */
#define BK_HEADER       64U          /* one EEPROM page per header */
#define BK_MAX_NET      2048U
#define BK_MAX_NAMES    10240U
#define ADDR_BK_NAMES   (ADDR_IO - BK_HEADER - BK_MAX_NAMES)
#define ADDR_BK_NET     (ADDR_BK_NAMES - BK_HEADER - BK_MAX_NET)

_Static_assert(ADDR_DEVICES + CM_MAX_DEVICES * sizeof(CM_DeviceConfig_t) +
               CM_MAX_POINTS * sizeof(CM_PointConfig_t) <= ADDR_BK_NET,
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

typedef struct
{
    uint32_t magic;
    uint32_t crc;
    IO_ChannelConfig_t channel[IO_COUNT];
} IoRecord_t;

typedef struct
{
    uint32_t magic;
    uint32_t crc;           /* of cfg */
    Eth_Config_t cfg;
} EthRecord_t;

_Static_assert(ADDR_HEADER + sizeof(ConfigHeader_t) <= ADDR_ETH &&
               ADDR_ETH + sizeof(EthRecord_t) <= ADDR_DEVICES,
               "Ethernet setting does not fit before the device table");

typedef struct
{
    uint32_t magic;
    uint32_t serial;    /* the newer of the two copies has the higher one */
    uint32_t pulses[IO_DI_COUNT];
    uint32_t crc;       /* of everything before it */
} CounterRecord_t;

_Static_assert(ADDR_IO + sizeof(IoRecord_t) <= ADDR_COUNTERS && sizeof(CounterRecord_t) <= CHUNK,
               "board input settings overlap");

static AT24C256_Handle_t s_eeprom;
static uint32_t s_counter_serial;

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

bool Settings_LoadEth(Eth_Config_t *cfg)
{
    EthRecord_t r;
    if (!Read(ADDR_ETH, &r, sizeof(r)) || r.magic != MAGIC_ETH ||
        r.crc != Hash(2166136261UL, (const uint8_t *)&r.cfg, sizeof(r.cfg)))
    {
        return false;
    }
    *cfg = r.cfg;
    return true;
}

bool Settings_SaveEth(const Eth_Config_t *cfg)
{
    EthRecord_t r;
    memset(&r, 0, sizeof(r));
    r.magic = MAGIC_ETH;
    r.cfg = *cfg;
    r.crc = Hash(2166136261UL, (const uint8_t *)&r.cfg, sizeof(r.cfg));
    bool ok = Update(ADDR_ETH, &r, sizeof(r));
    if (!ok) Health_Report(HC_EEPROM, 3U, "Ethernet setting write failed (check WP jumper J10)");
    return ok;
}

bool Settings_LoadIo(void)
{
    IoRecord_t r;
    if (!Read(ADDR_IO, &r, sizeof(r)) || r.magic != MAGIC_IO ||
        r.crc != Hash(2166136261UL, (const uint8_t *)r.channel, sizeof(r.channel)))
    {
        return false;
    }
    return RESS_IO_Load(r.channel);
}

bool Settings_SaveIo(void)
{
    IoRecord_t r;
    memset(&r, 0, sizeof(r));
    r.magic = MAGIC_IO;
    memcpy(r.channel, RESS_IO_GetConfig(), sizeof(r.channel));
    r.crc = Hash(2166136261UL, (const uint8_t *)r.channel, sizeof(r.channel));
    bool ok = Update(ADDR_IO, &r, sizeof(r));
    if (!ok) Health_Report(HC_EEPROM, 3U, "input setup write failed (check WP jumper J10)");
    return ok;
}

static bool ReadCounters(uint8_t copy, CounterRecord_t *r)
{
    return Read((uint16_t)(ADDR_COUNTERS + copy * CHUNK), r, sizeof(*r)) &&
           r->magic == MAGIC_COUNTERS &&
           r->crc == Hash(2166136261UL, (const uint8_t *)r, sizeof(*r) - sizeof(r->crc));
}

bool Settings_LoadCounters(uint32_t *pulses, uint8_t count)
{
    CounterRecord_t r, best;
    bool found = false;
    memset(&best, 0, sizeof(best));
    for (uint8_t copy = 0U; copy < 2U; copy++)
    {
        if (ReadCounters(copy, &r) && (!found || r.serial > best.serial))
        {
            best = r;
            found = true;
        }
    }
    s_counter_serial = best.serial;
    if (!found) return false;
    for (uint8_t i = 0U; i < count && i < IO_DI_COUNT; i++) pulses[i] = best.pulses[i];
    return true;
}

/* The two copies take turns: a power cut keeps the older one. */
bool Settings_SaveCounters(const uint32_t *pulses, uint8_t count)
{
    CounterRecord_t r;
    memset(&r, 0, sizeof(r));
    r.magic = MAGIC_COUNTERS;
    r.serial = s_counter_serial + 1U;
    for (uint8_t i = 0U; i < count && i < IO_DI_COUNT; i++) r.pulses[i] = pulses[i];
    r.crc = Hash(2166136261UL, (const uint8_t *)&r, sizeof(r) - sizeof(r.crc));
    if (!Update((uint16_t)(ADDR_COUNTERS + (r.serial & 1U) * CHUNK), &r, sizeof(r)))
    {
        Health_Report(HC_EEPROM, 3U, "counter write failed (check WP jumper J10)");
        return false;
    }
    s_counter_serial = r.serial;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Backup copies of the ESP32's settings                                      */
/* ------------------------------------------------------------------------- */

typedef struct
{
    uint32_t magic;
    uint32_t stamp;
    uint32_t crc;       /* of the data */
    uint16_t len;
    uint16_t id;
    uint32_t check;     /* of the fields above */
} BackupHeader_t;

_Static_assert(sizeof(BackupHeader_t) <= BK_HEADER, "backup header too large");

static struct
{
    bool open;
    uint8_t id;
    uint16_t len;
    uint16_t next;      /* next expected offset: a lost frame is noticed */
    uint32_t crc;
    uint32_t stamp;
} s_bk;

static bool BackupArea(uint8_t id, uint16_t *addr, uint16_t *cap)
{
    if (id == BACKUP_NET) { *addr = (uint16_t)ADDR_BK_NET; *cap = (uint16_t)BK_MAX_NET; return true; }
    if (id == BACKUP_NAMES) { *addr = (uint16_t)ADDR_BK_NAMES; *cap = (uint16_t)BK_MAX_NAMES; return true; }
    return false;
}

static uint32_t BackupCheck(const BackupHeader_t *h)
{
    return Hash(2166136261UL, (const uint8_t *)h, offsetof(BackupHeader_t, check));
}

bool Backup_Info(uint8_t id, uint16_t *len, uint32_t *crc, uint32_t *stamp)
{
    uint16_t addr, cap;
    BackupHeader_t h;
    if (!BackupArea(id, &addr, &cap) || !Read(addr, &h, sizeof(h))) return false;
    if (h.magic != MAGIC_BACKUP || h.id != id || h.len == 0U || h.len > cap || h.check != BackupCheck(&h))
    {
        return false;
    }
    if (len != NULL) *len = h.len;
    if (crc != NULL) *crc = h.crc;
    if (stamp != NULL) *stamp = h.stamp;
    return true;
}

bool Backup_Begin(uint8_t id, uint16_t len, uint32_t crc, uint32_t stamp)
{
    uint16_t addr, cap;
    s_bk.open = false;
    if (!BackupArea(id, &addr, &cap) || len == 0U || len > cap) return false;

    BackupHeader_t none;
    memset(&none, 0, sizeof(none));              /* the old copy is gone from here on */
    if (!Update(addr, &none, sizeof(none)))
    {
        Health_Report(HC_EEPROM, 3U, "backup write failed (check WP jumper J10)");
        return false;
    }
    s_bk.open = true;
    s_bk.id = id;
    s_bk.len = len;
    s_bk.next = 0U;
    s_bk.crc = crc;
    s_bk.stamp = stamp;
    return true;
}

bool Backup_Write(uint8_t id, uint16_t offset, const uint8_t *data, uint16_t n)
{
    uint16_t addr, cap;
    if (s_bk.open && id == s_bk.id && n != 0U && offset < s_bk.next &&
        (uint32_t)offset + n == s_bk.next)
    {
        return true;    /* the last chunk again: its ACK was lost on the way */
    }
    if (!s_bk.open || id != s_bk.id || offset != s_bk.next || n == 0U ||
        (uint32_t)offset + n > s_bk.len || !BackupArea(id, &addr, &cap))
    {
        return false;
    }
    if (!Update((uint16_t)(addr + BK_HEADER + offset), data, n))
    {
        s_bk.open = false;
        Health_Report(HC_EEPROM, 3U, "backup write failed (check WP jumper J10)");
        return false;
    }
    s_bk.next = (uint16_t)(offset + n);
    return true;
}

bool Backup_End(uint8_t id)
{
    uint16_t addr, cap;
    if (!s_bk.open || id != s_bk.id || s_bk.next != s_bk.len || !BackupArea(id, &addr, &cap))
    {
        s_bk.open = false;
        return false;
    }
    s_bk.open = false;

    /* Read it back: what the EEPROM holds must match what the ESP32 sent. */
    uint8_t part[CHUNK];
    uint32_t crc = 2166136261UL;
    for (uint16_t off = 0U; off < s_bk.len; off = (uint16_t)(off + CHUNK))
    {
        uint16_t rest = (uint16_t)(s_bk.len - off);
        uint16_t n = rest < CHUNK ? rest : (uint16_t)CHUNK;
        if (!Read((uint16_t)(addr + BK_HEADER + off), part, n)) return false;
        crc = Hash(crc, part, n);
    }
    if (crc != s_bk.crc) return false;

    BackupHeader_t h;
    memset(&h, 0, sizeof(h));
    h.magic = MAGIC_BACKUP;
    h.stamp = s_bk.stamp;
    h.crc = s_bk.crc;
    h.len = s_bk.len;
    h.id = id;
    h.check = BackupCheck(&h);
    if (!Update(addr, &h, sizeof(h)))
    {
        Health_Report(HC_EEPROM, 3U, "backup write failed (check WP jumper J10)");
        return false;
    }
    return true;
}

bool Backup_Read(uint8_t id, uint16_t offset, uint8_t *data, uint16_t n)
{
    uint16_t addr, cap, len;
    if (!Backup_Info(id, &len, NULL, NULL) || !BackupArea(id, &addr, &cap) ||
        n == 0U || (uint32_t)offset + n > len)
    {
        return false;
    }
    return Read((uint16_t)(addr + BK_HEADER + offset), data, n);
}
