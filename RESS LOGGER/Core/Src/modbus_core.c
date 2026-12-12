#include "modbus_core.h"
#include <string.h>

/* ------------------------------------------------------------------ CRC -- */

uint16_t MbCore_Crc16(const uint8_t *data, uint16_t len)
{
    uint16_t crc = 0xFFFFU;
    for (uint16_t n = 0U; n < len; n++)
    {
        crc ^= data[n];
        for (uint8_t bit = 0U; bit < 8U; bit++)
        {
            crc = (uint16_t)(((crc & 1U) != 0U) ? ((crc >> 1) ^ 0xA001U) : (crc >> 1));
        }
    }
    return crc;
}

uint16_t MbCore_AppendCrc(uint8_t *frame, uint16_t len)
{
    uint16_t crc = MbCore_Crc16(frame, len);
    frame[len] = (uint8_t)(crc & 0xFFU);          /* low byte first */
    frame[len + 1U] = (uint8_t)(crc >> 8);
    return (uint16_t)(len + 2U);
}

/* ------------------------------------------------------------- requests -- */

static int HexVal(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool IsSeparator(char c)
{
    return c == ' ' || c == '\t' || c == ',' || c == ':' || c == '-' || c == ';' ||
           c == '\r' || c == '\n';
}

int MbCore_ParseHex(const char *text, uint8_t *out, uint16_t cap)
{
    if (text == NULL || out == NULL)
    {
        return -1;
    }
    uint16_t count = 0U;
    const char *p = text;

    while (*p != '\0')
    {
        if (IsSeparator(*p))
        {
            p++;
            continue;
        }
        /* optional 0x prefix of a group */
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
        {
            p += 2;
        }
        /* one group of hex digits */
        uint8_t digits[64];
        uint8_t nd = 0U;
        while (*p != '\0' && !IsSeparator(*p))
        {
            int v = HexVal(*p);
            if (v < 0 || nd >= sizeof(digits))
            {
                return -1;
            }
            digits[nd++] = (uint8_t)v;
            p++;
        }
        if (nd == 0U)
        {
            return -1; /* "0x" with nothing after it */
        }
        if (nd <= 2U)
        {
            if (count >= cap) return -1;
            out[count++] = (nd == 1U) ? digits[0] : (uint8_t)((digits[0] << 4) | digits[1]);
        }
        else
        {
            if ((nd & 1U) != 0U) return -1;
            for (uint8_t i = 0U; i < nd; i = (uint8_t)(i + 2U))
            {
                if (count >= cap) return -1;
                out[count++] = (uint8_t)((digits[i] << 4) | digits[i + 1U]);
            }
        }
    }
    return (int)count;
}

int MbCore_BuildRawRequest(const char *hex_text, uint8_t *out, uint16_t cap)
{
    if (cap < 4U)
    {
        return -1;
    }
    int n = MbCore_ParseHex(hex_text, out, (uint16_t)(cap - 2U));
    if (n < 2) /* at least slave id + function code */
    {
        return -1;
    }
    return (int)MbCore_AppendCrc(out, (uint16_t)n);
}

uint16_t MbCore_BuildRead(uint8_t slave, uint8_t fc, uint16_t address, uint16_t quantity,
                          uint8_t *out)
{
    out[0] = slave;
    out[1] = fc;
    out[2] = (uint8_t)(address >> 8);
    out[3] = (uint8_t)(address & 0xFFU);
    out[4] = (uint8_t)(quantity >> 8);
    out[5] = (uint8_t)(quantity & 0xFFU);
    return MbCore_AppendCrc(out, 6U);
}

uint16_t MbCore_BuildWriteSingle(uint8_t slave, uint16_t address, uint16_t value, uint8_t *out)
{
    out[0] = slave;
    out[1] = 0x06U;
    out[2] = (uint8_t)(address >> 8);
    out[3] = (uint8_t)(address & 0xFFU);
    out[4] = (uint8_t)(value >> 8);
    out[5] = (uint8_t)(value & 0xFFU);
    return MbCore_AppendCrc(out, 6U);
}

uint16_t MbCore_BuildWriteCoil(uint8_t slave, uint16_t address, bool on, uint8_t *out)
{
    out[0] = slave;
    out[1] = 0x05U;
    out[2] = (uint8_t)(address >> 8);
    out[3] = (uint8_t)(address & 0xFFU);
    out[4] = on ? 0xFFU : 0x00U;
    out[5] = 0x00U;
    return MbCore_AppendCrc(out, 6U);
}

uint16_t MbCore_BuildWriteMultiple(uint8_t slave, uint16_t address, const uint16_t *values,
                                   uint8_t count, uint8_t *out)
{
    out[0] = slave;
    out[1] = 0x10U;
    out[2] = (uint8_t)(address >> 8);
    out[3] = (uint8_t)(address & 0xFFU);
    out[4] = 0x00U;
    out[5] = count;
    out[6] = (uint8_t)(2U * count);
    for (uint8_t i = 0U; i < count; i++)
    {
        out[7U + 2U * i] = (uint8_t)(values[i] >> 8);
        out[8U + 2U * i] = (uint8_t)(values[i] & 0xFFU);
    }
    return MbCore_AppendCrc(out, (uint16_t)(7U + 2U * count));
}

/* ------------------------------------------------------------ responses -- */

MbCoreStatus_t MbCore_CheckResponse(const uint8_t *rx, uint16_t len, uint8_t slave, uint8_t fc,
                                    uint8_t *exc, const uint8_t **data, uint8_t *data_len)
{
    if (rx == NULL || len < 5U)
    {
        return MBC_SHORT;
    }
    uint16_t crc = MbCore_Crc16(rx, (uint16_t)(len - 2U));
    if (rx[len - 2U] != (uint8_t)(crc & 0xFFU) || rx[len - 1U] != (uint8_t)(crc >> 8))
    {
        return MBC_BAD_CRC;
    }
    if (rx[0] != slave)
    {
        return MBC_BAD_SLAVE;
    }
    if (rx[1] == (uint8_t)(fc | 0x80U))
    {
        if (len != 5U)
        {
            return MBC_BAD_LEN;
        }
        if (exc != NULL)
        {
            *exc = rx[2];
        }
        return MBC_EXCEPTION;
    }
    if (rx[1] != fc)
    {
        return MBC_BAD_FC;
    }

    if (fc >= 0x01U && fc <= 0x04U)
    {
        uint8_t bc = rx[2];
        if (len != (uint16_t)(3U + bc + 2U))
        {
            return MBC_BAD_LEN;
        }
        if (data != NULL) *data = &rx[3];
        if (data_len != NULL) *data_len = bc;
        return MBC_OK;
    }
    /* write acknowledgements (05, 06, 0F, 10) echo address and value/quantity */
    if (len != 8U)
    {
        return MBC_BAD_LEN;
    }
    if (data != NULL) *data = &rx[2];
    if (data_len != NULL) *data_len = 4U;
    return MBC_OK;
}

const char *MbCore_StatusStr(MbCoreStatus_t st)
{
    switch (st)
    {
    case MBC_OK:        return "ok";
    case MBC_SHORT:     return "short frame";
    case MBC_BAD_CRC:   return "bad CRC";
    case MBC_BAD_SLAVE: return "wrong slave";
    case MBC_BAD_FC:    return "wrong function";
    case MBC_EXCEPTION: return "exception";
    case MBC_BAD_LEN:   return "bad length";
    default:            return "?";
    }
}

/* ----------------------------------------------------------- conversion -- */

uint8_t MbCore_TypeRegisters(uint8_t type)
{
    switch (type)
    {
    case MBC_T_U16:
    case MBC_T_S16:
    case MBC_T_U8_HI:
    case MBC_T_U8_LO:
    case MBC_T_S8_HI:
    case MBC_T_S8_LO:
    case MBC_T_BIT:       return 1U;
    case MBC_T_U32_ABCD:
    case MBC_T_S32_ABCD:
    case MBC_T_U32_CDAB:
    case MBC_T_S32_CDAB:
    case MBC_T_F32_ABCD:
    case MBC_T_F32_CDAB:
    case MBC_T_U32_BADC:
    case MBC_T_S32_BADC:
    case MBC_T_U32_DCBA:
    case MBC_T_S32_DCBA:
    case MBC_T_F32_BADC:
    case MBC_T_F32_DCBA:  return 2U;
    case MBC_T_U64:
    case MBC_T_S64:
    case MBC_T_F64:       return 4U;
    default:              return 0U; /* ASCII and unknown */
    }
}

/* b[0..3] = A B C D as received. */
static uint32_t Word32(const uint8_t *b, char order)
{
    uint32_t a = b[0], bb = b[1], c = b[2], d = b[3];
    switch (order)
    {
    case 'C': return (c << 24) | (d << 16) | (a << 8) | bb;   /* CDAB */
    case 'B': return (bb << 24) | (a << 16) | (d << 8) | c;   /* BADC */
    case 'D': return (d << 24) | (c << 16) | (bb << 8) | a;   /* DCBA */
    default:  return (a << 24) | (bb << 16) | (c << 8) | d;   /* ABCD */
    }
}

static uint64_t Word64(const uint8_t *b)
{
    uint64_t v = 0U;
    for (uint8_t i = 0U; i < 8U; i++)
    {
        v = (v << 8) | b[i];
    }
    return v;
}

static void SetU(MbCoreNumber_t *o, uint32_t v)
{
    o->kind = MBC_NUM_U32;
    o->u = v;
    o->i = 0;
    o->f = (float)v;
}

static void SetI(MbCoreNumber_t *o, int32_t v)
{
    o->kind = MBC_NUM_I32;
    o->u = 0U;
    o->i = v;
    o->f = (float)v;
}

static void SetF(MbCoreNumber_t *o, float v)
{
    o->kind = MBC_NUM_FLOAT;
    o->u = 0U;
    o->i = 0;
    o->f = v;
}

static float BitsToFloat(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

bool MbCore_Decode(uint8_t type, const uint8_t *b, uint8_t bit, MbCoreNumber_t *out)
{
    if (b == NULL || out == NULL)
    {
        return false;
    }
    memset(out, 0, sizeof(*out));

    switch (type)
    {
    case MBC_T_U16: SetU(out, (uint32_t)(((uint32_t)b[0] << 8) | b[1])); return true;
    case MBC_T_S16: SetI(out, (int32_t)(int16_t)(uint16_t)(((uint32_t)b[0] << 8) | b[1])); return true;
    case MBC_T_U8_HI: SetU(out, b[0]); return true;
    case MBC_T_U8_LO: SetU(out, b[1]); return true;
    case MBC_T_S8_HI: SetI(out, (int32_t)(int8_t)b[0]); return true;
    case MBC_T_S8_LO: SetI(out, (int32_t)(int8_t)b[1]); return true;
    case MBC_T_BIT:
        if (bit > 15U) return false;
        SetU(out, (uint32_t)((((uint32_t)b[0] << 8 | b[1]) >> bit) & 1U));
        return true;

    case MBC_T_U32_ABCD: SetU(out, Word32(b, 'A')); return true;
    case MBC_T_U32_CDAB: SetU(out, Word32(b, 'C')); return true;
    case MBC_T_U32_BADC: SetU(out, Word32(b, 'B')); return true;
    case MBC_T_U32_DCBA: SetU(out, Word32(b, 'D')); return true;
    case MBC_T_S32_ABCD: SetI(out, (int32_t)Word32(b, 'A')); return true;
    case MBC_T_S32_CDAB: SetI(out, (int32_t)Word32(b, 'C')); return true;
    case MBC_T_S32_BADC: SetI(out, (int32_t)Word32(b, 'B')); return true;
    case MBC_T_S32_DCBA: SetI(out, (int32_t)Word32(b, 'D')); return true;
    case MBC_T_F32_ABCD: SetF(out, BitsToFloat(Word32(b, 'A'))); return true;
    case MBC_T_F32_CDAB: SetF(out, BitsToFloat(Word32(b, 'C'))); return true;
    case MBC_T_F32_BADC: SetF(out, BitsToFloat(Word32(b, 'B'))); return true;
    case MBC_T_F32_DCBA: SetF(out, BitsToFloat(Word32(b, 'D'))); return true;

    case MBC_T_U64: SetF(out, (float)Word64(b)); return true;
    case MBC_T_S64: SetF(out, (float)(int64_t)Word64(b)); return true;
    case MBC_T_F64:
    {
        uint64_t bits = Word64(b);
        double d;
        memcpy(&d, &bits, sizeof(d));
        SetF(out, (float)d);
        return true;
    }
    default:
        return false; /* ASCII is handled by the caller (text, not a number) */
    }
}
