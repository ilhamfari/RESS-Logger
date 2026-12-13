#include "esp_watch.h"
#include "datalogger.h"
#include "health.h"
#include "iwdg.h"
#include "main.h"
#include "ress_app.h"
#include "ress_config.h"
#include "ress_util.h"
#include <stdio.h>
#include <string.h>

#define MINUTES(m)          ((uint32_t)(m) * 60000UL)
#define HEARTBEAT_FRESH_MS  35000UL
#define RESET_PULSE_MS      100U
#define OTA_SILENT_LIMIT_MS MINUTES(15)

/* Waits grow while resetting does not help, e.g. internet or broker down. The
 * first silent limit is long enough to flash the ESP32 without being reset. */
static const uint32_t s_silent_limit[] = { MINUTES(2), MINUTES(5), MINUTES(15), MINUTES(60) };
static const uint32_t s_stuck_limit[]  = { MINUTES(10), MINUTES(30), MINUTES(60) };

static EspStatus_t s_status;
static bool s_have_status;
static bool s_auto = true;
static uint32_t s_alive_tick;     /* last heartbeat, reset or boot */
static uint32_t s_progress_tick;  /* last publish, reset, or nothing waiting */
static uint32_t s_prev_uptime;
static uint8_t s_silent_resets, s_stuck_resets;
static uint32_t s_reset_count;
static char s_last_reset_why[24] = "-";

static void LogEvent(const char *event)
{
    DS3231_Time_t t;
    bool valid = false;
    char line[160];
    memset(&t, 0, sizeof(t));
    (void)RESS_App_GetTimeInfo(&t, &valid);
    snprintf(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u,%s,%lu,%lu,%u,%u,%d,%s\r\n",
             (unsigned)t.year, (unsigned)t.month, (unsigned)t.date, (unsigned)t.hour,
             (unsigned)t.minute, (unsigned)t.second, event, (unsigned long)s_status.uptime_s,
             (unsigned long)s_status.heap, s_status.wifi ? 1U : 0U, s_status.mqtt ? 1U : 0U,
             (int)s_status.rssi, s_status.reset_reason);
    (void)DataLogger_AppendLine("ESPRST.CSV",
                                "time_utc,event,esp_uptime_s,esp_heap,wifi,mqtt,rssi,esp_last_reset\r\n",
                                line);
}

void EspWatch_Init(void)
{
    /* Open drain: the ESP32 reset button and programmer can also pull EN low
     * without fighting a driven-high pin. */
    GPIO_InitTypeDef gpio = {0};
    HAL_GPIO_WritePin(ESP_RST_GPIO_Port, ESP_RST_Pin, GPIO_PIN_SET);
    gpio.Pin = ESP_RST_Pin;
    gpio.Mode = GPIO_MODE_OUTPUT_OD;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(ESP_RST_GPIO_Port, &gpio);

    s_alive_tick = s_progress_tick = HAL_GetTick();
}

void EspWatch_OnHeartbeat(const EspStatus_t *status)
{
    bool restarted_itself = s_prev_uptime != 0U && status->uptime_s + 5U < s_prev_uptime;
    s_status = *status;
    s_have_status = true;
    s_prev_uptime = status->uptime_s;
    s_alive_tick = HAL_GetTick();
    s_silent_resets = 0U;
    Health_Ok(HC_ESP);
    if (restarted_itself)
    {
        RESS_LOG("ESPW", "ESP32 restarted by itself (%s)", status->reset_reason);
        LogEvent("esp restarted");
    }
}

void EspWatch_OnPublished(void)
{
    s_progress_tick = HAL_GetTick();
    s_stuck_resets = 0U;
}

const EspStatus_t *EspWatch_Status(void)
{
    if (!s_have_status || HAL_GetTick() - s_alive_tick > HEARTBEAT_FRESH_MS) return NULL;
    return &s_status;
}

