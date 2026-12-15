#include "datalogger.h"
#include "fatfs.h"
#include "iwdg.h"
#include "health.h"
#include "sd_spi.h"
#include "ress_util.h"
#include "ress_app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DL_LOG_DIR "GWLOG2"
/* Room for the longest row: 64 text values of 32 characters. */
#define DL_ROW_SIZE 2560U

static bool s_mounted, s_mount_tried;
static uint32_t s_last_mount_try, s_fattime, s_rows_written;
static char s_row[DL_ROW_SIZE];
static DS3231_Time_t s_local;   /* local time of the record being written */

void DataLogger_Init(void)
{
    s_mounted = s_mount_tried = false;
    s_rows_written = 0U;
    RESS_LOG("LOGGER", "CSV files in %s%s", USERPath, DL_LOG_DIR);
}

void DataLogger_UpdateFatTime(const DS3231_Time_t *t)
{
    if (t == NULL || t->year < 1980U) return;
    s_fattime = ((uint32_t)(t->year - 1980U) << 25) | ((uint32_t)t->month << 21) |
                ((uint32_t)t->date << 16) | ((uint32_t)t->hour << 11) |
                ((uint32_t)t->minute << 5) | ((uint32_t)t->second >> 1);
}

uint32_t DataLogger_GetFatTime(void) { return s_fattime; }

static void InvalidateMount(void);

static bool EnsureMounted(void)
{
    if (s_mounted) return true;
    uint32_t now = HAL_GetTick();
    if (s_mount_tried && now - s_last_mount_try < DL_REMOUNT_RETRY_MS) return false;
    s_mount_tried = true;
    s_last_mount_try = now;
    HAL_IWDG_Refresh(&hiwdg);
    if (!SD_SPI_Init())
    {
        RESS_LOG("LOGGER", "SD mount failed; retry later");
        Health_Report(HC_SD, 1U, "SD no answer (card/wiring)");
        return false;
    }
    if (f_mount(&USERFatFS, USERPath, 1) != FR_OK)
    {
        RESS_LOG("LOGGER", "SD mount failed; retry later");
        Health_Report(HC_SD, 2U, "SD mount failed, need FAT32");
        return false;
    }
    s_mounted = true;
    Health_Ok(HC_SD);
    RESS_LOG("LOGGER", "SD mounted");
    return true;
}

bool DataLogger_CheckCard(void)
{
    static uint8_t sector[SD_SPI_BLOCK_SIZE];

    HAL_IWDG_Refresh(&hiwdg);
    /* "Mounted" is only a flag: read a sector to see the card is still there. */
    if (s_mounted && !SD_SPI_ReadBlocks(sector, 0U, 1U))
    {
        InvalidateMount();
    }
    s_mount_tried = false; /* asked explicitly: skip the retry delay */
    return EnsureMounted();
}

static void InvalidateMount(void)
{
    s_mounted = s_mount_tried = false;
    (void)f_mount(NULL, USERPath, 0);
}

static bool EnsureDirectories(void)
{
    char p[20];
    snprintf(p, sizeof(p), "%s%s", USERPath, DL_LOG_DIR);
    FRESULT fr = f_mkdir(p);
    return fr == FR_OK || fr == FR_EXIST;
}

/* Generic CSV: one file per device per day, one row per snapshot, one column per
 * published point. Names are 8.3 because long file names are off (_USE_LFN 0). */
static bool Append(size_t *len, const char *text)
{
    size_t n = strlen(text);
    if (*len + n >= sizeof(s_row)) return false;
    memcpy(&s_row[*len], text, n + 1U);
    *len += n;
    return true;
}

static bool BuildDeviceHeader(const CM_SnapshotPoint_t *points, uint8_t count, size_t *len)
{
    *len = 0U;
    /* The zone is part of the header, so a file never mixes two zones. */
    bool ok = Append(len, "timestamp_utc") && Append(len, RESS_App_TimezoneText()) &&
              Append(len, ",epoch,seq,device,online");
    for (uint8_t i = 0U; ok && i < count; i++)
    {
        ok = Append(len, ",") && Append(len, points[i].key);
    }
    return ok && Append(len, "\r\n");
}

