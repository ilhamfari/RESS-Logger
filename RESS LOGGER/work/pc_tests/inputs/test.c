/* Board inputs: the real ress_sensors.c and ads1115.c with fake pins, ADC,
 * backup registers and EEPROM. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ress_sensors.h"
#include "settings_store.h"
#include "health.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static uint32_t s_tick = 100;
uint32_t HAL_GetTick(void) { return s_tick; }
RTC_TypeDef fake_rtc;
PWR_TypeDef fake_pwr;

static int s_level[2] = { 1, 1 };       /* pin level: 0 = input active */
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    (void)port;
    return s_level[pin == DI2_Pin] ? GPIO_PIN_SET : GPIO_PIN_RESET;
}

static int16_t s_raw[4];
static int s_mux;
static int s_adc_dead;
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t sz, uint8_t *d, uint16_t n, uint32_t t)
{
    (void)h; (void)mem; (void)sz; (void)n; (void)t;
    CHECK(a == (0x48 << 1));
    if (s_adc_dead) return HAL_ERROR;
    s_mux = (((d[0] << 8 | d[1]) >> 12) & 7) - 4;       /* AINx against GND */
    CHECK(s_mux >= 0 && s_mux < 4);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t sz, uint8_t *d, uint16_t n, uint32_t t)
{
    (void)h; (void)a; (void)mem; (void)sz; (void)t;
    CHECK(n == 2);
    if (s_adc_dead) return HAL_ERROR;
    d[0] = (uint8_t)((uint16_t)s_raw[s_mux] >> 8);
    d[1] = (uint8_t)s_raw[s_mux];
    return HAL_OK;
}

static int s_fault;                     /* 0 = the inputs are healthy */
void Health_Report(HealthComp_t c, int reason, const char *d) { (void)d; CHECK(c == HC_ADS); s_fault = reason; }
void Health_Ok(HealthComp_t c) { CHECK(c == HC_ADS); s_fault = 0; }

static uint32_t s_eeprom[IO_DI_COUNT];
static int s_stored, s_saves;
bool Settings_LoadCounters(uint32_t *p, uint8_t n) { if (s_stored) memcpy(p, s_eeprom, n * sizeof(*p)); return s_stored != 0; }
bool Settings_SaveCounters(const uint32_t *p, uint8_t n) { memcpy(s_eeprom, p, n * sizeof(*p)); s_stored = 1; s_saves++; return true; }

/* ---- helpers ---- */
static I2C_HandleTypeDef s_i2c;
static void Ms(uint32_t ms) { while (ms--) { s_tick++; RESS_IO_Tick1ms(); RESS_IO_Process(); } }
static void Pulse(int di) { s_level[di] = 0; Ms(30); s_level[di] = 1; Ms(30); }
/* Field voltage to ADC counts: 0.3 divider, +-4.096 V range. */
static int16_t Counts(double volts) { return (int16_t)lround(volts * 0.3 / 4.096 * 32768.0); }

static IO_ChannelConfig_t Channel(uint8_t mode, const char *key, float low, float high, float param, uint8_t decimals)
{
    IO_ChannelConfig_t c;
    memset(&c, 0, sizeof(c));
    c.mode = mode; c.low = low; c.high = high; c.param = param; c.decimals = decimals;
    strcpy(c.key, key);
    return c;
}

static void Apply(const IO_ChannelConfig_t *list)
{
    RESS_IO_StageBegin(1);
    for (uint8_t i = 0; i < IO_COUNT; i++) if (list[i].mode != IO_MODE_OFF) CHECK(RESS_IO_Stage(1, i, &list[i]));
    RESS_IO_Commit();
}

static CM_PointValue_t Value(const char *key)
{
    IO_Snapshot_t s;
    RESS_IO_GetSnapshot(&s);
    for (uint8_t i = 0; i < s.count; i++) if (strcmp(s.points[i].key, key) == 0) return s.points[i].value;
    CHECK(!"no such input");
    exit(1);
}
static int Near(const char *key, double want) { CM_PointValue_t v = Value(key); return v.valid && fabs(v.value.real - want) < 0.01; }

static void Refused(void)
{
    IO_ChannelConfig_t c = Channel(IO_MODE_VOLTAGE, "a", 0, 10, 250, 2);
    RESS_IO_StageBegin(3);
    CHECK(RESS_IO_Stage(3, 0, &c));
    CHECK(!RESS_IO_Stage(2, 0, &c) && !RESS_IO_Stage(3, IO_COUNT, &c));
    c.key[0] = 0;                                              CHECK(!RESS_IO_Stage(3, 0, &c));
    c = Channel(IO_MODE_VOLTAGE, "a", NAN, 10, 250, 2);        CHECK(!RESS_IO_Stage(3, 0, &c));
    c = Channel(IO_MODE_VOLTAGE, "a", 0, 10, 250, 5);          CHECK(!RESS_IO_Stage(3, 0, &c));
    c = Channel(IO_MODE_CURRENT, "a", 0, 10, 5, 2);            CHECK(!RESS_IO_Stage(3, 0, &c));
    c = Channel(IO_MODE_COUNTER, "a", 0, 0, 0, 0);             CHECK(!RESS_IO_Stage(3, 4, &c));
    c = Channel(3, "a", 0, 10, 250, 2);                        CHECK(!RESS_IO_Stage(3, 0, &c));
}

