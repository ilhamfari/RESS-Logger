/**
  * @file    modbus_core.h
  * @brief   Hardware-independent standard Modbus RTU helpers: CRC16, raw-hex
  *          request builder (CRC added automatically), response validation and
  *          the data-type conversion used by the point tables.
  *
  *          Nothing here touches a UART, so it can be tested without hardware
  *          (see modbus_core_test.c).
  *
  *          Example (standard Modbus frames):
  *            request  "11 03 00 6B 00 03"  + CRC  76 87
  *            response 11 03 06 AE 41 56 52 43 40 + CRC  49 AD
  */

#ifndef MODBUS_CORE_H
#define MODBUS_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- CRC ---- */

/** Modbus CRC16 (poly 0xA001, init 0xFFFF). */
uint16_t MbCore_Crc16(const uint8_t *data, uint16_t len);

/** Appends the CRC (low byte first) after @p len bytes. Returns len + 2. */
uint16_t MbCore_AppendCrc(uint8_t *frame, uint16_t len);

/* ----------------------------------------------------------- requests ---- */

/**
  * @brief Parse hex text such as "11 03 00 6B 00 03", "0x11,0x03,..." or
  *        "110300 6B0003". Separators: space, comma, colon, dash, semicolon.
  *        A group of 1-2 digits is one byte, a longer group must have an even
  *        number of digits and is split into bytes.
  * @return number of bytes, or -1 on invalid text / buffer too small.
  */
int MbCore_ParseHex(const char *text, uint8_t *out, uint16_t cap);

/** Parse hex text (without CRC) and append the CRC. Returns frame length or -1. */
int MbCore_BuildRawRequest(const char *hex_text, uint8_t *out, uint16_t cap);

/** Standard read request for FC 01/02/03/04. @p out needs 8 bytes. Returns 8. */
uint16_t MbCore_BuildRead(uint8_t slave, uint8_t fc, uint16_t address, uint16_t quantity,
                          uint8_t *out);

/** Write single register (FC 06), 8 bytes with CRC. Returns 8. */
uint16_t MbCore_BuildWriteSingle(uint8_t slave, uint16_t address, uint16_t value, uint8_t *out);

/** Write single coil (FC 05), value true = 0xFF00. 8 bytes with CRC. Returns 8. */
uint16_t MbCore_BuildWriteCoil(uint8_t slave, uint16_t address, bool on, uint8_t *out);

/** Write multiple registers (FC 16 / 0x10). @p out needs 9 + 2 * count + 2 bytes. */
uint16_t MbCore_BuildWriteMultiple(uint8_t slave, uint16_t address, const uint16_t *values,
                                   uint8_t count, uint8_t *out);

/* ---------------------------------------------------------- responses ---- */

typedef enum
{
    MBC_OK = 0,
    MBC_SHORT,        /* fewer bytes than the smallest valid frame */
    MBC_BAD_CRC,
    MBC_BAD_SLAVE,
    MBC_BAD_FC,
    MBC_EXCEPTION,    /* slave answered with FC | 0x80, code in *exc */
    MBC_BAD_LEN       /* byte count does not match the frame length */
} MbCoreStatus_t;

/**
  * @brief Validate a complete response frame (including CRC).
  * @param exc       exception code when MBC_EXCEPTION (may be NULL)
  * @param data      start of the payload: register/coil bytes for FC 01-04,
  *                  address+value echo for FC 05/06/0F/10 (may be NULL)
  * @param data_len  payload length (may be NULL)
  */
MbCoreStatus_t MbCore_CheckResponse(const uint8_t *rx, uint16_t len, uint8_t slave, uint8_t fc,
                                    uint8_t *exc, const uint8_t **data, uint8_t *data_len);

const char *MbCore_StatusStr(MbCoreStatus_t st);

/* --------------------------------------------------------- conversion ---- */

/**
  * Data types. Numbers 0..8 are fixed by the existing point tables (they are
  * stored and sent as numbers); new types are appended. Registers are
  * big-endian on the wire; A is the first (most significant) byte of the
  * first register, B its low byte, C/D the second register.
  */
typedef enum
{
    MBC_T_U16 = 0,
    MBC_T_S16 = 1,
    MBC_T_U32_ABCD = 2,
    MBC_T_S32_ABCD = 3,
    MBC_T_U32_CDAB = 4,
    MBC_T_S32_CDAB = 5,
    MBC_T_F32_ABCD = 6,
    MBC_T_F32_CDAB = 7,
    MBC_T_ASCII = 8,
    MBC_T_U32_BADC = 9,
    MBC_T_S32_BADC = 10,
    MBC_T_U32_DCBA = 11,
    MBC_T_S32_DCBA = 12,
    MBC_T_F32_BADC = 13,
    MBC_T_F32_DCBA = 14,
    MBC_T_U8_HI = 15,   /* high byte of the register */
    MBC_T_U8_LO = 16,   /* low byte of the register */
    MBC_T_S8_HI = 17,
    MBC_T_S8_LO = 18,
    MBC_T_U64 = 19,     /* 4 registers, big-endian (ABCDEFGH); result is a float */
    MBC_T_S64 = 20,
    MBC_T_F64 = 21,     /* IEEE double, big-endian; result is a float */
    MBC_T_BIT = 22,     /* bit n (0..15) of the register */
    MBC_T_COUNT
} MbCoreType_t;

typedef enum
{
    MBC_NUM_U32 = 0,
    MBC_NUM_I32,
    MBC_NUM_FLOAT
} MbCoreNumKind_t;

typedef struct
{
    MbCoreNumKind_t kind;
    uint32_t u;     /* valid when kind == MBC_NUM_U32 */
    int32_t  i;     /* valid when kind == MBC_NUM_I32 */
    float    f;     /* always filled with the numeric value */
} MbCoreNumber_t;

/** Registers a type occupies (ASCII: 0, the length is configured). */
uint8_t MbCore_TypeRegisters(uint8_t type);

/**
  * @brief Convert register bytes to a number.
  * @param b    first register of the value (2 * TypeRegisters bytes available)
  * @param bit  bit index for MBC_T_BIT, ignored otherwise
  * @return false for ASCII or unknown types
  */
bool MbCore_Decode(uint8_t type, const uint8_t *b, uint8_t bit, MbCoreNumber_t *out);

/** Built-in checks with the example frames above. Returns true when all pass. */
bool MbCore_SelfTest(void);

#ifdef __cplusplus
}
#endif

#endif /* MODBUS_CORE_H */