void EspWatch_Reset(const char *why)
{
    RESS_LOG("ESPW", "resetting ESP32: %s", why);
    snprintf(s_last_reset_why, sizeof(s_last_reset_why), "%s", why);
    s_reset_count++;

    HAL_GPIO_WritePin(ESP_RST_GPIO_Port, ESP_RST_Pin, GPIO_PIN_RESET);
    HAL_IWDG_Refresh(&hiwdg);
    HAL_Delay(RESET_PULSE_MS);
    HAL_IWDG_Refresh(&hiwdg);
    HAL_GPIO_WritePin(ESP_RST_GPIO_Port, ESP_RST_Pin, GPIO_PIN_SET);

    LogEvent(why); /* with the values of the last heartbeat before the reset */
    s_have_status = false;
    s_prev_uptime = 0U;
    s_alive_tick = s_progress_tick = HAL_GetTick();
}

void EspWatch_Process(bool data_waiting)
{
    uint32_t now = HAL_GetTick();
    if (!data_waiting) s_progress_tick = now;
    if (!s_auto) return;

    uint8_t silent_step = s_silent_resets < 3U ? s_silent_resets : 3U;
    uint32_t silent_limit = (s_have_status && s_status.ota_busy) ? OTA_SILENT_LIMIT_MS
                                                                 : s_silent_limit[silent_step];
    if (now - s_alive_tick >= silent_limit)
    {
        if (s_silent_resets < 3U) s_silent_resets++;
        Health_Report(HC_ESP, 1U, "no heartbeat from ESP32");
        EspWatch_Reset("no heartbeat");
        return;
    }

    /* Alive but not publishing. Leave it alone while someone is using the setup
     * Wi-Fi or a firmware update is running. */
    const EspStatus_t *st = EspWatch_Status();
    uint8_t stuck_step = s_stuck_resets < 2U ? s_stuck_resets : 2U;
    if (data_waiting && st != NULL && !st->ota_busy && st->ap_clients == 0U &&
        now - s_progress_tick >= s_stuck_limit[stuck_step])
    {
        if (s_stuck_resets < 2U) s_stuck_resets++;
        Health_Report(HC_ESP, 2U, "data waiting but nothing published");
        EspWatch_Reset("nothing published");
    }
}

void EspWatch_SetAuto(bool on)
{
    s_auto = on;
    s_alive_tick = s_progress_tick = HAL_GetTick();
}

uint32_t EspWatch_ResetCount(void) { return s_reset_count; }

void EspWatch_Print(void)
{
    const EspStatus_t *st = EspWatch_Status();
    printf("\r\nESP32:\r\n");
    if (st == NULL)
    {
        printf("  heartbeat     : NONE for %lu s\r\n",
               (unsigned long)((HAL_GetTick() - s_alive_tick) / 1000U));
    }
    else
    {
        printf("  heartbeat     : %lu s ago, fw %s\r\n",
               (unsigned long)((HAL_GetTick() - s_alive_tick) / 1000U), st->fw);
        printf("  uptime        : %lu s (last reset: %s), free heap %lu\r\n",
               (unsigned long)st->uptime_s, st->reset_reason, (unsigned long)st->heap);
        printf("  Wi-Fi / MQTT  : %s (rssi %d) / %s, setup Wi-Fi clients %u\r\n",
               st->wifi ? "connected" : "DOWN", (int)st->rssi,
               st->mqtt ? "connected" : "DOWN", (unsigned)st->ap_clients);
        if (st->publish_age_s < 0)
        {
            printf("  last publish  : none since the ESP32 booted\r\n");
        }
        else
        {
            printf("  last publish  : %ld s ago\r\n", (long)st->publish_age_s);
        }
    }
    printf("  auto reset    : %s, %lu since STM32 boot (last: %s)\r\n", s_auto ? "ON" : "OFF",
           (unsigned long)s_reset_count, s_last_reset_why);
}
