#pragma once

#include <Arduino.h>
#include "nvs_config.h"
#include "modbus_config.h"
#include "io_config.h"

/* Keeps the STM32 EEPROM and this ESP32 in step, so a replaced ESP32 gets the
 * old settings back instead of overwriting them with defaults.
 *
 *   network, MQTT, interval, time zone, 4G  ->  backup NET   (SystemConfig::revision)
 *   devices, points, inputs                 ->  the STM32 setup + backup NAMES
 *                                               (ModbusSystemConfig::revision)
 *
 * The rules are in restore_logic.h. The relay state is not copied: the STM32
 * restores it from its own EEPROM. */
namespace Restore {

/* From setup(), after STM32UARTBridge::init() and NVSConfigManager::loadConfig().
 * May replace 'cfg' with the copy from the STM32 (before Wi-Fi starts). */
void syncSettings(SystemConfig &cfg);

/* From setup(), after the setup was loaded and STM32UARTBridge::setInputs().
 * Sends ours to the STM32, takes the STM32's, or does nothing. */
void syncSetup(ModbusSystemConfig &modbus, IoSystemConfig &io);

/* From loop(): tries again whatever could not be done yet. */
void process();

/* False while this ESP32 holds only defaults and the STM32 has not answered yet:
 * the heartbeat must not give the STM32 an interval or time zone. */
bool settingsTrusted();
/* False while our setup must not be sent to the STM32. */
bool mayPushSetup();

/* The user saved settings on the web page (SystemConfig::revision is already
 * raised and stored). Stores the backup. */
void settingsChanged();
/* The user saved the Modbus or input setup; 'sent' tells whether the STM32 took it. */
void setupSaved(bool sent);

/* For the PC test: set instead of restarting. */
bool restartRequested();

}  // namespace Restore
