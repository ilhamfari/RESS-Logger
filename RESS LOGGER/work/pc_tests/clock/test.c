/* Clock and time zone behaviour: real ress_app.c and friends, fake hardware.
 * Each scenario runs in its own process (argument), as a fresh power-up. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ress_app.h"
#include "datalogger.h"
#include "esp_bridge.h"
#include "esp_watch.h"
#include "settings_store.h"
#include "configurable_modbus.h"
#include "modbus_master.h"
#include "at24c256.h"
#include "w25q16.h"
#include "health.h"
#include "fatfs.h"
#include "ress_sensors.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

int hiwdg;
volatile uint8_t g_trace_ring[24];
volatile uint8_t g_trace_pos;
SPI_HandleTypeDef hspi3;
I2C_HandleTypeDef hi2c1;
UART_HandleTypeDef huart1, huart2, huart3, huart6;
static uint32_t s_tick = 100;
uint32_t HAL_GetTick(void) { return s_tick; }
void HAL_Delay(uint32_t ms) { s_tick += ms; }

/* ---- health ---- */
static int s_health[8];
void Health_Init(void) {}
void Health_BootProbe(void) {}
void Health_Report(HealthComp_t c, int reason, const char *d) { (void)d; s_health[c] = reason; }
void Health_Ok(HealthComp_t c) { s_health[c] = 0; }

/* ---- board inputs: DI1 active, DI2 not; every analog channel at 5.0 V ---- */
#define ADS_ADDR (0x48 << 1)
RTC_TypeDef fake_rtc;
PWR_TypeDef fake_pwr;
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin) { (void)port; return pin == DI1_Pin ? GPIO_PIN_RESET : GPIO_PIN_SET; }

