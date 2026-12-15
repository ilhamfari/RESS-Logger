/**
  * @file    ress_sensors.h
  * @brief   The board's own inputs, reported as one extra device "io".
  *
  *          Channels 0..3 are the analog inputs ai1..ai4 (ADS1115 AIN0..AIN3):
  *          0-10 V, or 4-20 mA with a shunt resistor fitted outside the board.
  *          Channels 4..5 are the isolated digital inputs di1, di2 (PA5, PA6,
  *          LOW = active): on/off state or pulse counter.
  */

#ifndef RESS_SENSORS_H
#define RESS_SENSORS_H

#include "main.h"
#include "ress_snapshot.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Modes are stored and sent as numbers: add new ones at the end only. */
#define IO_MODE_OFF       0U
#define IO_MODE_VOLTAGE   1U  /* analog channels: 0-10 V */
#define IO_MODE_CURRENT   2U  /* analog channels: 4-20 mA */
#define IO_MODE_STATE     1U  /* digital channels: 1 = active */
#define IO_MODE_COUNTER   2U  /* digital channels: pulse total */

typedef struct
{
    uint8_t mode;
    uint8_t invert;             /* digital: open means active */
    uint8_t decimals;
    char key[CM_KEY_LENGTH];
    float low, high;            /* analog: value at 0/10 V or 4/20 mA */
    float param;                /* 4-20 mA: shunt ohms; counter: pulses per unit */
} IO_ChannelConfig_t;

void RESS_IO_Init(I2C_HandleTypeDef *hi2c);
/** Call every millisecond (SysTick): debounce and pulse counting. */
void RESS_IO_Tick1ms(void);
/** Main loop: reads the ADS1115 without waiting and saves the counters. */
void RESS_IO_Process(void);

/* A new setup arrives with the Modbus setup: channels not staged are off. */
void RESS_IO_StageBegin(uint32_t revision);
bool RESS_IO_Stage(uint32_t revision, uint8_t channel, const IO_ChannelConfig_t *config);
bool RESS_IO_StageAnyEnabled(void);
void RESS_IO_Commit(void);

/** Restore a stored setup (IO_COUNT entries). False if it is not usable. */
bool RESS_IO_Load(const IO_ChannelConfig_t *config);
const IO_ChannelConfig_t *RESS_IO_GetConfig(void);
bool RESS_IO_AnyEnabled(void);

/** Current values of the enabled channels; a missing reading is not valid. */
void RESS_IO_GetSnapshot(IO_Snapshot_t *out);
/** Set a counter's total, in units, to match a meter. */
bool RESS_IO_SetCounter(uint8_t channel, double total);
/** Console command IO. */
void RESS_IO_Print(void);

#ifdef __cplusplus
}
#endif

#endif /* RESS_SENSORS_H */
