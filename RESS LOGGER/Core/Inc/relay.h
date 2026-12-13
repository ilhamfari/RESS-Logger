/**
  * @file    relay.h
  * @brief   Two relay outputs: RELAY1 = PA7 (OUT_0), RELAY2 = PC0 (OUT_1), active HIGH
  *          (pins are configured by CubeMX in gpio.c). All relays start OFF.
  */

#ifndef RELAY_H
#define RELAY_H

#include "main.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void Relay_Init(void);

/** channel 1..4, state 0/1. Returns false for an invalid channel. */
bool Relay_Set(uint8_t channel, bool on);

/** channel 1..4. Reads back the output latch. */
bool Relay_Get(uint8_t channel);

/* Where earlier firmware kept the relay state in the W25Q128; read once to take
 * it over. The state is now in the EEPROM. */
#define RELAY_FLASH_ADDR    0x0FF000UL
#define RELAY_FLASH_MAGIC   0x52454C59UL  /* "RELY" */

typedef struct
{
    uint32_t magic;       /* RELAY_FLASH_MAGIC */
    uint8_t  r1;          /* 0 or 1 */
    uint8_t  r2;
    uint8_t  r3;
    uint8_t  r4;
    uint8_t  checksum;    /* XOR of r1..r4 */
    uint8_t  reserved[3];
} RelayFlashConfig_t;

/** Store the current relay states (skipped if unchanged). */
bool Relay_Save(void);

/** Apply the stored states, all OFF if there are none. Call after
  * RESS_App_Init(). Returns true if a stored state was applied. */
bool Relay_Restore(void);

/** Relay_Set() followed by Relay_Save() when the command succeeded. */
bool Relay_SetAndSave(uint8_t channel, bool on);

/** 1 with the stored mask in *saved_mask, 0 if nothing is stored. */
int Relay_SavedStatus(uint8_t *saved_mask);

/** Bit n-1 = relay n, for logging. */
uint8_t Relay_GetMask(void);

#ifdef __cplusplus
}
#endif

#endif /* RELAY_H */