/* ---- DS3231: registers, running on its own seconds counter ---- */
static bool rtc_present = true;
static uint8_t rtc_status = 0;          /* bit 7: oscillator stopped */
static int64_t rtc_base;                /* epoch at tick 0 */
static int rtc_writes;
static int64_t Days(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = y / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static uint32_t Epoch(int y, int mo, int d, int h, int mi, int s) { return (uint32_t)(Days(y, mo, d) * 86400 + h * 3600 + mi * 60 + s); }
static uint32_t EpochOf(const DS3231_Time_t *t) { return Epoch(t->year, t->month, t->date, t->hour, t->minute, t->second); }
static uint32_t rtc_now(void) { return (uint32_t)(rtc_base + s_tick / 1000); }
static void rtc_set(uint32_t epoch) { rtc_base = (int64_t)epoch - s_tick / 1000; }
static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static int bin(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
HAL_StatusTypeDef HAL_I2C_IsDeviceReady(I2C_HandleTypeDef *h, uint16_t a, uint32_t n, uint32_t t) { (void)h; (void)a; (void)n; (void)t; return rtc_present ? HAL_OK : HAL_ERROR; }
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t sz, uint8_t *d, uint16_t n, uint32_t t)
{
    (void)h; (void)sz; (void)t;
    if (a == ADS_ADDR) { d[0] = 12000 >> 8; d[1] = 12000 & 0xFF; return HAL_OK; }
    if (!rtc_present) return HAL_ERROR;
    if (mem == 0x0F) { d[0] = rtc_status; return HAL_OK; }
    CHECK(mem == 0 && n == 7);
    uint32_t e = rtc_now();
    int64_t z = e / 86400 + 719468;
    int64_t era = z / 146097;
    int doe = (int)(z - era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = (int)(yoe + era * 400);
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    int day = doy - (153 * mp + 2) / 5 + 1;
    int month = mp + (mp < 10 ? 3 : -9);
    y += month <= 2;
    d[0] = bcd((int)(e % 60)); d[1] = bcd((int)(e / 60 % 60)); d[2] = bcd((int)(e / 3600 % 24)); d[3] = 1;
    d[4] = bcd(day); d[5] = bcd(month); d[6] = bcd(y - 2000);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t sz, uint8_t *d, uint16_t n, uint32_t t)
{
    (void)h; (void)sz; (void)t; (void)n;
    if (a == ADS_ADDR) return HAL_OK;
    if (!rtc_present) return HAL_ERROR;
    if (mem == 0x0F) { rtc_status = d[0]; return HAL_OK; }
    rtc_writes++;
    rtc_set(Epoch(2000 + bin(d[6]), bin(d[5]), bin(d[4]), bin(d[2]), bin(d[1]), bin(d[0])));
    return HAL_OK;
}

/* ---- EEPROM and flash (kept in files so a "reboot" keeps them) ---- */
static uint8_t s_eeprom_data[32768];
void AT24C256_Init(AT24C256_Handle_t *dev, I2C_HandleTypeDef *h) { dev->hi2c = h; }
HAL_StatusTypeDef AT24C256_Read(AT24C256_Handle_t *dev, uint16_t a, uint8_t *d, uint16_t n) { (void)dev; memcpy(d, &s_eeprom_data[a], n); return HAL_OK; }
HAL_StatusTypeDef AT24C256_Write(AT24C256_Handle_t *dev, uint16_t a, const uint8_t *d, uint16_t n) { (void)dev; memcpy(&s_eeprom_data[a], d, n); return HAL_OK; }
static uint8_t s_flash[16u * 1024u * 1024u];
void W25Q16_Init(W25Q16_Handle_t *d, SPI_HandleTypeDef *s, GPIO_TypeDef *p, uint16_t n) { (void)d; (void)s; (void)p; (void)n; }
HAL_StatusTypeDef W25Q16_ReadJedecId(W25Q16_Handle_t *d, uint8_t id[3]) { (void)d; id[0] = 0xEF; id[1] = 0x40; id[2] = 0x18; return HAL_OK; }
HAL_StatusTypeDef W25Q16_Read(W25Q16_Handle_t *d, uint32_t a, uint8_t *o, uint32_t n) { (void)d; memcpy(o, &s_flash[a], n); return HAL_OK; }
HAL_StatusTypeDef W25Q16_Write(W25Q16_Handle_t *d, uint32_t a, const uint8_t *in, uint32_t n) { (void)d; for (uint32_t i = 0; i < n; i++) s_flash[a + i] &= in[i]; return HAL_OK; }
HAL_StatusTypeDef W25Q16_EraseSector(W25Q16_Handle_t *d, uint32_t a) { (void)d; memset(&s_flash[a & ~4095u], 0xFF, 4096); return HAL_OK; }
HAL_StatusTypeDef W25Q16_StartEraseSector(W25Q16_Handle_t *d, uint32_t a) { return W25Q16_EraseSector(d, a); }
bool W25Q16_IsBusy(W25Q16_Handle_t *d) { (void)d; return false; }

/* ---- SD card: a few files in RAM ---- */
FATFS USERFatFS;
char USERPath[4] = "0:/";
static struct { char name[48]; char data[16384]; uint32_t len; } s_file[16];
static uint32_t s_nfiles;
FRESULT f_mount(FATFS *fs, const char *p, int o) { (void)fs; (void)p; (void)o; return FR_OK; }
FRESULT f_mkdir(const char *p) { (void)p; return FR_OK; }
FRESULT f_open(FIL *f, const char *path, int mode)
{
    (void)mode;
    uint32_t i = 0;
    while (i < s_nfiles && strcmp(s_file[i].name, path) != 0) i++;
    if (i == s_nfiles) { CHECK(s_nfiles < 16); strcpy(s_file[s_nfiles++].name, path); }
    f->file = (int)i; f->pos = 0;
    return FR_OK;
}
FRESULT f_lseek(FIL *f, uint32_t p) { f->pos = p; return FR_OK; }
FRESULT f_read(FIL *f, void *d, UINT n, UINT *br) { uint32_t left = s_file[f->file].len - f->pos; *br = n < left ? n : left; memcpy(d, s_file[f->file].data + f->pos, *br); f->pos += *br; return FR_OK; }
FRESULT f_write(FIL *f, const void *d, UINT n, UINT *bw) { CHECK(f->pos + n < sizeof(s_file[0].data)); memcpy(s_file[f->file].data + f->pos, d, n); f->pos += n; if (f->pos > s_file[f->file].len) s_file[f->file].len = f->pos; *bw = n; return FR_OK; }
FRESULT f_sync(FIL *f) { (void)f; return FR_OK; }
FRESULT f_close(FIL *f) { (void)f; return FR_OK; }
uint32_t f_size(FIL *f) { return s_file[f->file].len; }
static const char *File(const char *name)
{
    char path[64];
    snprintf(path, sizeof(path), "0:/GWLOG2/%s", name);
    for (uint32_t i = 0; i < s_nfiles; i++) if (strcmp(s_file[i].name, path) == 0) return s_file[i].data;
    return NULL;
}

/* ---- UART to the ESP32 ---- */
static uint8_t *s_rx;
HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *h, const uint8_t *d, uint16_t n, uint32_t t) { (void)h; (void)d; (void)n; (void)t; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *h, uint8_t *d, uint16_t n) { (void)h; (void)n; s_rx = d; return HAL_OK; }
static void FromEsp(const char *payload)
{
    char frame[200];
    uint8_t x = 0;
    for (const char *p = payload; *p; p++) x ^= (uint8_t)*p;
    snprintf(frame, sizeof(frame), "$%s*%02X\r\n", payload, x);
    for (const char *p = frame; *p; p++) { *s_rx = (uint8_t)*p; HAL_UART_RxCpltCallback(&huart2); }
    RESS_App_Process();
}

/* ---- the parts of the application that are not under test ---- */
void EspWatch_Init(void) {}
void EspWatch_OnHeartbeat(const EspStatus_t *s) { (void)s; }
void EspWatch_OnPublished(void) {}
void EspWatch_Process(bool w) { (void)w; }
const EspStatus_t *EspWatch_Status(void) { return NULL; }
uint32_t EspWatch_ResetCount(void) { return 0; }
void Modbus_InitChannel(uint8_t c, UART_HandleTypeDef *h) { (void)c; (void)h; }
void Modbus_Poll(void) {}
static ModbusDevice_t *s_dev;
bool Modbus_RegisterDevice(ModbusDevice_t *d) { s_dev = d; return true; }
bool Modbus_SelectChannel(uint8_t c) { (void)c; return true; }
void Modbus_SetLineSettings(uint32_t b, ModbusFormat_t f) { (void)b; (void)f; }
ModbusStatus_t Modbus_ReadRegisters(uint8_t a, uint8_t fc, uint16_t s, uint16_t n, uint8_t *o, uint8_t *e) { (void)a; (void)fc; (void)s; (void)e; memset(o, 0, 2u * n); return MB_OK; }
ModbusStatus_t Modbus_WriteRegister(uint8_t a, uint16_t b, uint16_t c, uint8_t *d) { (void)a; (void)b; (void)c; (void)d; return MB_OK; }
ModbusStatus_t Modbus_RawTransaction(uint8_t c, const uint8_t *t, uint16_t n, uint8_t *r, uint16_t cap, uint16_t *len, uint32_t to) { (void)c; (void)t; (void)n; (void)r; (void)cap; (void)to; *len = 0; return MB_ERR_TIMEOUT; }
uint16_t Modbus_U16(const uint8_t *d, uint16_t i) { return (uint16_t)((d[2 * i] << 8) | d[2 * i + 1]); }
const char *Modbus_StatusStr(ModbusStatus_t s) { (void)s; return "?"; }

/* ---- helpers ---- */
static void Run(uint32_t seconds) { for (uint32_t i = 0; i < seconds * 10; i++) { s_tick += 100; RESS_App_Process(); } }
static uint32_t Now(void) { DS3231_Time_t t; bool v; (void)RESS_App_GetTimeInfo(&t, &v); CHECK(v); return EpochOf(&t); }
static bool Valid(void) { DS3231_Time_t t; bool v; (void)RESS_App_GetTimeInfo(&t, &v); return v; }
static uint32_t LocalNow(void) { DS3231_Time_t t; CHECK(RESS_App_GetLocalTime(&t)); return EpochOf(&t); }
static void Boot(void) { memset(s_flash, 0xFF, sizeof(s_flash)); RESS_App_Init(); }
static void OneDevice(void)
{
    CM_DeviceConfig_t d; CM_PointConfig_t p; char why[64];
    memset(&d, 0, sizeof(d)); memset(&p, 0, sizeof(p));
    d.enabled = true; strcpy(d.device_key, "meter"); d.slave_id = 1; d.baud_rate = 9600; d.poll_interval_ms = 1000; d.offline_retry_ms = 1000; d.point_count = 1;
    p.enabled = p.publish = true; strcpy(p.key, "va"); p.function_code = 3; p.register_count = 1; p.scale = 1.0f;
    CHECK(CM_StageBegin(5) && CM_StageDevice(5, 0, &d) && CM_StagePoint(5, 0, 0, &p));
    memset(&d, 0, sizeof(d));
    for (uint8_t i = 1; i < CM_MAX_DEVICES; i++) CHECK(CM_StageDevice(5, i, &d));
    CHECK(CM_StageCommit(5, why, sizeof(why)));
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    memset(s_eeprom_data, 0xFF, sizeof(s_eeprom_data));
    uint32_t utc = Epoch(2026, 12, 13, 16, 58, 30);   /* 23:58:30 in GMT+7 */

    if (strcmp(argv[1], "rtc_only") == 0)
    {
        rtc_set(utc);
        Boot();                                       /* the ESP32 never says anything */
        uint32_t age;
        CHECK(Valid() && RESS_App_GetTimeSource(&age) == TIME_SRC_RTC);
        CHECK(Now() == rtc_now() && LocalNow() == rtc_now() + 7 * 3600);
        CHECK(strcmp(RESS_App_TimezoneText(), "+07:00") == 0);
        OneDevice();
        Run(200);                                     /* across local midnight */
        const char *a = File("261213_1.CSV"), *b = File("261214_1.CSV");
        CHECK(a != NULL && b != NULL);
        CHECK(strncmp(a, "timestamp_utc+07:00,epoch,seq,device,online,va\r\n", 49 - 1) == 0);
        CHECK(strstr(a, "\r\n2026-12-13 23:59:00,") != NULL);
        CHECK(strstr(b, "\r\n2026-12-14 00:00:00,") != NULL && strstr(b, "\r\n2026-12-14 00:01:00,") != NULL);
        char row[64];
        snprintf(row, sizeof(row), "2026-12-13 23:59:00,%u,", (unsigned)Epoch(2026, 12, 13, 16, 59, 0));
        CHECK(strstr(a, row) != NULL);                 /* the epoch column stays UTC */
        printf("%s\n", a);
    }
    else if (strcmp(argv[1], "drift") == 0)
    {
        rtc_set(utc);
        Boot();
        rtc_set(rtc_now() + 20);                      /* software clock is 20 s slow */
        Run(61);
        CHECK(Now() == rtc_now());
        rtc_set(rtc_now() - 9);                       /* and now fast */
        Run(61);
        CHECK(Now() == rtc_now());
    }
    else if (strcmp(argv[1], "rtc_late") == 0)
    {
        rtc_present = false;
        Boot();
        CHECK(!Valid() && s_health[HC_RTC] == 1);
        Run(100);
        CHECK(!Valid());
        rtc_present = true;
        rtc_set(utc);
        Run(31);
        CHECK(Valid() && Now() == rtc_now() && s_health[HC_RTC] == 0);
    }
    else if (strcmp(argv[1], "rtc_unset") == 0)
    {
        rtc_status = 0x80;                            /* new battery, never set */
        rtc_set(Epoch(2027, 1, 1, 0, 0, 0));
        Boot();
        CHECK(!Valid() && s_health[HC_RTC] == 2);
        FromEsp("CMD,TIME,2026,12,13,16,58,30,0");
        CHECK(Now() == utc && rtc_now() == utc && (rtc_status & 0x80) == 0);
        uint32_t age;
        CHECK(RESS_App_GetTimeSource(&age) == TIME_SRC_NTP);
        Run(120);
        CHECK(RESS_App_GetTimeSource(&age) == TIME_SRC_NTP);   /* still fresh */
        Run(900);
        CHECK(RESS_App_GetTimeSource(&age) == TIME_SRC_RTC);   /* ESP32 quiet */
        CHECK(Now() == rtc_now());
    }
    else if (strcmp(argv[1], "no_rtc_chip") == 0)
    {
        rtc_present = false;
        Boot();
        FromEsp("CMD,TIME,2026,12,13,16,58,30,0");
        CHECK(Now() == utc);
        Run(300);
        CHECK(Now() == utc + 300);
    }
    else if (strcmp(argv[1], "zone") == 0)
    {
        rtc_set(utc);
        Boot();
        FromEsp("STAT,ESP,10,power-on,1,-50,0,0,0,100000,-1,1,1.0.0");      /* older ESP32 */
        CHECK(strcmp(RESS_App_TimezoneText(), "+07:00") == 0);
        FromEsp("STAT,ESP,20,power-on,1,-50,0,0,0,100000,-1,1,1.0.0,480");
        CHECK(strcmp(RESS_App_TimezoneText(), "+08:00") == 0 && LocalNow() == Now() + 8 * 3600);
        CHECK(Settings_LoadTimezone(420) == 480);
        FromEsp("STAT,ESP,30,power-on,1,-50,0,0,0,100000,-1,1,1.0.0,-210");
        CHECK(strcmp(RESS_App_TimezoneText(), "-03:30") == 0 && LocalNow() == Now() - 210 * 60);
        FromEsp("STAT,ESP,40,power-on,1,-50,0,0,0,100000,-1,1,1.0.0,0");
        CHECK(strcmp(RESS_App_TimezoneText(), "+00:00") == 0 && Settings_LoadTimezone(420) == 0);
        FromEsp("STAT,ESP,50,power-on,1,-50,0,0,0,100000,-1,1,1.0.0,2000");   /* nonsense */
        CHECK(Settings_LoadTimezone(420) == 0);
        RESS_App_Init();                               /* restart without the ESP32 */
        CHECK(strcmp(RESS_App_TimezoneText(), "+00:00") == 0);
    }
    else if (strcmp(argv[1], "settime") == 0)
    {
        rtc_status = 0x80;
        Boot();
        CHECK(RESS_App_SetLocalTime(2026, 12, 14, 3, 0, 0));
        CHECK(Now() == Epoch(2026, 12, 13, 20, 0, 0) && rtc_now() == Now());
        CHECK(LocalNow() == Epoch(2026, 12, 14, 3, 0, 0));
        CHECK(!RESS_App_SetLocalTime(2025, 1, 1, 0, 0, 0));
    }
    else if (strcmp(argv[1], "inputs") == 0)
    {
        /* A logger with board inputs only, set up as the ESP32 does it. */
        rtc_set(utc);
        Boot();
        char frame[160];
        FromEsp("CMD,CFGBEGIN,9");
        for (int slot = 0; slot < CM_MAX_DEVICES; slot++)
        {
            snprintf(frame, sizeof(frame), "CMD,CFGDEV,9,%d,0,,1,9600,0,5000,15000,0,0", slot);
            FromEsp(frame);
        }
        FromEsp("CMD,CFGIO,9,0,1,0,1,tank,0,100,250");      /* 0-10 V */
        FromEsp("CMD,CFGIO,9,1,2,0,2,press,0,16,250");      /* 5 V on 250 ohm: 20 mA */
        FromEsp("CMD,CFGIO,9,4,2,0,3,water,0,0,1000");      /* counter */
        FromEsp("CMD,CFGIO,9,5,1,1,0,door,0,0,1");          /* state, inverted */
        FromEsp("CMD,CFGEND,9");
        CHECK(CM_GetRevision() == 9 && CM_GetEnabledDeviceCount() == 0 && RESS_IO_AnyEnabled());
        FromEsp("CMD,IOSET,4,123456.789");
        Run(120);
        const char *a = File("261213_I.CSV");
        CHECK(a != NULL);
        CHECK(strncmp(a, "timestamp_utc+07:00,epoch,seq,device,online,tank,press,water,door\r\n", 67) == 0);
        CHECK(strstr(a, ",io,1,50.0,16.00,123456.789,1\r\n") != NULL);
        CHECK(File("261213_1.CSV") == NULL);
        printf("%s", a);
        RESS_App_Init();                              /* restart without the ESP32 */
        CHECK(CM_GetRevision() == 9 && RESS_IO_AnyEnabled());
        CHECK(strcmp(RESS_IO_GetConfig()[4].key, "water") == 0 && RESS_IO_GetConfig()[5].invert == 1);
        IO_Snapshot_t io;
        RESS_IO_GetSnapshot(&io);
        CHECK(io.count == 4 && io.points[2].value.value.u32 == 123456789U);
    }
    else
    {
        CHECK(!"unknown scenario");
    }
    printf("%s ok\n", argv[1]);
    return 0;
}
