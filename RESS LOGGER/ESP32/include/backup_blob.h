#pragma once

#include <Arduino.h>
#include "nvs_config.h"
#include "modbus_config.h"
#include "io_config.h"

/* The ESP32 keeps a backup of its own settings in the STM32 EEPROM, so a new
 * ESP32 can take them back. Two blobs:
 *
 *   NET    network, MQTT, interval, time zone, 4G. Tag-length-value, so a field
 *          added later does not break an old copy. The stamp is
 *          SystemConfig::revision.
 *   NAMES  what the STM32 setup lacks: names of devices, labels and units of
 *          points and inputs. The stamp is the Modbus setup revision.
 *
 * No pins or hardware here: the PC tests build this file as it is. */
namespace BackupBlob {

constexpr size_t NET_MAX = 2048;      // must match BK_MAX_NET on the STM32
constexpr size_t NAMES_MAX = 10240;   // must match BK_MAX_NAMES on the STM32

uint32_t checksum(const uint8_t *data, size_t size);   // FNV-1a, as on the STM32

/* Returns the size, or 0 if it does not fit in 'cap'. */
size_t buildNet(const SystemConfig &cfg, uint8_t *out, size_t cap);
/* Starts from 'cfg' as it is: a field missing from the blob keeps its value.
 * The revision is not in the blob; the caller sets it. False if damaged. */
bool parseNet(const uint8_t *data, size_t size, SystemConfig &cfg);

size_t buildNames(const ModbusSystemConfig &modbus, const IoSystemConfig &io, uint8_t *out, size_t cap);
/* Fills labels, units and names. 'modbus' must already hold the device and
 * point table of the same revision. Nothing changes if the blob does not fit it. */
bool applyNames(const uint8_t *data, size_t size, ModbusSystemConfig &modbus, IoSystemConfig &io);
/* A name for every point and device that has none (the STM32 stores only keys). */
void fillMissingNames(ModbusSystemConfig &modbus, IoSystemConfig &io);

}  // namespace BackupBlob
