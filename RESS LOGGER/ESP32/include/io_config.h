#pragma once

#include <Arduino.h>
#include "modbus_config.h"

/* The logger's own inputs, published as one extra device "io". Channel order,
 * mode numbers and limits match ress_sensors.h / ress_sensors.c on the STM32. */
constexpr uint8_t IO_AI_COUNT = 4;   // AI1..AI4
constexpr uint8_t IO_DI_COUNT = 2;   // DI1, DI2
constexpr uint8_t IO_COUNT = IO_AI_COUNT + IO_DI_COUNT;

constexpr uint8_t IO_MODE_OFF = 0;
constexpr uint8_t IO_MODE_VOLTAGE = 1;  // analog: 0-10 V
constexpr uint8_t IO_MODE_CURRENT = 2;  // analog: 4-20 mA
constexpr uint8_t IO_MODE_STATE = 1;    // digital: on/off
constexpr uint8_t IO_MODE_COUNTER = 2;  // digital: pulse total

struct IoChannelConfig {
    uint8_t mode;
    uint8_t invert;
    uint8_t decimals;
    char key[MODBUS_KEY_LENGTH];
    char label[MODBUS_LABEL_LENGTH];  // web page only
    char unit[MODBUS_UNIT_LENGTH];    // web page only
    float low, high;                  // analog: value at 0/10 V or 4/20 mA
    float param;                      // 4-20 mA: shunt ohms; counter: pulses per unit
};

struct IoSystemConfig {
    IoChannelConfig channel[IO_COUNT];
};

class IoConfigManager {
public:
    static void load(IoSystemConfig &cfg);
    static bool save(const IoSystemConfig &cfg);
    static void resetDefaults(IoSystemConfig &cfg);
    static bool validate(const IoSystemConfig &cfg, String &reason);
    static bool anyEnabled(const IoSystemConfig &cfg);
};
