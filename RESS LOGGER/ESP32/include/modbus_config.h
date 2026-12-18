#pragma once

#include <Arduino.h>

/* Must match CM_MAX_DEVICES, CM_MAX_DEVICE_POINTS and CM_MAX_POINTS on the STM32. */
constexpr uint8_t MODBUS_DEVICE_SLOTS = 16;
constexpr uint8_t MODBUS_MAX_POINTS = 64;       // per device
constexpr uint16_t MODBUS_TOTAL_POINTS = 256;   // all devices together
constexpr size_t MODBUS_KEY_LENGTH = 13;
constexpr size_t MODBUS_LABEL_LENGTH = 25;
constexpr size_t MODBUS_UNIT_LENGTH = 9;

enum class ModbusDataType : uint8_t {
    // 0..8 are stored and sent as numbers: do not reorder. Names match the STM32 CM_DataType_t.
    U16 = 0, S16, U32_BE, S32_BE, U32_LE, S32_LE, FLOAT_ABCD, FLOAT_CDAB, ASCII,
    U32_BADC, S32_BADC, U32_DCBA, S32_DCBA, FLOAT_BADC, FLOAT_DCBA,
    U8_HI, U8_LO, S8_HI, S8_LO, U64, S64, F64, BIT,   // BIT: bit index in 'param' (0..15)
    COUNT
};

enum class ModbusTransform : uint8_t {
    LINEAR = 0,
    GOODWE_STATUS,
    GOODWE_GRID,
    MULTIPLY,
    ADD,
    AVERAGE3,
    LARKIN_UNSIGNED,
    LARKIN_SIGNED
};

struct ModbusPointConfig {
    bool enabled;
    bool publish;
    char key[MODBUS_KEY_LENGTH];
    char label[MODBUS_LABEL_LENGTH];
    char unit[MODBUS_UNIT_LENGTH];
    uint8_t function_code;
    uint16_t address;
    uint8_t register_count;
    ModbusDataType data_type;
    float scale;
    float offset;
    uint8_t decimals;
    ModbusTransform transform;
    uint16_t auxiliary_address;
    int8_t transform_parameter;
    int8_t source_a;
    int8_t source_b;
    int8_t source_c;
};

struct ModbusDeviceConfig {
    bool enabled;
    char template_name[20];
    char display_name[25];
    char device_key[MODBUS_KEY_LENGTH];
    uint8_t slave_id;
    uint8_t channel;             // 0..2 = RS485-1..3
    uint32_t baud_rate;
    uint8_t serial_format;       // 0=8N1, 1=8N2, 2=8E1
    uint32_t poll_interval_ms;
    uint32_t offline_retry_ms;
    uint8_t point_count;
    uint16_t first_point;        // its points in ModbusSystemConfig::points
};

/* Points are stored in slot order, one device after the other. */
struct ModbusSystemConfig {
    uint32_t revision;
    ModbusDeviceConfig devices[MODBUS_DEVICE_SLOTS];
    ModbusPointConfig points[MODBUS_TOTAL_POINTS];
};

/* One device with its own points: a template, or a device being read. */
struct ModbusDeviceDraft {
    ModbusDeviceConfig device;
    ModbusPointConfig points[MODBUS_MAX_POINTS];
};

class ModbusConfigManager {
public:
    static bool load(ModbusSystemConfig &cfg);
    // True if the last load() found no usable file and made the factory setup
    // (a new ESP32). Such a setup must not replace the one in the STM32.
    static bool lastLoadWasDefault();
    static bool save(ModbusSystemConfig &cfg);
    static void resetDefaults(ModbusSystemConfig &cfg);
    static bool validate(const ModbusSystemConfig &cfg, String &reason);
    // While board inputs are in use a table without devices is valid, and the
    // device key "io" belongs to the inputs.
    static void setInputsInUse(bool inUse);
    static bool applyTemplate(ModbusDeviceDraft &draft, const String &name);
    // Puts a draft into a slot. Call for slots 0, 1, 2 ... in order. False if
    // the 256 points are used up.
    static bool putDevice(ModbusSystemConfig &cfg, uint8_t slot, const ModbusDeviceDraft &draft);
    static const char *dataTypeName(ModbusDataType type);
    static const char *transformName(ModbusTransform transform);
};
