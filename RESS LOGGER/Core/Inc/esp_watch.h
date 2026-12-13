/**
  * @file    esp_watch.h
  * @brief   Watches the ESP32's heartbeat and resets it (ESP32_RST, PC3) when it
  *          stops answering or stops publishing.
  */

#ifndef ESP_WATCH_H
#define ESP_WATCH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Content of one $STAT,ESP heartbeat. */
typedef struct
{
    uint32_t uptime_s;
    char reset_reason[12];   /* why the ESP32 last restarted */
    bool wifi;
    int16_t rssi;
    bool mqtt;
    uint8_t ap_clients;      /* devices on the setup Wi-Fi */
    bool ota_busy;
    uint32_t heap;
    int32_t publish_age_s;   /* -1: nothing published since it booted */
    uint16_t interval_min;   /* configured record interval */
    bool tz_valid;           /* older ESP32 firmware sends no time zone */
    int16_t tz_minutes;      /* local time, minutes from UTC */
    char fw[16];
} EspStatus_t;

void EspWatch_Init(void);
void EspWatch_OnHeartbeat(const EspStatus_t *status);
/** A record was confirmed by the MQTT broker. */
void EspWatch_OnPublished(void);
/** data_waiting: records are queued and not yet confirmed. */
void EspWatch_Process(bool data_waiting);
/** Last heartbeat, or NULL if there is no recent one. */
const EspStatus_t *EspWatch_Status(void);
/** Pulse the ESP32 reset line now. */
void EspWatch_Reset(const char *why);
void EspWatch_SetAuto(bool on);
uint32_t EspWatch_ResetCount(void);
void EspWatch_Print(void);

#ifdef __cplusplus
}
#endif

#endif /* ESP_WATCH_H */
