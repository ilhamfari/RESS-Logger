/**
  * @file configurable_modbus.h
  * @brief Runtime-configurable, read-only Modbus acquisition.
  *
  * Configuration is staged by the ESP32 and atomically activated after the
  * complete table has passed validation.  Values carry explicit validity;
  * unavailable points are omitted by the MQTT publisher rather than emitted
  * as null/NA.
  */

#ifndef CONFIGURABLE_MODBUS_H
#define CONFIGURABLE_MODBUS_H

#include "modbus_master.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CM_MAX_DEVICES          16U
#define CM_MAX_POINTS           256U  /* one pool shared by all devices */
#define CM_MAX_DEVICE_POINTS    64U
#define CM_MAX_READ_REGS        64U
#define CM_KEY_LENGTH           13U   /* catalog key: 12 chars + NUL */
#define CM_DEVICE_KEY_LENGTH    13U
#define CM_TEXT_LENGTH          33U

/* Numbers 0..8 are stored/sent by the ESP32 and must not change. The values
 * equal MbCoreType_t in modbus_core.h (checked with _Static_assert). */
typedef enum
{
    CM_DATA_U16 = 0,
    CM_DATA_S16,
    CM_DATA_U32_BE,        /* ABCD */
    CM_DATA_S32_BE,
    CM_DATA_U32_LE,        /* CDAB (word swapped) */
    CM_DATA_S32_LE,
    CM_DATA_FLOAT_ABCD,
    CM_DATA_FLOAT_CDAB,
    CM_DATA_ASCII,
    CM_DATA_U32_BADC,
    CM_DATA_S32_BADC,
    CM_DATA_U32_DCBA,
    CM_DATA_S32_DCBA,
    CM_DATA_FLOAT_BADC,
    CM_DATA_FLOAT_DCBA,
    CM_DATA_U8_HI,
    CM_DATA_U8_LO,
    CM_DATA_S8_HI,
    CM_DATA_S8_LO,
    CM_DATA_U64,           /* 4 registers, published as float */
    CM_DATA_S64,
    CM_DATA_F64,
    CM_DATA_BIT,           /* bit index in transform_parameter (0..15) */
    CM_DATA_COUNT
} CM_DataType_t;

typedef enum
{
    CM_TRANSFORM_LINEAR = 0,
    CM_TRANSFORM_GOODWE_STATUS,
    CM_TRANSFORM_GOODWE_GRID,
    CM_TRANSFORM_MULTIPLY,
    CM_TRANSFORM_ADD,
    CM_TRANSFORM_AVERAGE3,
    CM_TRANSFORM_LARKIN_UNSIGNED,
    CM_TRANSFORM_LARKIN_SIGNED
} CM_Transform_t;

typedef enum
{
    CM_VALUE_NONE = 0,
    CM_VALUE_U32,
    CM_VALUE_I32,
    CM_VALUE_FLOAT,
    CM_VALUE_TEXT,
    CM_VALUE_FIXED      /* u32 holding the value times 10^decimals */
} CM_ValueType_t;

typedef struct
{
    bool enabled;
    bool publish;
    char key[CM_KEY_LENGTH];
    uint8_t function_code;       /* read-only: 0x03 or 0x04 */
    uint16_t address;            /* zero-based wire address */
    uint8_t register_count;
    CM_DataType_t data_type;
    float scale;
    float offset;
    uint8_t decimals;
    CM_Transform_t transform;
    uint16_t auxiliary_address;  /* Larkin exponent/sign register */
    int8_t transform_parameter;  /* byte shift or sign bit */
    int8_t source_a;             /* derived-point indexes, -1 if unused */
    int8_t source_b;
    int8_t source_c;
} CM_PointConfig_t;

typedef struct
{
    bool enabled;
    char device_key[CM_DEVICE_KEY_LENGTH];
    uint8_t slave_id;
    uint8_t channel;             /* 0..2 = RS485-1..3 */
    uint32_t baud_rate;
    ModbusFormat_t format;
    uint32_t poll_interval_ms;
    uint32_t offline_retry_ms;
    uint8_t point_count;
    uint16_t first_point;        /* its points in the shared pool */
} CM_DeviceConfig_t;

