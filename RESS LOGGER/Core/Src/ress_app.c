#include "ress_app.h"
#include "ress_config.h"
#include "ress_util.h"
#include "ress_snapshot.h"
#include "modbus_master.h"
#include "power_meter.h"
#include "inverters.h"
#include "relay.h"
#include "datalogger.h"
#include "esp_bridge.h"
#include "esp_watch.h"
#include "flash_queue.h"
#include "iwdg.h"
#include "settings_store.h"
#include "configurable_modbus.h"
#include "health.h"
#include "ress_sensors.h"
#include "i2c.h"
#include "usart.h"
#include <stdio.h>
#include <string.h>

static DS3231_Time_t   s_now;
static bool            s_time_valid;
static uint32_t        s_last_rtc_tick;
static uint32_t        s_last_rtc_warn_tick;
static RessTimeSource_t s_time_src;
static uint32_t        s_sync_tick;
static uint32_t        s_last_time_req;
static DS3231_Handle_t s_rtc;
static uint32_t        s_next_rtc_tick;
static bool            s_rtc_bad;          /* last write failed: do not read it */
static int16_t         s_tz_min = RESS_TZ_DEFAULT_MIN;
static char            s_tz_text[12] = "+07:00";

/* One record buffer: taken, stored and read back one at a time (it is large). */
static RessSnapshot_t  s_record;
static uint32_t        s_last_seq;

/* Recording and sending are driven by the STM32, not by the ESP32. */
#define DEFAULT_INTERVAL_MIN  1U
#define SEND_ACK_TIMEOUT_MS   30000UL
#define SEND_RETRY_MS         10000UL
#define SEND_GAP_MS           500UL
#define SD_COPY_GAP_MS        100UL    /* between records copied to the card */
#define SD_RETRY_MS           10000UL

static uint16_t        s_interval_min = DEFAULT_INTERVAL_MIN;
static uint32_t        s_last_bucket;      /* interval already recorded */
static bool            s_config_dirty;     /* setup accepted, not yet stored */
static uint32_t        s_inflight_seq;     /* sent, waiting for $ACK,TELE */
static uint32_t        s_inflight_tick;
static uint32_t        s_next_send_tick;
static uint32_t        s_next_copy_tick;   /* SD card writer */

#define UNIX_EPOCH_2026_UTC  1767225600UL

/* ------------------------------------------------------------------------- */
/* Time                                                                       */
/* ------------------------------------------------------------------------- */

static void IncrementSecond(DS3231_Time_t *t)
{
    static const uint8_t dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    t->second++;
    if (t->second < 60U) return;
    t->second = 0;
    t->minute++;
    if (t->minute < 60U) return;
    t->minute = 0;
    t->hour++;
    if (t->hour < 24U) return;
    t->hour = 0;
    t->date++;

    uint8_t dmax = dim[t->month - 1U];
    if (t->month == 2U && ((t->year % 4U) == 0U && ((t->year % 100U) != 0U || (t->year % 400U) == 0U)))
    {
        dmax = 29U;
    }
    if (t->date <= dmax) return;
    t->date = 1U;
    t->month++;
    if (t->month <= 12U) return;
    t->month = 1U;
    t->year++;
}

static uint32_t SecondsSince2026(const DS3231_Time_t *t);
static void UpdateFatTime(void);

/* Software clock: advanced from HAL_GetTick(), set by ESP32 NTP, the console or
 * the DS3231 (see SyncWithRtc). It never waits for the ESP32. */
static void RefreshTime(void)
{
    uint32_t tick = HAL_GetTick();
    uint32_t dt = tick - s_last_rtc_tick;
    if (dt < RESS_RTC_REFRESH_MS)
    {
        return;
    }

    uint32_t elapsed_s = dt / 1000U;
    s_last_rtc_tick += elapsed_s * 1000U; /* keep the sub-second remainder: no drift */

    if (s_time_valid)
    {
        while (elapsed_s-- > 0U)
        {
            IncrementSecond(&s_now);
        }
        UpdateFatTime();
    }
    else if ((tick - s_last_rtc_warn_tick) >= 30000U)
    {
        s_last_rtc_warn_tick = tick;
        RESS_LOG("TIME", "NOT valid, waiting for the RTC, NTP from the ESP32 or SETTIME");
    }
}