static void Analog(void)
{
    IO_ChannelConfig_t list[IO_COUNT] = { 0 };
    list[0] = Channel(IO_MODE_VOLTAGE, "level", 0, 100, 250, 1);
    list[1] = Channel(IO_MODE_CURRENT, "press", 0, 16, 250, 2);
    list[3] = Channel(IO_MODE_VOLTAGE, "temp", -20, 80, 250, 1);
    Apply(list);
    CHECK(!Value("level").valid);                   /* nothing read yet */

    s_raw[0] = Counts(5.0); s_raw[1] = Counts(3.0); s_raw[3] = Counts(5.0);   /* 3 V on 250 ohm = 12 mA */
    Ms(2000);
    CHECK(Near("level", 50.0) && Near("press", 8.0) && Near("temp", 30.0) && s_fault == 0);
    s_raw[0] = -50; Ms(500);                        /* a little below ground */
    CHECK(Near("level", 0.0));

    s_raw[1] = Counts(1.0); Ms(1500);  CHECK(Near("press", 0.0) && s_fault == 0);    /* 4 mA */
    s_raw[1] = Counts(5.0); Ms(1500);  CHECK(Near("press", 16.0) && s_fault == 0);   /* 20 mA */
    s_raw[1] = Counts(0.75); Ms(1500); CHECK(!Value("press").valid && s_fault == 4); /* 3 mA */
    s_raw[1] = 0; Ms(1500);            CHECK(!Value("press").valid && s_fault == 4); /* broken wire */
    s_raw[1] = Counts(5.5); Ms(1500);  CHECK(!Value("press").valid && s_fault == 4); /* 22 mA */
    s_raw[1] = Counts(3.0); Ms(1500);  CHECK(Near("press", 8.0) && s_fault == 0);

    s_adc_dead = 1; Ms(100);
    CHECK(s_fault == 1 && !Value("level").valid && !Value("press").valid);
    s_adc_dead = 0; Ms(5000);
    CHECK(!Value("level").valid);                   /* retries every 10 s */
    Ms(7000);
    CHECK(Near("press", 8.0) && s_fault == 0);
    printf("analog inputs ok\n");
}

static void Digital(void)
{
    IO_ChannelConfig_t list[IO_COUNT] = { 0 };
    list[4] = Channel(IO_MODE_COUNTER, "water", 0, 0, 100, 2);
    list[5] = Channel(IO_MODE_STATE, "door", 0, 0, 1, 0);
    Apply(list);
    Ms(100);
    CHECK(Value("door").value.u32 == 0 && Value("water").value.u32 == 0);

    s_level[1] = 0; Ms(40); s_level[1] = 1; Ms(60);       /* shorter than the debounce */
    CHECK(Value("door").value.u32 == 0);
    s_level[1] = 0; Ms(60);
    CHECK(Value("door").value.u32 == 1);
    list[5].invert = 1; Apply(list);
    CHECK(Value("door").value.u32 == 0);

    for (int i = 0; i < 100; i++) Pulse(0);
    for (int i = 0; i < 50; i++) { s_level[0] = 0; Ms(10); s_level[0] = 1; Ms(10); }   /* bounce */
    CM_PointValue_t v = Value("water");
    CHECK(v.valid && v.type == CM_VALUE_FIXED && v.decimals == 2 && v.value.u32 == 100);   /* 1.00 */

    list[4].invert = 1; Apply(list);                      /* counts at the end of a pulse */
    s_level[0] = 0; Ms(30);
    CHECK(Value("water").value.u32 == 100);
    s_level[0] = 1; Ms(30);
    CHECK(Value("water").value.u32 == 101);

    list[4] = Channel(IO_MODE_COUNTER, "water", 0, 0, 1000, 3);
    Apply(list);
    CHECK(RESS_IO_SetCounter(4, 123456.789));
    CHECK(Value("water").value.u32 == 123456789U && s_eeprom[0] == 123456789U);
    char text[24];
    IO_FmtScaled(text, sizeof(text), 123456789U, 3); CHECK(strcmp(text, "123456.789") == 0);
    IO_FmtScaled(text, sizeof(text), 5U, 3);         CHECK(strcmp(text, "0.005") == 0);
    IO_FmtScaled(text, sizeof(text), 42U, 0);        CHECK(strcmp(text, "42") == 0);
    CHECK(!RESS_IO_SetCounter(5, 1.0) && !RESS_IO_SetCounter(0, 1.0));
    CHECK(!RESS_IO_SetCounter(4, -1.0) && !RESS_IO_SetCounter(4, 5.0e6) && !RESS_IO_SetCounter(4, NAN));
    printf("digital inputs ok\n");

    /* EEPROM copy every 5 minutes, and only after a change */
    int saves = s_saves;
    Ms(300001);
    CHECK(s_saves == saves);
    Pulse(0);
    Ms(300001);
    CHECK(s_saves == saves + 1 && s_eeprom[0] == 123456790U);
    Pulse(0);                                             /* not yet in the EEPROM */

    RESS_IO_Init(&s_i2c);                                 /* restart, battery fitted */
    Apply(list);
    CHECK(Value("water").value.u32 == 123456791U);
    memset(&fake_rtc, 0, sizeof(fake_rtc));               /* no battery */
    RESS_IO_Init(&s_i2c);
    Apply(list);
    CHECK(Value("water").value.u32 == 123456790U);
    printf("counters kept over restart ok\n");
}

int main(void)
{
    RESS_IO_Init(&s_i2c);
    CHECK(!RESS_IO_AnyEnabled());
    IO_Snapshot_t empty;
    RESS_IO_GetSnapshot(&empty);
    CHECK(empty.count == 0);
    Refused();
    Analog();
    Digital();
    return 0;
}
