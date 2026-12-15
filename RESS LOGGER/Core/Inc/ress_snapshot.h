/**
  * @file    ress_snapshot.h
  * @brief   One consistent copy of all device data, taken at a single
  *          instant. It is what gets written to the SD card (one CSV row)
  *          and what is sent to the ESP32 for a given sequence number.
  */

#ifndef RESS_SNAPSHOT_H
#define RESS_SNAPSHOT_H

#include "ds3231.h"
#include "inverters.h"
#include "power_meter.h"
#include "configurable_modbus.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Board inputs, reported as one extra device "io": ai1..ai4, then di1, di2. */
#define IO_AI_COUNT    4U
#define IO_DI_COUNT    2U
#define IO_COUNT       (IO_AI_COUNT + IO_DI_COUNT)
#define IO_DEVICE_KEY  "io"
#define IO_LINK_SLOT   CM_MAX_DEVICES   /* its device number on the ESP32 link */

typedef struct
{
    uint8_t count;                      /* enabled channels */
    CM_SnapshotPoint_t points[IO_COUNT];
} IO_Snapshot_t;

/* Text of a CM_VALUE_FIXED value: 'scaled' is the value times 10^decimals. */
static inline void IO_FmtScaled(char *buf, size_t size, uint32_t scaled, uint8_t decimals)
{
    uint32_t unit = 1U;
    for (uint8_t i = 0U; i < decimals; i++) unit *= 10U;
    if (decimals == 0U) (void)snprintf(buf, size, "%lu", (unsigned long)scaled);
    else (void)snprintf(buf, size, "%lu.%0*lu", (unsigned long)(scaled / unit), (int)decimals,
                        (unsigned long)(scaled % unit));
}

typedef struct
{
    bool              valid;
    uint32_t          seq;
    uint32_t          epoch;
    DS3231_Time_t     time;
    bool              time_valid;
    bool              replayed;
    bool              meter_online;
    PowerMeter_Data_t meter;
    GoodWe_Data_t     goodwe;
    Inverter_Data_t   sungrow;
    CM_Snapshot_t     modbus;
    IO_Snapshot_t     io;
    bool              gateway_health_valid;
    int16_t           gateway_rssi;
    uint32_t          gateway_uptime;
    char              gateway_fw_version[16];
    uint8_t           relays;  /* bit n-1 = relay n */
    bool              sent;    /* ESP32 confirmed MQTT delivery */
} RessSnapshot_t;

#endif /* RESS_SNAPSHOT_H */