static void ForceTimeRefresh(void)
{
    RefreshTime(); /* catches up all whole seconds elapsed so far */
}

/* Seconds since 2026-01-01 00:00:00; 0 if before that. */
static uint32_t SecondsSince2026(const DS3231_Time_t *t)
{
    static const uint16_t cum[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    if (t->year < 2026U || t->month < 1U || t->month > 12U)
    {
        return 0;
    }

    uint32_t days = 0;
    for (uint16_t y = 2026U; y < t->year; y++)
    {
        days += ((y % 4U) == 0U) ? 366U : 365U;
    }
    days += cum[t->month - 1U];
    if (t->month > 2U && (t->year % 4U) == 0U)
    {
        days += 1U;
    }
    days += (uint32_t)(t->date - 1U);

    return days * 86400UL + (uint32_t)t->hour * 3600UL + (uint32_t)t->minute * 60UL + t->second;
}

/* Convert a UTC Unix timestamp to the plain date/time structure used by the
 * logger.  This lets a delayed main-loop task retain its scheduled minute. */
static bool EpochToDateTime(uint32_t epoch, DS3231_Time_t *out)
{
    static const uint8_t dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (out == NULL || epoch < UNIX_EPOCH_2026_UTC)
    {
        return false;
    }

    uint32_t days = epoch / 86400UL;
    uint32_t sod = epoch % 86400UL;
    uint16_t year = 1970U;

    for (;;)
    {
        uint16_t diy = ((year % 4U) == 0U && ((year % 100U) != 0U || (year % 400U) == 0U)) ? 366U : 365U;
        if (days < diy) break;
        days -= diy;
        year++;
    }

    uint8_t month = 1U;
    while (month <= 12U)
    {
        uint8_t mdays = dim[month - 1U];
        if (month == 2U && ((year % 4U) == 0U && ((year % 100U) != 0U || (year % 400U) == 0U)))
        {
            mdays = 29U;
        }
        if (days < mdays) break;
        days -= mdays;
        month++;
    }

    *out = (DS3231_Time_t){
        year, month, (uint8_t)(days + 1U),
        (uint8_t)(sod / 3600UL),
        (uint8_t)((sod % 3600UL) / 60UL),
        (uint8_t)(sod % 60UL)
    };
    return true;
}

/* ------------------------------------------------------------------------- */
/* Time zone                                                                  */
/* ------------------------------------------------------------------------- */

static void SetTimezone(int16_t minutes)
{
    if (minutes < -720 || minutes > 840) return;
    s_tz_min = minutes;
    unsigned m = (unsigned)(minutes < 0 ? -minutes : minutes);
    snprintf(s_tz_text, sizeof(s_tz_text), "%c%02u:%02u", minutes < 0 ? '-' : '+',
             m / 60U, m % 60U);
}

void RESS_App_LocalTime(uint32_t epoch, DS3231_Time_t *out)
{
    if (epoch >= UNIX_EPOCH_2026_UTC)
    {
        (void)EpochToDateTime(epoch + (uint32_t)((int32_t)s_tz_min * 60), out);
    }
}

static void UpdateFatTime(void)
{
    DS3231_Time_t local = s_now; /* FAT file times are local time */
    RESS_App_LocalTime(UNIX_EPOCH_2026_UTC + SecondsSince2026(&s_now), &local);
    DataLogger_UpdateFatTime(&local);
}

/* ------------------------------------------------------------------------- */
/* RTC                                                                        */
/* ------------------------------------------------------------------------- */

/* The DS3231 keeps the time while the ESP32 gives none: read at boot, then every
 * minute to correct the drift of the software clock. A missing or failing chip
 * is tried again later and never holds the loop longer than the I2C timeouts. */
static void SyncWithRtc(void)
{
    uint32_t tick = HAL_GetTick();
    if (s_rtc_bad || (int32_t)(tick - s_next_rtc_tick) < 0) return;
    s_next_rtc_tick = tick + RESS_RTC_RETRY_MS;

    HAL_IWDG_Refresh(&hiwdg);
    if (HAL_I2C_IsDeviceReady(&hi2c1, DS3231_ADDR, 1U, 20U) != HAL_OK)
    {
        Health_Report(HC_RTC, 1U, "DS3231 0x68 no ACK (check I2C pull-ups)");
        return;
    }
    DS3231_Time_t rtc;
    if (DS3231_GetTime(&s_rtc, &rtc) != HAL_OK || rtc.year < 2026U || rtc.year > 2099U ||
        rtc.month < 1U || rtc.month > 12U || rtc.date < 1U || rtc.date > 31U ||
        rtc.hour > 23U || rtc.minute > 59U || rtc.second > 59U)
    {
        Health_Report(HC_RTC, 2U, "DS3231 time invalid / oscillator stopped");
        return;
    }
    s_next_rtc_tick = tick + RESS_RTC_SYNC_MS;
    Health_Ok(HC_RTC);
    RefreshTime();

    int32_t diff = (int32_t)(SecondsSince2026(&rtc) - SecondsSince2026(&s_now));
    if (!s_time_valid || diff >= 2 || diff <= -2) /* 1 s is only rounding */
    {
        RESS_LOG("TIME", "clock %s from the RTC: %04u-%02u-%02u %02u:%02u:%02u UTC",
                 s_time_valid ? "corrected" : "set", (unsigned)rtc.year, (unsigned)rtc.month,
                 (unsigned)rtc.date, (unsigned)rtc.hour, (unsigned)rtc.minute,
                 (unsigned)rtc.second);
        s_now = rtc;
        s_time_valid = true;
        s_last_rtc_tick = HAL_GetTick();
        UpdateFatTime();
    }
    /* The RTC is the source in use unless a time was received lately. */
    if (s_time_src == TIME_SRC_NONE || s_time_src == TIME_SRC_RTC ||
        HAL_GetTick() - s_sync_tick >= RESS_NTP_FRESH_MS)
    {
        s_time_src = TIME_SRC_RTC;
        s_sync_tick = HAL_GetTick();
    }
}

/* ------------------------------------------------------------------------- */
/* Snapshot                                                                   */
/* ------------------------------------------------------------------------- */

/* Sequence = seconds since 2026-01-01 (unique across reboots), forced to be
 * strictly increasing even if the RTC is invalid or two snapshots share a
 * second. */
static uint32_t NextSeq(const DS3231_Time_t *timestamp)
{
    uint32_t seq = s_time_valid ? SecondsSince2026(timestamp) : 0U;
    if (seq <= s_last_seq)
    {
        seq = s_last_seq + 1U;
    }
    s_last_seq = seq;
    return seq;
}

static void TakeSnapshot(uint32_t scheduled_epoch, int16_t rssi, uint32_t uptime,
                         const char *fw_version)
{
    RessSnapshot_t *s = &s_record;
    memset(s, 0, sizeof(*s));

    ForceTimeRefresh();
    s->valid = true;
    s->time = s_now;
    (void)EpochToDateTime(scheduled_epoch, &s->time);
    /* CSV and MQTT timestamps are minute buckets, even when execution of the
     * queued task happens several seconds late. */
    s->time.second = 0U;
    if (scheduled_epoch == 0U && s_time_valid)
    {
        scheduled_epoch = UNIX_EPOCH_2026_UTC + SecondsSince2026(&s->time);
    }
    s->seq = NextSeq(&s->time);
    s->epoch = scheduled_epoch;
    s->time_valid = s_time_valid;
    (void)CM_GetSnapshot(&s->modbus);
    RESS_IO_GetSnapshot(&s->io);
    s->relays = Relay_GetMask();
    if (fw_version != NULL && fw_version[0] != '\0')
    {
        s->gateway_health_valid = true;
        s->gateway_rssi = rssi;
        s->gateway_uptime = uptime;
        snprintf(s->gateway_fw_version, sizeof(s->gateway_fw_version), "%s", fw_version);
    }

    RESS_LOG("APP", "snapshot seq=%lu devices=%u cfg=%lu relays=0x%X", (unsigned long)s->seq,
             (unsigned)s->modbus.device_count, (unsigned long)s->modbus.revision,
             (unsigned)s->relays);
}

/* Take a snapshot and log it to SD. Offline devices are written as NA, so a
 * row is written whenever the clock is valid. */
static bool SnapshotAndLog(uint32_t scheduled_epoch, int16_t rssi, uint32_t uptime,
                           const char *fw_version)
{
    TakeSnapshot(scheduled_epoch, rssi, uptime, fw_version);
    if (FlashQueue_Push(&s_record))
    {
        s_next_send_tick = s_next_copy_tick = HAL_GetTick();
        return true;
    }

    /* Flash unusable: keep the archive, and offer the record to MQTT once. */
    RESS_LOG("APP", "flash queue unavailable: writing straight to SD");
    const EspStatus_t *esp = EspWatch_Status();
    if (esp != NULL && esp->mqtt) (void)ESP_Bridge_SendSnapshot(&s_record);
    return DataLogger_WriteCsv(&s_record);
}

static bool DataWaiting(void)
{
    return FlashQueue_Waiting(FQ_MQTT) > 0U;
}

/* ------------------------------------------------------------------------- */
/* ESP32 bridge handlers                                                      */
/* ------------------------------------------------------------------------- */

static void OnStat(const EspStatus_t *status)
{
    const EspStatus_t *before = EspWatch_Status();
    if (status->mqtt && (before == NULL || !before->mqtt))
    {
        s_next_send_tick = HAL_GetTick(); /* broker is back: send at once */
    }
    EspWatch_OnHeartbeat(status);

    if (status->tz_valid && status->tz_minutes != s_tz_min &&
        status->tz_minutes >= -720 && status->tz_minutes <= 840)
    {
        SetTimezone(status->tz_minutes);
        (void)Settings_SaveTimezone(s_tz_min);
        if (s_time_valid) UpdateFatTime();
        RESS_LOG("APP", "time zone is now UTC%s", s_tz_text);
    }

    if (status->interval_min >= 1U && status->interval_min <= 1440U &&
        status->interval_min != s_interval_min)
    {
        s_interval_min = status->interval_min;
        s_last_bucket = 0U;
        (void)Settings_SaveInterval(s_interval_min);
        RESS_LOG("APP", "record interval is now %u min", (unsigned)s_interval_min);
    }
    (void)ESP_Bridge_SendStatAck(CM_GetRevision(), DataWaiting(), EspWatch_ResetCount());
}

static void OnConfigApplied(void)
{
    s_config_dirty = true; /* stored from the main loop, after the ACK is out */
}

static bool HaveSources(void)
{
    return CM_GetEnabledDeviceCount() > 0U || RESS_IO_AnyEnabled();
}

/* One record per interval boundary (:00, :05 ... for 5 minutes), taken from the
 * STM32's own clock. It does not matter whether the ESP32 is running. */
static void RecordOnSchedule(void)
{
    if (!s_time_valid || s_now.year < 2026U || !HaveSources()) return;

    uint32_t interval_s = (uint32_t)s_interval_min * 60UL;
    uint32_t bucket = (UNIX_EPOCH_2026_UTC + SecondsSince2026(&s_now)) / interval_s;
    if (s_last_bucket == 0U || bucket + 1U < s_last_bucket)
    {
        s_last_bucket = bucket; /* start, or the clock was set back */
        return;
    }
    if (bucket <= s_last_bucket) return;
    s_last_bucket = bucket;

    const EspStatus_t *esp = EspWatch_Status(); /* for the gateway health block */
    if (!SnapshotAndLog(bucket * interval_s, esp != NULL ? esp->rssi : 0,
                        esp != NULL ? esp->uptime_s : 0U, esp != NULL ? esp->fw : NULL))
    {
        RESS_LOG("APP", "record not stored");
    }
}

/* The SD card is a second reader of the flash queue: one record per pass, so
 * Modbus and the ESP32 keep running while a missing card catches up. */
static void CopyToSd(void)
{
    uint32_t tick = HAL_GetTick();
    if ((int32_t)(tick - s_next_copy_tick) < 0 || !FlashQueue_Ready()) return;
    if (FlashQueue_Waiting(FQ_SD) == 0U && !FlashQueue_CopyingAll()) return;

    HAL_IWDG_Refresh(&hiwdg);
    FQ_Result_t r = FlashQueue_Peek(FQ_SD, &s_record);
    if (r != FQ_OK)
    {
        s_next_copy_tick = tick + (r == FQ_BUSY ? 20UL : 1000UL);
        return;
    }
    if (!DataLogger_WriteCsv(&s_record))
    {
        s_next_copy_tick = HAL_GetTick() + SD_RETRY_MS; /* stays in the queue */
        return;
    }
    FlashQueue_Done(FQ_SD, s_record.seq);
    s_next_copy_tick = HAL_GetTick() + SD_COPY_GAP_MS;
}

/* Push the oldest queued record to the ESP32, one at a time. */
static void SendQueued(void)
{
    uint32_t tick = HAL_GetTick();
    if (s_inflight_seq != 0U)
    {
        if (tick - s_inflight_tick < SEND_ACK_TIMEOUT_MS) return;
        RESS_LOG("APP", "no ACK for seq=%lu, will resend", (unsigned long)s_inflight_seq);
        s_inflight_seq = 0U;
        s_next_send_tick = tick;
    }

    const EspStatus_t *esp = EspWatch_Status();
    if (esp == NULL || !esp->mqtt || (int32_t)(tick - s_next_send_tick) < 0) return;

    HAL_IWDG_Refresh(&hiwdg);
    FQ_Result_t r = FlashQueue_Peek(FQ_MQTT, &s_record);
    if (r != FQ_OK)
    {
        s_next_send_tick = tick + (r == FQ_BUSY ? 20UL : 1000UL);
        return;
    }
    s_inflight_seq = s_record.seq;
    s_inflight_tick = tick;
    RESS_LOG("APP", "sending seq=%lu", (unsigned long)s_record.seq);
    (void)ESP_Bridge_SendSnapshot(&s_record);
}

static int OnCmdRelay(uint8_t channel, uint8_t state)
{
    if (!Relay_SetAndSave(channel, state != 0U))
    {
        return -1;
    }
    return Relay_Get(channel) ? 1 : 0;
}

static void OnCmdInv(uint8_t action, CM_CtrlResult_t *res)
{
    RESS_LOG("APP", "inverter control request: action=%u", (unsigned)action);
    CM_InverterControl(action, res);
    RESS_LOG("APP", "inverter control result: %s reason=%s detail=%s",
             res->ok ? "OK" : "FAIL", res->reason, res->detail);
}

static void OnCmdGoodWe(bool enabled)
{
    (void)enabled;
    RESS_LOG("APP", "legacy GOODWE toggle ignored; use two-device configuration");
}

static void OnAckTele(uint32_t seq, bool success)
{
    if (seq == s_inflight_seq && seq != 0U)
    {
        s_inflight_seq = 0U;
        s_next_send_tick = HAL_GetTick() + (success ? SEND_GAP_MS : SEND_RETRY_MS);
    }
    if (!success)
    {
        RESS_LOG("APP", "ESP32 reported publish FAILED for seq=%lu", (unsigned long)seq);
        return;
    }

    FlashQueue_Done(FQ_MQTT, seq);
    EspWatch_OnPublished();
}

static bool OnCmdTime(uint16_t year, uint8_t month, uint8_t date,
                      uint8_t hour, uint8_t minute, uint8_t second, uint32_t epoch)
{
    RESS_LOG("APP", "Processing NTP sync request: %04u-%02u-%02u %02u:%02u:%02u (epoch=%lu)",
             (unsigned)year, (unsigned)month, (unsigned)date,
             (unsigned)hour, (unsigned)minute, (unsigned)second, (unsigned long)epoch);
    bool ok = RESS_App_SetTime(year, month, date, hour, minute, second);
    if (ok)
    {
        s_time_src = TIME_SRC_NTP;
        RESS_LOG("APP", ">>> NTP TIME IS NOW VALID! SD Logger timestamp unlocked <<<");
    }
    else
    {
        RESS_LOG("APP", ">>> NTP TIME SYNC FAILED <<<");
    }
    return ok;
}

static const ESP_Handlers_t s_handlers =
{
    .on_stat = OnStat,
    .on_config_applied = OnConfigApplied,
    .on_cmd_relay = OnCmdRelay,
    .on_cmd_goodwe = OnCmdGoodWe,
    .on_cmd_inv = OnCmdInv,
    .on_ack_tele = OnAckTele,
    .on_cmd_time = OnCmdTime,
};

/* ------------------------------------------------------------------------- */
/* Public                                                                     */
/* ------------------------------------------------------------------------- */

void RESS_App_Init(void)
{
    printf("\r\n");
    RESS_LOG("APP", "==== RESS V logger start, device=%s ====", RESS_DEVICE_ID);

    Health_Init();
    s_last_rtc_tick = HAL_GetTick();
    DS3231_Init(&s_rtc, &hi2c1);

    Relay_Init();

    /* RS485-1 = USART3, RS485-2 = USART1, RS485-3 = USART6 */
    Modbus_InitChannel(0U, &huart3);
    Modbus_InitChannel(1U, &huart1);
    Modbus_InitChannel(2U, &huart6);
    CM_Init();
    Settings_Init();
    RESS_IO_Init(&hi2c1);
    (void)Settings_LoadIo();
    CM_AllowNoDevices(RESS_IO_AnyEnabled());
    (void)Settings_LoadConfig(); /* poll and record without waiting for the ESP32 */
    s_interval_min = Settings_LoadInterval(DEFAULT_INTERVAL_MIN);
    SetTimezone(Settings_LoadTimezone(RESS_TZ_DEFAULT_MIN));

    DataLogger_Init();
    EspWatch_Init();
    ESP_Bridge_Init(&huart2, &s_handlers);
    s_last_time_req = HAL_GetTick() - 5000U; /* ask for the time right away */

    Health_BootProbe();
    s_next_rtc_tick = HAL_GetTick();
    SyncWithRtc();
    if (!s_time_valid) RESS_LOG("TIME", "no time from the RTC; waiting for NTP or SETTIME");
    (void)FlashQueue_Init(); /* after the probe: nothing may be erasing during it */

    RESS_LOG("APP", "ready. Console commands: HELP");
}

void RESS_App_Process(void)
{
    if (!CM_ConfigBusy()) Modbus_Poll(); /* a new setup arrives first */
    RefreshTime();
    SyncWithRtc();
    ESP_Bridge_Process();

    if (s_config_dirty)
    {
        s_config_dirty = false;
        (void)Settings_SaveIo(); /* first: the Modbus header carries the revision */
        (void)Settings_SaveConfig();
    }
    FlashQueue_Process();
    RESS_IO_Process();
    RecordOnSchedule();
    CopyToSd();
    SendQueued();
    EspWatch_Process(DataWaiting());

    /* No valid time yet: keep asking the ESP32 (it answers with $CMD,TIME). */
    uint32_t tick = HAL_GetTick();
    if (!s_time_valid && (tick - s_last_time_req) >= 5000U)
    {
        s_last_time_req = tick;
        (void)ESP_Bridge_SendReqTime();
    }
}

void RESS_App_PrintLink(void)
{
    printf("\r\nRECORDING:\r\n");
    printf("  interval      : %u min, setup revision %lu (%u device(s))\r\n",
           (unsigned)s_interval_min, (unsigned long)CM_GetRevision(),
           (unsigned)CM_GetEnabledDeviceCount());
    printf("  clock         : %s\r\n", s_time_valid ? "OK" : "NOT SET, nothing is recorded");
    printf("  time zone     : UTC%s\r\n", s_tz_text);
    if (!FlashQueue_Ready())
    {
        printf("  flash queue   : NOT AVAILABLE (records go straight to SD)\r\n");
        return;
    }
    printf("  waiting MQTT  : %lu record(s)\r\n", (unsigned long)FlashQueue_Waiting(FQ_MQTT));
    printf("  waiting SD    : %lu record(s)%s\r\n", (unsigned long)FlashQueue_Waiting(FQ_SD),
           FlashQueue_CopyingAll() ? " (copying everything)" : "");
}

void RESS_App_PrintMeter(void)
{
    CM_PrintStatus();
}

void RESS_App_PrintInverters(void)
{
    CM_PrintStatus();
    RESS_LOG("RELAY", "mask=0x%X", (unsigned)Relay_GetMask());
}

void RESS_App_LogNow(void)
{
    if (!HaveSources())
    {
        RESS_LOG("APP", "nothing to record: no Modbus device and no board input enabled");
        return;
    }
    (void)SnapshotAndLog(0U, 0, 0U, NULL);
}

bool RESS_App_SetRelay(uint8_t channel, bool on)
{
    return Relay_SetAndSave(channel, on);
}

bool RESS_App_SetTime(uint16_t year, uint8_t month, uint8_t date,
                      uint8_t hour, uint8_t minute, uint8_t second)
{
    if (year < 2000U || year > 2099U || month < 1U || month > 12U || date < 1U || date > 31U ||
        hour > 23U || minute > 59U || second > 59U)
    {
        RESS_LOG("RTC", "SETTIME rejected: value out of range");
        return false;
    }

    s_now = (DS3231_Time_t){ year, month, date, hour, minute, second };
    s_time_valid = true;
    s_last_rtc_tick = HAL_GetTick();
    s_sync_tick = s_last_rtc_tick;
    s_time_src = TIME_SRC_MANUAL; /* OnCmdTime() overrides this to NTP */
    UpdateFatTime();

    /* Always tried, also after a failure. If the write fails the chip may hold
     * an old time, so it is not read again until a write succeeds. */
    s_rtc_bad = DS3231_SetTime(&s_rtc, &s_now) != HAL_OK;
    if (s_rtc_bad) Health_Report(HC_RTC, 3U, "DS3231 write failed");

    RESS_LOG("TIME", "software clock set: %04u-%02u-%02u %02u:%02u:%02u UTC", (unsigned)year,
             (unsigned)month, (unsigned)date, (unsigned)hour, (unsigned)minute, (unsigned)second);
    return true;
}

bool RESS_App_SetLocalTime(uint16_t year, uint8_t month, uint8_t date,
                           uint8_t hour, uint8_t minute, uint8_t second)
{
    DS3231_Time_t t = { year, month, date, hour, minute, second };
    if (year < 2026U || year > 2099U || month < 1U || month > 12U || date < 1U ||
        date > 31U || hour > 23U || minute > 59U || second > 59U ||
        !EpochToDateTime(UNIX_EPOCH_2026_UTC + SecondsSince2026(&t) -
                         (uint32_t)((int32_t)s_tz_min * 60), &t))
    {
        RESS_LOG("RTC", "SETTIME rejected: value out of range");
        return false;
    }
    return RESS_App_SetTime(t.year, t.month, t.date, t.hour, t.minute, t.second);
}

bool RESS_App_GetLocalTime(DS3231_Time_t *out)
{
    RefreshTime();
    *out = s_now;
    if (s_time_valid) RESS_App_LocalTime(UNIX_EPOCH_2026_UTC + SecondsSince2026(&s_now), out);
    return s_time_valid;
}

const char *RESS_App_TimezoneText(void)
{
    return s_tz_text;
}

void RESS_App_GetDeviceStatus(bool *meter_on, bool *goodwe_on, bool *sungrow_on)
{
    if (meter_on != NULL)   { *meter_on = CM_GetDeviceOnline(1U); }
    if (goodwe_on != NULL)  { *goodwe_on = CM_GetDeviceOnline(0U); }
    if (sungrow_on != NULL) { *sungrow_on = false; }
}

bool RESS_App_GetTimeInfo(DS3231_Time_t *out_time, bool *is_valid)
{
    RefreshTime();
    if (out_time != NULL)
    {
        *out_time = s_now;
    }
    if (is_valid != NULL)
    {
        *is_valid = s_time_valid;
    }
    return s_time_valid;
}

RessTimeSource_t RESS_App_GetTimeSource(uint32_t *age_s)
{
    if (age_s != NULL)
    {
        *age_s = (s_time_src == TIME_SRC_NONE) ? 0U : (HAL_GetTick() - s_sync_tick) / 1000U;
    }
    return s_time_src;
}
