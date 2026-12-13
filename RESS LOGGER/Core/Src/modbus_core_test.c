/**
  * Built-in checks for modbus_core.c using the standard example frames:
  *   request  11 03 00 6B 00 03  + CRC 76 87
  *   response 11 03 06 AE 41 56 52 43 40  + CRC 49 AD
  * Callable from the console (MBTEST) and from tests. No hardware access.
  */
#include "modbus_core.h"
#include "ress_util.h"
#include <string.h>

static uint32_t FloatBits(float f)
{
    uint32_t b;
    memcpy(&b, &f, sizeof(b));
    return b;
}

bool MbCore_SelfTest(void)
{
    static const uint8_t req[8] = { 0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76, 0x87 };
    static const uint8_t rsp[11] = { 0x11, 0x03, 0x06, 0xAE, 0x41, 0x56, 0x52, 0x43, 0x40, 0x49, 0xAD };
    uint8_t buf[16];
    bool ok = true;

    /* CRC: bytes 76 87 means the 16-bit value 0x8776 */
    ok &= (MbCore_Crc16(req, 6U) == 0x8776U);
    ok &= (MbCore_Crc16(rsp, 9U) == 0xAD49U);

    /* raw hex request, CRC added automatically, several text styles */
    ok &= (MbCore_BuildRawRequest("11 03 00 6B 00 03", buf, sizeof(buf)) == 8) && (memcmp(buf, req, 8U) == 0);
    ok &= (MbCore_BuildRawRequest("0x11,0x03,0x00,0x6B,0x00,0x03", buf, sizeof(buf)) == 8) && (memcmp(buf, req, 8U) == 0);
    ok &= (MbCore_BuildRawRequest("1103006B0003", buf, sizeof(buf)) == 8) && (memcmp(buf, req, 8U) == 0);
    ok &= (MbCore_BuildRawRequest("11 03 00 6b 00 03", buf, sizeof(buf)) == 8) && (memcmp(buf, req, 8U) == 0);
    ok &= (MbCore_BuildRawRequest("1103006B000", buf, sizeof(buf)) == -1);   /* odd digit count */
    ok &= (MbCore_BuildRawRequest("11 03 ZZ", buf, sizeof(buf)) == -1);      /* not hex */
    ok &= (MbCore_BuildRawRequest("11", buf, sizeof(buf)) == -1);            /* too short */
    ok &= (MbCore_BuildRawRequest("11 03 00 6B 00 03", buf, 6U) == -1);      /* buffer too small */

    /* guided builders */
    ok &= (MbCore_BuildRead(0x11U, 0x03U, 0x006BU, 3U, buf) == 8U) && (memcmp(buf, req, 8U) == 0);
    {
        uint8_t w[8];
        ok &= (MbCore_BuildWriteSingle(0x01U, 0x0120U, 0x0000U, w) == 8U);
        ok &= (MbCore_Crc16(w, 8U) == 0U); /* a frame including its own CRC always checks to 0 */
    }

    /* response validation */
    {
        const uint8_t *data = NULL;
        uint8_t dlen = 0U;
        uint8_t exc = 0U;
        uint8_t bad[11];

        ok &= (MbCore_CheckResponse(rsp, 11U, 0x11U, 0x03U, &exc, &data, &dlen) == MBC_OK);
        ok &= (dlen == 6U) && (data == &rsp[3]);

        memcpy(bad, rsp, sizeof(bad));
        bad[10] ^= 0x01U;
        ok &= (MbCore_CheckResponse(bad, 11U, 0x11U, 0x03U, NULL, NULL, NULL) == MBC_BAD_CRC);

        ok &= (MbCore_CheckResponse(rsp, 11U, 0x12U, 0x03U, NULL, NULL, NULL) == MBC_BAD_SLAVE);
        ok &= (MbCore_CheckResponse(rsp, 11U, 0x11U, 0x04U, NULL, NULL, NULL) == MBC_BAD_FC);
        ok &= (MbCore_CheckResponse(rsp, 4U, 0x11U, 0x03U, NULL, NULL, NULL) == MBC_SHORT);
        ok &= (MbCore_CheckResponse(rsp, 9U, 0x11U, 0x03U, NULL, NULL, NULL) == MBC_BAD_CRC);

        /* exception answer: slave 11, FC 83, code 02 */
        buf[0] = 0x11U; buf[1] = 0x83U; buf[2] = 0x02U;
        (void)MbCore_AppendCrc(buf, 3U);
        ok &= (MbCore_CheckResponse(buf, 5U, 0x11U, 0x03U, &exc, NULL, NULL) == MBC_EXCEPTION) && (exc == 2U);

        /* byte count says 8 but only 6 data bytes follow */
        memcpy(bad, rsp, sizeof(bad));
        bad[2] = 0x08U;
        (void)MbCore_AppendCrc(bad, 9U);
        ok &= (MbCore_CheckResponse(bad, 11U, 0x11U, 0x03U, NULL, NULL, NULL) == MBC_BAD_LEN);
    }

    /* conversion of the data bytes AE 41 56 52 43 40 */
    {
        static const uint8_t d[8] = { 0xAE, 0x41, 0x56, 0x52, 0x43, 0x40, 0x00, 0x00 };
        MbCoreNumber_t n;

        ok &= MbCore_Decode(MBC_T_U16, d, 0U, &n) && n.kind == MBC_NUM_U32 && n.u == 44609UL;
        ok &= MbCore_Decode(MBC_T_S16, d, 0U, &n) && n.kind == MBC_NUM_I32 && n.i == -20927L;
        ok &= MbCore_Decode(MBC_T_U16, &d[2], 0U, &n) && n.u == 22098UL;
        ok &= MbCore_Decode(MBC_T_U16, &d[4], 0U, &n) && n.u == 17216UL;

        ok &= MbCore_Decode(MBC_T_U32_ABCD, d, 0U, &n) && n.u == 0xAE415652UL;
        ok &= MbCore_Decode(MBC_T_U32_CDAB, d, 0U, &n) && n.u == 0x5652AE41UL;
        ok &= MbCore_Decode(MBC_T_U32_BADC, d, 0U, &n) && n.u == 0x41AE5256UL;
        ok &= MbCore_Decode(MBC_T_U32_DCBA, d, 0U, &n) && n.u == 0x525641AEUL;
        ok &= MbCore_Decode(MBC_T_S32_ABCD, d, 0U, &n) && n.kind == MBC_NUM_I32 && n.i == (int32_t)0xAE415652UL;
        ok &= MbCore_Decode(MBC_T_S32_DCBA, d, 0U, &n) && n.i == 0x525641AEL;

        ok &= MbCore_Decode(MBC_T_F32_ABCD, d, 0U, &n) && n.kind == MBC_NUM_FLOAT && FloatBits(n.f) == 0xAE415652UL;
        ok &= MbCore_Decode(MBC_T_F32_CDAB, d, 0U, &n) && FloatBits(n.f) == 0x5652AE41UL;
        ok &= MbCore_Decode(MBC_T_F32_BADC, d, 0U, &n) && FloatBits(n.f) == 0x41AE5256UL;
        ok &= MbCore_Decode(MBC_T_F32_DCBA, d, 0U, &n) && FloatBits(n.f) == 0x525641AEUL;

        ok &= MbCore_Decode(MBC_T_U8_HI, d, 0U, &n) && n.u == 0xAEUL;
        ok &= MbCore_Decode(MBC_T_U8_LO, d, 0U, &n) && n.u == 0x41UL;
        ok &= MbCore_Decode(MBC_T_S8_HI, d, 0U, &n) && n.i == -82L;
        ok &= MbCore_Decode(MBC_T_S8_LO, d, 0U, &n) && n.i == 65L;

        ok &= MbCore_Decode(MBC_T_BIT, d, 0U, &n) && n.u == 1UL;    /* 0xAE41 bit 0 */
        ok &= MbCore_Decode(MBC_T_BIT, d, 1U, &n) && n.u == 0UL;    /* bit 1 */
        ok &= MbCore_Decode(MBC_T_BIT, d, 6U, &n) && n.u == 1UL;    /* bit 6 */
        ok &= MbCore_Decode(MBC_T_BIT, d, 15U, &n) && n.u == 1UL;   /* bit 15 */
        ok &= !MbCore_Decode(MBC_T_BIT, d, 16U, &n);
        ok &= !MbCore_Decode(MBC_T_ASCII, d, 0U, &n);
    }
    {
        static const uint8_t u64[8] = { 0, 0, 0, 0, 0, 1, 0, 0 };            /* 65536 */
        static const uint8_t s64[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }; /* -1 */
        static const uint8_t f64[8] = { 0x3F, 0xF0, 0, 0, 0, 0, 0, 0 };      /* 1.0 */
        MbCoreNumber_t n;
        ok &= MbCore_Decode(MBC_T_U64, u64, 0U, &n) && n.kind == MBC_NUM_FLOAT && FloatBits(n.f) == FloatBits(65536.0f);
        ok &= MbCore_Decode(MBC_T_S64, s64, 0U, &n) && FloatBits(n.f) == FloatBits(-1.0f);
        ok &= MbCore_Decode(MBC_T_F64, f64, 0U, &n) && FloatBits(n.f) == FloatBits(1.0f);
    }

    /* fixed-point text, including values beyond the old 400000 limit */
    {
        static const struct { float value; uint8_t decimals; const char *text; } cases[] = {
            { 230.1f, 1U, "230.1" },          { -12.5f, 2U, "-12.50" },
            { -0.04f, 1U, "0.0" },            { 999.9999f, 2U, "1000.00" },
            { 400001.0f, 0U, "400001" },      { 1234567.0f, 1U, "1234567.0" },
            { 3000000000.0f, 0U, "3000000000" }, { -5000000000.0f, 0U, "-5000000000" },
        };
        char text[24];
        for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            (void)RESS_FmtFixed(text, sizeof(text), cases[i].value, cases[i].decimals);
            ok &= (strcmp(text, cases[i].text) == 0);
        }
    }

    /* register counts */
    ok &= (MbCore_TypeRegisters(MBC_T_U16) == 1U) && (MbCore_TypeRegisters(MBC_T_F32_DCBA) == 2U) &&
          (MbCore_TypeRegisters(MBC_T_F64) == 4U) && (MbCore_TypeRegisters(MBC_T_ASCII) == 0U);

    return ok;
}
