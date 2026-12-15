#include "ress_sensors.h"
#include "ads1115.h"
#include "health.h"
#include "settings_store.h"
#include "ress_util.h"
#include <stdio.h>
#include <string.h>

/* Field voltage per ADC count: range +-4.096 V behind a 175k/75k divider. */
#define VOLTS_PER_COUNT     (4.096f / 32768.0f / 0.3f)
#define CONVERSION_MS       10U       /* 128 samples/s takes 7.8 ms */
#define AVERAGE_COUNT       8U
#define STALE_MS            5000U
#define ADC_RETRY_MS        10000U
#define LOOP_CHECK_MS       1000U
#define LOOP_MIN_MA         3.6f      /* below: broken wire or sensor off */
#define LOOP_MAX_MA         21.0f
#define DEBOUNCE_STATE_MS   50U
#define DEBOUNCE_COUNTER_MS 20U       /* up to 25 pulses per second */
#define COUNTER_SAVE_MS     300000UL  /* EEPROM copy of the counters */
#define BACKUP_MAGIC        0x52494F31UL

typedef struct
{
    int16_t raw[AVERAGE_COUNT];
    uint8_t next, used;
    uint32_t tick;              /* last good reading */
} Analog_t;

typedef struct
{
    volatile uint8_t active;    /* debounced pin state */
    uint8_t ms;                 /* how long the pin has differed */
} Digital_t;

static ADS1115_Handle_t s_adc;
static IO_ChannelConfig_t s_config[IO_COUNT], s_staging[IO_COUNT];
static uint32_t s_stage_revision;
static Analog_t s_analog[IO_AI_COUNT];
static uint8_t s_channel;
static bool s_converting, s_adc_ok;
static uint32_t s_started, s_next_try, s_last_loop_check;
static Digital_t s_digital[IO_DI_COUNT];
static volatile uint32_t s_pulses[IO_DI_COUNT];
static uint32_t s_saved[IO_DI_COUNT];
static uint32_t s_last_save;
static volatile bool s_ready;

/* ------------------------------------------------------------------------- */
/* Counters                                                                   */
/* ------------------------------------------------------------------------- */

/* The RTC backup registers stay powered by battery BT1 and do not wear, so
 * every pulse is kept there. Without the battery the EEPROM copy is used. */
static volatile uint32_t *Backup(uint8_t index) { return &RTC->BKP0R + index; }

static void BackupWrite(uint8_t di)
{
    uint32_t value = s_pulses[di];
    *Backup((uint8_t)(1U + 2U * di)) = value;
    *Backup((uint8_t)(2U + 2U * di)) = ~value;
}

static void RestoreCounters(void)
{
    uint32_t stored[IO_DI_COUNT] = { 0U };
    (void)Settings_LoadCounters(stored, IO_DI_COUNT);

    __HAL_RCC_PWR_CLK_ENABLE();
    PWR->CR |= PWR_CR_DBP;      /* allow writes to the backup registers */
    bool kept = *Backup(0U) == BACKUP_MAGIC;
    for (uint8_t i = 0U; i < IO_DI_COUNT; i++)
    {
        uint32_t value = *Backup((uint8_t)(1U + 2U * i));
        uint32_t check = *Backup((uint8_t)(2U + 2U * i));
        s_pulses[i] = (kept && check == ~value) ? value : stored[i];
        s_saved[i] = stored[i];
        BackupWrite(i);
    }
    *Backup(0U) = BACKUP_MAGIC;
}

static void SaveCounters(void)
{
    uint32_t current[IO_DI_COUNT];
    bool changed = false;
    for (uint8_t i = 0U; i < IO_DI_COUNT; i++)
    {
        current[i] = s_pulses[i];
        changed = changed || current[i] != s_saved[i];
    }
    if (changed && Settings_SaveCounters(current, IO_DI_COUNT))
    {
        memcpy(s_saved, current, sizeof(s_saved));
    }
}

/* ------------------------------------------------------------------------- */
/* Digital inputs                                                             */
/* ------------------------------------------------------------------------- */

