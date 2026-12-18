/**
  * @file    settings_store.h
  * @brief   Settings the STM32 needs to record without the ESP32, kept in the
  *          24C256 EEPROM: the Modbus setup and the record interval.
  */

#ifndef SETTINGS_STORE_H
#define SETTINGS_STORE_H

#include "eth_config.h"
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

/** Ethernet setting (DHCP or static address). False if none was stored. */
bool Settings_LoadEth(Eth_Config_t *cfg);
bool Settings_SaveEth(const Eth_Config_t *cfg);

/** Relay states, bit n-1 = relay n. False if none were stored. */
bool Settings_LoadRelays(uint8_t *mask);
bool Settings_SaveRelays(uint8_t mask);

/* Backup copies of the ESP32's own settings (network, MQTT, names). A new ESP32
 * reads them back. The STM32 does not look inside: it keeps bytes, a length, a
 * checksum (FNV-1a, the same as the ESP32 uses) and a stamp the ESP32 chooses.
 * A copy is written in order: header invalidated, data, header last. A power cut
 * in between leaves no valid copy; the ESP32 then writes it again. */
#define BACKUP_NET      1U      /* network, MQTT, interval, time zone, 4G */
#define BACKUP_NAMES    2U      /* names and units of devices, points and inputs */
#define BACKUP_CHUNK    96U     /* bytes per frame */

bool Backup_Begin(uint8_t id, uint16_t len, uint32_t crc, uint32_t stamp);
bool Backup_Write(uint8_t id, uint16_t offset, const uint8_t *data, uint16_t n);
bool Backup_End(uint8_t id);
/** False if there is no valid copy. */
bool Backup_Info(uint8_t id, uint16_t *len, uint32_t *crc, uint32_t *stamp);
bool Backup_Read(uint8_t id, uint16_t offset, uint8_t *data, uint16_t n);

#ifdef __cplusplus
}
#endif

#endif /* SETTINGS_STORE_H */