/* A value that is missing (offline device, failed read) leaves its cell empty,
 * so the columns always line up with the header. */
static bool BuildDeviceRow(const RessSnapshot_t *s, const CM_DeviceSnapshot_t *d,
                           const CM_SnapshotPoint_t *points, size_t *len)
{
    int n = snprintf(s_row, sizeof(s_row), "%04u-%02u-%02u %02u:%02u:%02u,%lu,%lu,%s,%u",
                     (unsigned)s_local.year, (unsigned)s_local.month, (unsigned)s_local.date,
                     (unsigned)s_local.hour, (unsigned)s_local.minute, (unsigned)s_local.second,
                     (unsigned long)s->epoch, (unsigned long)s->seq, d->device_key,
                     d->online ? 1U : 0U);
    if (n <= 0 || (size_t)n >= sizeof(s_row)) return false;
    *len = (size_t)n;

    bool ok = true;
    for (uint8_t i = 0U; ok && i < d->point_count; i++)
    {
        const CM_PointValue_t *v = &points[i].value;
        char value[72] = "";
        if (d->online && v->valid)
        {
            switch (v->type)
            {
            case CM_VALUE_U32: snprintf(value, sizeof(value), "%lu", (unsigned long)v->value.u32); break;
            case CM_VALUE_I32: snprintf(value, sizeof(value), "%ld", (long)v->value.i32); break;
            case CM_VALUE_FLOAT: RESS_FmtFixed(value, sizeof(value), v->value.real, v->decimals); break;
            case CM_VALUE_FIXED: IO_FmtScaled(value, sizeof(value), v->value.u32, v->decimals); break;
            case CM_VALUE_TEXT:
                snprintf(value, sizeof(value), "%s", v->value.text);
                for (char *c = value; *c != '\0'; c++)
                {
                    if (*c == ',' || *c == '\r' || *c == '\n' || *c == '"') *c = ' ';
                }
                break;
            default: break;
            }
        }
        ok = Append(len, ",") && Append(len, value);
    }
    return ok && Append(len, "\r\n");
}

/* Does the file start with the header now held in s_row? */
static FRESULT HeaderMatches(FIL *f, size_t len, bool *match)
{
    char part[64];
    size_t done = 0U;
    FRESULT fr = f_lseek(f, 0U);
    *match = f_size(f) >= len;
    while (fr == FR_OK && *match && done < len)
    {
        UINT want = (UINT)((len - done) < sizeof(part) ? (len - done) : sizeof(part)), br = 0U;
        fr = f_read(f, part, want, &br);
        *match = fr == FR_OK && br == want && memcmp(part, &s_row[done], want) == 0;
        done += want;
    }
    return fr;
}