static uint8_t ReadPin(uint8_t di)
{
    GPIO_PinState level = di == 0U ? HAL_GPIO_ReadPin(DI1_GPIO_Port, DI1_Pin)
                                   : HAL_GPIO_ReadPin(DI2_GPIO_Port, DI2_Pin);
    return level == GPIO_PIN_RESET ? 1U : 0U; /* the optocoupler pulls it low */
}

void RESS_IO_Tick1ms(void)
{
    if (!s_ready) return;
    for (uint8_t i = 0U; i < IO_DI_COUNT; i++)
    {
        const IO_ChannelConfig_t *c = &s_config[IO_AI_COUNT + i];
        Digital_t *d = &s_digital[i];
        uint8_t active = ReadPin(i);
        if (active == d->active)
        {
            d->ms = 0U;
            continue;
        }
        if (++d->ms < (c->mode == IO_MODE_COUNTER ? DEBOUNCE_COUNTER_MS : DEBOUNCE_STATE_MS))
        {
            continue;
        }
        d->ms = 0U;
        d->active = active;
        if (c->mode == IO_MODE_COUNTER && (active ^ c->invert) != 0U)
        {
            s_pulses[i]++;
            BackupWrite(i);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Analog inputs                                                              */
/* ------------------------------------------------------------------------- */

static void AdcFailed(void)
{
    s_converting = s_adc_ok = false;
    s_next_try = HAL_GetTick() + ADC_RETRY_MS;
    s_channel = 0U;
    memset(s_analog, 0, sizeof(s_analog));
    Health_Report(HC_ADS, 1U, "ADS1115 does not answer");
}

static void StartConversion(void)
{
    if (ADS1115_StartSingleConversion(&s_adc, (ADS1115_Channel_t)s_channel) != HAL_OK)
    {
        AdcFailed();
        return;
    }
    s_converting = true;
    s_started = HAL_GetTick();
}

/* Average voltage at the input terminal; false without a recent reading. */
static bool Volts(uint8_t channel, float *volts)
{
    const Analog_t *a = &s_analog[channel];
    if (a->used == 0U || HAL_GetTick() - a->tick > STALE_MS) return false;
    int32_t sum = 0;
    for (uint8_t i = 0U; i < a->used; i++) sum += a->raw[i];
    float v = (float)sum / (float)a->used * VOLTS_PER_COUNT;
    *volts = v > 0.0f ? v : 0.0f;
    return true;
}

/* A 4-20 mA input outside its range is not reported, but is an error. */
static void CheckLoops(void)
{
    bool fault = false;
    for (uint8_t i = 0U; i < IO_AI_COUNT; i++)
    {
        float v;
        if (s_config[i].mode != IO_MODE_CURRENT || !Volts(i, &v)) continue;
        float ma = v / s_config[i].param * 1000.0f;
        fault = fault || ma < LOOP_MIN_MA || ma > LOOP_MAX_MA;
    }
    if (fault) Health_Report(HC_ADS, 4U, "4-20 mA input out of range");
    else Health_Ok(HC_ADS);
}

static void ProcessAdc(void)
{
    uint32_t now = HAL_GetTick();
    if (!s_converting)
    {
        if ((int32_t)(now - s_next_try) >= 0) StartConversion();
        return;
    }
    if (now - s_started < CONVERSION_MS) return;

    int16_t raw = 0;
    if (ADS1115_ReadRaw(&s_adc, &raw) != HAL_OK)
    {
        AdcFailed();
        return;
    }
    Analog_t *a = &s_analog[s_channel];
    a->raw[a->next] = raw;
    a->next = (uint8_t)((a->next + 1U) % AVERAGE_COUNT);
    if (a->used < AVERAGE_COUNT) a->used++;
    a->tick = now;
    s_adc_ok = true;

    s_channel = (uint8_t)((s_channel + 1U) % IO_AI_COUNT);
    if (s_channel == 0U && now - s_last_loop_check >= LOOP_CHECK_MS)
    {
        s_last_loop_check = now;
        CheckLoops();
    }
    StartConversion();
}

/* ------------------------------------------------------------------------- */
/* Setup                                                                      */
/* ------------------------------------------------------------------------- */

/* False for NaN and infinity too. */
static bool InRange(float v, float low, float high) { return v >= low && v <= high; }

static bool Usable(uint8_t channel, const IO_ChannelConfig_t *c)
{
    if (c->mode == IO_MODE_OFF) return true;
    if (c->mode > 2U || c->invert > 1U || c->key[0] == '\0' ||
        memchr(c->key, '\0', sizeof(c->key)) == NULL) return false;
    if (channel < IO_AI_COUNT)
    {
        return c->decimals <= 4U && InRange(c->low, -1.0e9f, 1.0e9f) &&
               InRange(c->high, -1.0e9f, 1.0e9f) &&
               (c->mode != IO_MODE_CURRENT || InRange(c->param, 10.0f, 1000.0f));
    }
    return c->mode != IO_MODE_COUNTER ||
           (c->decimals <= 3U && InRange(c->param, 0.001f, 1.0e6f));
}

void RESS_IO_Init(I2C_HandleTypeDef *hi2c)
{
    s_ready = false;
    memset(s_config, 0, sizeof(s_config));
    memset(s_analog, 0, sizeof(s_analog));
    ADS1115_Init(&s_adc, hi2c, ADS1115_ADDR, ADS1115_PGA_4096MV);
    s_converting = s_adc_ok = false;
    s_channel = 0U;
    s_next_try = s_last_loop_check = s_last_save = HAL_GetTick();
    RestoreCounters();
    for (uint8_t i = 0U; i < IO_DI_COUNT; i++)
    {
        s_digital[i].active = ReadPin(i);
        s_digital[i].ms = 0U;
    }
    s_ready = true;
}

void RESS_IO_Process(void)
{
    ProcessAdc();
    uint32_t now = HAL_GetTick();
    if (now - s_last_save >= COUNTER_SAVE_MS)
    {
        s_last_save = now;
        SaveCounters();
    }
}

void RESS_IO_StageBegin(uint32_t revision)
{
    memset(s_staging, 0, sizeof(s_staging));
    s_stage_revision = revision;
}

bool RESS_IO_Stage(uint32_t revision, uint8_t channel, const IO_ChannelConfig_t *config)
{
    if (revision != s_stage_revision || channel >= IO_COUNT || config == NULL ||
        !Usable(channel, config)) return false;
    s_staging[channel] = *config;
    return true;
}

static bool AnyEnabled(const IO_ChannelConfig_t *config)
{
    for (uint8_t i = 0U; i < IO_COUNT; i++)
    {
        if (config[i].mode != IO_MODE_OFF) return true;
    }
    return false;
}

bool RESS_IO_StageAnyEnabled(void) { return AnyEnabled(s_staging); }
bool RESS_IO_AnyEnabled(void) { return AnyEnabled(s_config); }
const IO_ChannelConfig_t *RESS_IO_GetConfig(void) { return s_config; }

void RESS_IO_Commit(void)
{
    memcpy(s_config, s_staging, sizeof(s_config));
}

bool RESS_IO_Load(const IO_ChannelConfig_t *config)
{
    for (uint8_t i = 0U; i < IO_COUNT; i++)
    {
        if (!Usable(i, &config[i])) return false;
    }
    memcpy(s_config, config, sizeof(s_config));
    return true;
}

/* ------------------------------------------------------------------------- */
/* Values                                                                     */
/* ------------------------------------------------------------------------- */

static void ReadChannel(uint8_t channel, CM_PointValue_t *value)
{
    static const double p10[] = { 1.0, 10.0, 100.0, 1000.0 };
    const IO_ChannelConfig_t *c = &s_config[channel];

    if (channel < IO_AI_COUNT)
    {
        float v;
        value->decimals = c->decimals;
        value->type = CM_VALUE_FLOAT;
        if (!Volts(channel, &v)) return;
        float part = v / 10.0f;
        if (c->mode == IO_MODE_CURRENT)
        {
            float ma = v / c->param * 1000.0f;
            if (ma < LOOP_MIN_MA || ma > LOOP_MAX_MA) return;
            part = (ma - 4.0f) / 16.0f;
        }
        value->value.real = c->low + part * (c->high - c->low);
        value->valid = true;
        return;
    }

    uint8_t di = (uint8_t)(channel - IO_AI_COUNT);
    if (c->mode == IO_MODE_STATE)
    {
        value->decimals = 0U;
        value->type = CM_VALUE_U32;
        value->value.u32 = (uint32_t)(s_digital[di].active ^ c->invert);
        value->valid = true;
        return;
    }
    /* Counter: a whole number of 10^-decimals units, so no digit is lost. */
    value->decimals = c->decimals;
    value->type = CM_VALUE_FIXED;
    double scaled = (double)s_pulses[di] / (double)c->param * p10[c->decimals] + 0.5;
    if (scaled >= 4294967295.0) return;
    value->value.u32 = (uint32_t)scaled;
    value->valid = true;
}

void RESS_IO_GetSnapshot(IO_Snapshot_t *out)
{
    memset(out, 0, sizeof(*out));
    for (uint8_t i = 0U; i < IO_COUNT; i++)
    {
        if (s_config[i].mode == IO_MODE_OFF) continue;
        CM_SnapshotPoint_t *p = &out->points[out->count++];
        memcpy(p->key, s_config[i].key, sizeof(p->key));
        ReadChannel(i, &p->value);
    }
}

bool RESS_IO_SetCounter(uint8_t channel, double total)
{
    if (channel < IO_AI_COUNT || channel >= IO_COUNT ||
        s_config[channel].mode != IO_MODE_COUNTER || !(total >= 0.0)) return false;
    double pulses = total * (double)s_config[channel].param + 0.5;
    if (!(pulses < 4294967295.0)) return false;

    uint8_t di = (uint8_t)(channel - IO_AI_COUNT);
    __disable_irq();            /* the tick writes the same registers */
    s_pulses[di] = (uint32_t)pulses;
    BackupWrite(di);
    __enable_irq();
    SaveCounters();
    return true;
}

void RESS_IO_Print(void)
{
    char volts[24], text[32];
    printf("\r\nINPUTS (ADS1115 %s):\r\n", s_adc_ok ? "OK" : "not answering");
    for (uint8_t i = 0U; i < IO_AI_COUNT; i++)
    {
        const IO_ChannelConfig_t *c = &s_config[i];
        float v;
        if (Volts(i, &v)) RESS_FmtFixed(volts, sizeof(volts), v, 3U);
        else snprintf(volts, sizeof(volts), "-");
        printf("  ai%u AIN%u : %s V", (unsigned)(i + 1U), (unsigned)i, volts);
        if (c->mode == IO_MODE_OFF)
        {
            printf(", off\r\n");
            continue;
        }
        CM_PointValue_t value = { 0 };
        ReadChannel(i, &value);
        if (value.valid) RESS_FmtFixed(text, sizeof(text), value.value.real, value.decimals);
        else snprintf(text, sizeof(text), "no value");
        printf(", %s, %s = %s\r\n", c->mode == IO_MODE_CURRENT ? "4-20 mA" : "0-10 V", c->key,
               text);
    }
    for (uint8_t i = 0U; i < IO_DI_COUNT; i++)
    {
        uint8_t channel = (uint8_t)(IO_AI_COUNT + i);
        const IO_ChannelConfig_t *c = &s_config[channel];
        printf("  di%u      : pin %s", (unsigned)(i + 1U),
               s_digital[i].active ? "active" : "not active");
        if (c->mode == IO_MODE_OFF)
        {
            printf(", off\r\n");
            continue;
        }
        CM_PointValue_t value = { 0 };
        ReadChannel(channel, &value);
        if (c->mode == IO_MODE_STATE)
        {
            printf(", %s = %lu\r\n", c->key, (unsigned long)value.value.u32);
            continue;
        }
        if (value.valid) IO_FmtScaled(text, sizeof(text), value.value.u32, value.decimals);
        else snprintf(text, sizeof(text), "too large");
        printf(", counter %lu pulse(s), %s = %s\r\n", (unsigned long)s_pulses[i], c->key, text);
    }
}
