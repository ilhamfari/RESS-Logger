/**
  * @file    settings_store.h
  * @brief   Settings the STM32 needs to record without the ESP32, kept in the
  *          24C256 EEPROM: the Modbus setup and the record interval.
  */

#ifndef SETTINGS_STORE_H
#define SETTINGS_STORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void Settings_Init(void);

/** Restore and activate the stored Modbus setup. False if there is none. */
bool Settings_LoadConfig(void);
/** Store the active Modbus setup; only bytes that changed are written. */
bool Settings_SaveConfig(void);

/** Restore and apply the stored board input setup. False if there is none. */
bool Settings_LoadIo(void);
bool Settings_SaveIo(void);

/** Pulse totals of the digital inputs. False if none were stored. */
bool Settings_LoadCounters(uint32_t *pulses, uint8_t count);
bool Settings_SaveCounters(const uint32_t *pulses, uint8_t count);

/** Record interval in minutes; 'fallback' if nothing was stored yet. */
uint16_t Settings_LoadInterval(uint16_t fallback);
bool Settings_SaveInterval(uint16_t minutes);

/** Time zone in minutes from UTC; 'fallback' if nothing was stored yet. */
int16_t Settings_LoadTimezone(int16_t fallback);
bool Settings_SaveTimezone(int16_t minutes);

/** Relay states, bit n-1 = relay n. False if none were stored. */
bool Settings_LoadRelays(uint8_t *mask);
bool Settings_SaveRelays(uint8_t mask);

#ifdef __cplusplus
}
#endif

#endif /* SETTINGS_STORE_H */