static bool WriteDeviceCsv(const RessSnapshot_t *s, const CM_DeviceSnapshot_t *d,
                           const CM_SnapshotPoint_t *points, char id)
{
    /* YYMMDD_N.CSV. N is the device number: 1..9, then A..G for 10..16, and I
     * for the board inputs (8.3
     * names have no room for two digits). If the device's points change during
     * the day the old columns no longer fit, so YYMMDDNB.CSV, ...NC.CSV follow.
     * The last name is reused rather than ever blocking telemetry. */
    static const char suffix[] = "_BCDEFGHIJKLMNOPQRSTUVWXYZ";
    char path[40] = "";
    FRESULT fr = FR_OK;

    for (uint8_t k = 0U; suffix[k] != '\0'; k++)
    {
        unsigned yy = s_local.year % 100U, mm = s_local.month, dd = s_local.date;
        if (k == 0U)
        {
            snprintf(path, sizeof(path), "%s%s/%02u%02u%02u_%c.CSV", USERPath, DL_LOG_DIR,
                     yy, mm, dd, id);
        }
        else
        {
            snprintf(path, sizeof(path), "%s%s/%02u%02u%02u%c%c.CSV", USERPath, DL_LOG_DIR,
                     yy, mm, dd, id, suffix[k]);
        }

        size_t len = 0U;
        if (!BuildDeviceHeader(points, d->point_count, &len)) { fr = FR_INVALID_PARAMETER; break; }
        FIL f; UINT bw = 0U;
        fr = f_open(&f, path, FA_OPEN_ALWAYS | FA_READ | FA_WRITE);
        if (fr != FR_OK) break;

        bool empty = f_size(&f) == 0U, match = true;
        if (!empty) fr = HeaderMatches(&f, len, &match);
        if (fr == FR_OK && !match && suffix[k + 1U] != '\0')
        {
            (void)f_close(&f);
            continue;
        }
        if (fr == FR_OK && empty)
        {
            fr = f_write(&f, s_row, (UINT)len, &bw);
            if (bw != (UINT)len) fr = FR_DISK_ERR;
        }
        if (fr == FR_OK) fr = f_lseek(&f, f_size(&f));
        if (fr == FR_OK && !BuildDeviceRow(s, d, points, &len)) fr = FR_INVALID_PARAMETER;
        if (fr == FR_OK)
        {
            fr = f_write(&f, s_row, (UINT)len, &bw);
            if (bw != (UINT)len) fr = FR_DISK_ERR;
        }
        if (fr == FR_OK) fr = f_sync(&f);
        FRESULT fc = f_close(&f);
        if (fr == FR_OK) fr = fc;
        break;
    }

    if (fr != FR_OK) RESS_LOG("LOGGER", "CSV %s: FatFs error %d", path, (int)fr);
    return fr == FR_OK;
}

static bool WriteGenericCsv(const RessSnapshot_t *s)
{
    for (uint8_t slot = 0U; slot < CM_MAX_DEVICES; slot++)
    {
        const CM_DeviceSnapshot_t *d = &s->modbus.devices[slot];
        if (!d->enabled) continue;
        HAL_IWDG_Refresh(&hiwdg);
        if (!WriteDeviceCsv(s, d, &s->modbus.points[d->first_point], "123456789ABCDEFG"[slot]))
            return false;
    }
    if (s->io.count > 0U)
    {
        CM_DeviceSnapshot_t d = { .enabled = true, .online = true, .device_key = IO_DEVICE_KEY,
                                  .point_count = s->io.count };
        HAL_IWDG_Refresh(&hiwdg);
        if (!WriteDeviceCsv(s, &d, s->io.points, 'I')) return false;
    }
    HAL_IWDG_Refresh(&hiwdg);
    return true;
}

bool DataLogger_AppendLine(const char *name, const char *header, const char *line)
{
    if (!EnsureMounted() || !EnsureDirectories()) return false;
    char path[40];
    snprintf(path, sizeof(path), "%s%s/%s", USERPath, DL_LOG_DIR, name);
    FIL f; UINT bw = 0U;
    HAL_IWDG_Refresh(&hiwdg);
    FRESULT fr = f_open(&f, path, FA_OPEN_ALWAYS | FA_WRITE);
    if (fr != FR_OK) return false;
    if (f_size(&f) == 0U) fr = f_write(&f, header, (UINT)strlen(header), &bw);
    else fr = f_lseek(&f, f_size(&f));
    if (fr == FR_OK) fr = f_write(&f, line, (UINT)strlen(line), &bw);
    FRESULT fc = f_close(&f);
    HAL_IWDG_Refresh(&hiwdg);
    return fr == FR_OK && fc == FR_OK;
}

bool DataLogger_WriteCsv(const RessSnapshot_t *s)
{
    if (s == NULL || !s->time_valid || !EnsureMounted() || !EnsureDirectories()) return false;
    s_local = s->time;
    RESS_App_LocalTime(s->epoch, &s_local);
    if (!WriteGenericCsv(s))
    {
        InvalidateMount();
        return false;
    }
    s_rows_written++;
    RESS_LOG("LOGGER", "saved to SD seq=%lu", (unsigned long)s->seq);
    return true;
}

uint32_t DataLogger_GetRowsWritten(void) { return s_rows_written; }
bool DataLogger_IsMounted(void) { return s_mounted; }