typedef struct
{
    bool valid;
    CM_ValueType_t type;
    uint8_t decimals;
    union
    {
        uint32_t u32;
        int32_t i32;
        float real;
        char text[CM_TEXT_LENGTH];
    } value;
} CM_PointValue_t;

/* A snapshot holds only the published points. value.decimals is always set,
 * also when the value is missing. */
typedef struct
{
    char key[CM_KEY_LENGTH];
    CM_PointValue_t value;
} CM_SnapshotPoint_t;

typedef struct
{
    bool enabled;
    bool online;
    char device_key[CM_DEVICE_KEY_LENGTH];
    uint8_t point_count;
    uint16_t first_point;        /* index into CM_Snapshot_t.points */
} CM_DeviceSnapshot_t;

typedef struct
{
    uint32_t revision;
    uint8_t device_count;        /* enabled devices */
    uint16_t point_count;        /* used entries of points[] */
    CM_DeviceSnapshot_t devices[CM_MAX_DEVICES];
    CM_SnapshotPoint_t points[CM_MAX_POINTS];
} CM_Snapshot_t;

/* Inverter remote control (MQTT deviceId "inv_gw", val 0=off 1=on 2=restart). */
#define CM_INV_DEVICE_KEY   "inv_gw"
#define CM_CTRL_OFF         0U  /* GoodWe reg 289: Power Off */
#define CM_CTRL_ON          1U  /* GoodWe reg 288: Power On  */
#define CM_CTRL_RESTART     2U  /* GoodWe reg 290: Restart   */

typedef struct
{
    bool ok;
    /** "OK", "INVALID", "OFFLINE", "EXC", "TIMEOUT", "VERIFY" */
    char reason[8];
    /** work mode text (standby/on_grid/fault/unknown) or Modbus exception code */
    char detail[12];
} CM_CtrlResult_t;

/**
  * @brief Blocking inverter control on the configured device whose key is
  *        CM_INV_DEVICE_KEY: write register 288/289/290, then read the work
  *        mode (register 564). Runs on the main loop, so polling is paused.
  */
void CM_InverterControl(uint8_t action, CM_CtrlResult_t *res);

void CM_Init(void);

/* Staged configuration API used by the ESP32 UART command handler. */
bool CM_StageBegin(uint32_t revision);
/* Reserves device->point_count points; index counts from 0 within the device. */
bool CM_StageDevice(uint32_t revision, uint8_t slot, const CM_DeviceConfig_t *device);
bool CM_StagePoint(uint32_t revision, uint8_t slot, uint8_t index,
                   const CM_PointConfig_t *point);
bool CM_StageCommit(uint32_t revision, char *reason, uint16_t reason_size);

/* A setup without any enabled Modbus device is accepted only when the board
 * inputs are in use: the logger then records those alone. */
void CM_AllowNoDevices(bool allow);

/* True while a new setup is arriving: polling pauses so it arrives quickly. */
bool CM_ConfigBusy(void);

/* Restoring a stored setup: CM_StageBegin(), fill the two buffers, then
 * CM_StageLoaded() and CM_StageCommit(). */
CM_DeviceConfig_t *CM_StageDevices(void);   /* CM_MAX_DEVICES entries */
CM_PointConfig_t *CM_StagePoints(void);     /* CM_MAX_POINTS entries */
bool CM_StageLoaded(uint16_t point_count);
/* The active setup, for storing it. */
const CM_DeviceConfig_t *CM_GetDevices(void);
const CM_PointConfig_t *CM_GetPoints(uint16_t *count);

uint32_t CM_GetRevision(void);
uint8_t CM_GetEnabledDeviceCount(void);
bool CM_GetSnapshot(CM_Snapshot_t *out);
bool CM_GetDeviceOnline(uint8_t slot);

/* Read-only view of an enabled device's current values, without copying them.
 * Valid until the next Modbus poll or configuration change. */
typedef struct
{
    const char *device_key;
    bool online;
    uint8_t point_count;
    const CM_PointConfig_t *points;
    const CM_PointValue_t *values;
} CM_DeviceView_t;
bool CM_GetDeviceView(uint8_t slot, CM_DeviceView_t *view);
void CM_PrintStatus(void);

#ifdef __cplusplus
}
#endif

#endif /* CONFIGURABLE_MODBUS_H */
