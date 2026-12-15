#include "configurable_modbus.h"
#include "ress_config.h"
#include "modbus_core.h"
#include "iwdg.h"
#include "ress_util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    uint8_t function_code;
    uint16_t start;
    uint8_t count;
} CM_ReadPlan_t;

typedef struct
{
    ModbusDevice_t bus_device;
    uint16_t first_plan;
    uint8_t plan_count;
    bool registered;
} CM_RuntimeDevice_t;

typedef struct
{
    uint32_t revision;
    uint16_t point_count;                 /* points reserved so far */
    bool device_received[CM_MAX_DEVICES];
    bool point_received[CM_MAX_POINTS];
    CM_DeviceConfig_t devices[CM_MAX_DEVICES];
    CM_PointConfig_t points[CM_MAX_POINTS];
} CM_Staging_t;

/* The active setup: device headers plus one pool of points, values and read
 * plans. A device owns points[first_point .. first_point + point_count). */
static CM_DeviceConfig_t s_config[CM_MAX_DEVICES];
static CM_PointConfig_t s_points[CM_MAX_POINTS];
static CM_PointValue_t s_values[CM_MAX_POINTS];
static CM_ReadPlan_t s_plans[CM_MAX_POINTS];   /* at most one per point */
static uint16_t s_point_count;
static CM_RuntimeDevice_t s_runtime[CM_MAX_DEVICES];
static CM_Staging_t s_staging;
static uint32_t s_revision;
static bool s_stage_active;
static uint32_t s_stage_tick;

/* A transfer that stops half way must not keep polling paused. */
#define CM_STAGE_IDLE_MS 3000UL

_Static_assert((int)CM_DATA_U16 == (int)MBC_T_U16 && (int)CM_DATA_ASCII == (int)MBC_T_ASCII &&
               (int)CM_DATA_U32_BADC == (int)MBC_T_U32_BADC && (int)CM_DATA_FLOAT_DCBA == (int)MBC_T_F32_DCBA &&
               (int)CM_DATA_U8_HI == (int)MBC_T_U8_HI && (int)CM_DATA_U64 == (int)MBC_T_U64 &&
               (int)CM_DATA_BIT == (int)MBC_T_BIT && (int)CM_DATA_COUNT == (int)MBC_T_COUNT,
               "CM_DataType_t and MbCoreType_t must stay identical");

static bool PollConfiguredDevice(const ModbusDevice_t *dev);

static bool KeyValid(const char *key)
{
    if (key == NULL || key[0] < 'a' || key[0] > 'z') return false;
    size_t n = strlen(key);
    if (n == 0U || n >= CM_KEY_LENGTH) return false;
    for (size_t i = 1U; i < n; i++)
    {
        char c = key[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

static uint8_t NaturalRegisterCount(CM_DataType_t type)
{
    return MbCore_TypeRegisters((uint8_t)type);
}

static bool IsDerived(const CM_PointConfig_t *p)
{
    return p->transform == CM_TRANSFORM_MULTIPLY ||
           p->transform == CM_TRANSFORM_ADD ||
           p->transform == CM_TRANSFORM_AVERAGE3;
}

static void SetReason(char *reason, uint16_t cap, const char *text)
{
    if (reason != NULL && cap > 0U) snprintf(reason, cap, "%s", text);
}

static bool ValidateDevice(const CM_DeviceConfig_t *d, const CM_PointConfig_t *points,
                           char *reason, uint16_t cap)
{
    if (!d->enabled) return true;
    if (!KeyValid(d->device_key)) { SetReason(reason, cap, "invalid device key"); return false; }
    if (d->slave_id == 0U || d->slave_id > 247U) { SetReason(reason, cap, "slave id must be 1..247"); return false; }
    if (d->channel >= MB_CHANNELS) { SetReason(reason, cap, "channel must be 1..3"); return false; }
    if (d->baud_rate < 1200U || d->baud_rate > 115200U) { SetReason(reason, cap, "unsupported baud rate"); return false; }
    if (d->format > MB_FMT_8E1) { SetReason(reason, cap, "invalid serial format"); return false; }
    if (d->poll_interval_ms < 100U) { SetReason(reason, cap, "poll interval below 100 ms"); return false; }
    if (d->point_count == 0U || d->point_count > CM_MAX_DEVICE_POINTS) { SetReason(reason, cap, "invalid point count"); return false; }

    uint8_t enabled_points = 0U;
    for (uint8_t i = 0U; i < d->point_count; i++)
    {
        const CM_PointConfig_t *p = &points[i];
        if (!p->enabled) continue;
        enabled_points++;
        if (p->publish && !KeyValid(p->key)) { SetReason(reason, cap, "invalid point key"); return false; }
        if (p->decimals > 6U) { SetReason(reason, cap, "decimals must be 0..6"); return false; }
        if (p->transform > CM_TRANSFORM_LARKIN_SIGNED || p->data_type >= CM_DATA_COUNT)
        {
            SetReason(reason, cap, "invalid point type/transform"); return false;
        }
        if (p->data_type == CM_DATA_BIT && (p->transform_parameter < 0 || p->transform_parameter > 15))
        {
            SetReason(reason, cap, "bit index must be 0..15"); return false;
        }
        if (IsDerived(p))
        {
            if (p->source_a < 0 || p->source_b < 0 || p->source_a >= d->point_count ||
                p->source_b >= d->point_count ||
                (p->transform == CM_TRANSFORM_AVERAGE3 &&
                 (p->source_c < 0 || p->source_c >= d->point_count)))
            {
                SetReason(reason, cap, "invalid derived-point source"); return false;
            }
        }
        else
        {
            if (p->function_code != MB_FC_READ_HOLDING && p->function_code != MB_FC_READ_INPUT)
            {
                SetReason(reason, cap, "only function 03/04 allowed"); return false;
            }
            uint8_t natural = NaturalRegisterCount(p->data_type);
            if (p->register_count == 0U || p->register_count > CM_MAX_READ_REGS ||
                (natural != 0U && p->register_count != natural) ||
                ((uint32_t)p->address + p->register_count > 65536UL))
            {
                SetReason(reason, cap, "invalid register count/address"); return false;
            }
        }
        if (p->publish)
        {
            for (uint8_t j = 0U; j < i; j++)
            {
                if (points[j].enabled && points[j].publish &&
                    strcmp(p->key, points[j].key) == 0)
                {
                    SetReason(reason, cap, "duplicate point key"); return false;
                }
            }
        }
    }
    if (enabled_points == 0U) { SetReason(reason, cap, "device has no enabled points"); return false; }
    return true;
}

static void AddRange(CM_RuntimeDevice_t *r, uint8_t fc, uint16_t start, uint16_t end)
{
    if (end <= start || (uint16_t)(end - start) > (uint16_t)CM_MAX_READ_REGS) return;
    CM_ReadPlan_t *plans = &s_plans[r->first_plan];

    for (uint8_t i = 0U; i < r->plan_count; i++)
    {
        CM_ReadPlan_t *q = &plans[i];
        uint16_t q_end = (uint16_t)(q->start + q->count);
        if (q->function_code != fc || end < q->start || start > q_end) continue;
        uint16_t merged_start = start < q->start ? start : q->start;
        uint16_t merged_end = end > q_end ? end : q_end;
        if ((uint16_t)(merged_end - merged_start) <= (uint16_t)CM_MAX_READ_REGS)
        {
            q->start = merged_start;
            q->count = (uint8_t)(merged_end - merged_start);
            return;
        }
    }

    if ((uint32_t)r->first_plan + r->plan_count >= CM_MAX_POINTS) return;
    CM_ReadPlan_t *q = &plans[r->plan_count++];
    q->function_code = fc;
    q->start = start;
    q->count = (uint8_t)(end - start);
}

static void CompilePlans(uint8_t slot, uint16_t first_plan)
{
    CM_RuntimeDevice_t *r = &s_runtime[slot];
    const CM_DeviceConfig_t *d = &s_config[slot];
    r->first_plan = first_plan;
    r->plan_count = 0U;
    if (!d->enabled) return;

    for (uint8_t i = 0U; i < d->point_count; i++)
    {
        const CM_PointConfig_t *p = &s_points[d->first_point + i];
        if (!p->enabled || IsDerived(p)) continue;
        uint16_t start = p->address;
        uint16_t end = (uint16_t)(p->address + p->register_count);
        if ((p->transform == CM_TRANSFORM_LARKIN_UNSIGNED ||
             p->transform == CM_TRANSFORM_LARKIN_SIGNED) && p->auxiliary_address < start)
        {
            start = p->auxiliary_address;
        }
        if ((p->transform == CM_TRANSFORM_LARKIN_UNSIGNED ||
             p->transform == CM_TRANSFORM_LARKIN_SIGNED) &&
            (uint16_t)(p->auxiliary_address + 1U) > end)
        {
            end = (uint16_t)(p->auxiliary_address + 1U);
        }
        AddRange(r, p->function_code, start, end);
    }

    /* A second merge pass joins ranges that became adjacent after insertion. */
    CM_ReadPlan_t *plans = &s_plans[r->first_plan];
    bool changed;
    do
    {
        changed = false;
        for (uint8_t i = 0U; i < r->plan_count && !changed; i++)
        {
            for (uint8_t j = (uint8_t)(i + 1U); j < r->plan_count; j++)
            {
                CM_ReadPlan_t *a = &plans[i], *b = &plans[j];
                uint16_t ae = (uint16_t)(a->start + a->count);
                uint16_t be = (uint16_t)(b->start + b->count);
                uint16_t lo = a->start < b->start ? a->start : b->start;
                uint16_t hi = ae > be ? ae : be;
                if (a->function_code == b->function_code && b->start <= ae && a->start <= be &&
                    (uint16_t)(hi - lo) <= (uint16_t)CM_MAX_READ_REGS)
                {
                    a->start = lo; a->count = (uint8_t)(hi - lo);
                    plans[j] = plans[--r->plan_count];
                    changed = true;
                    break;
                }
            }
        }
    } while (changed);
}

static bool NumericValue(const CM_PointValue_t *v, float *out)
{
    if (!v->valid || out == NULL) return false;
    switch (v->type)
    {
    case CM_VALUE_U32:   *out = (float)v->value.u32; return true;
    case CM_VALUE_I32:   *out = (float)v->value.i32; return true;
    case CM_VALUE_FLOAT: *out = v->value.real; return true;
    default: return false;
    }
}

static float Pow10Small(uint8_t e)
{
    static const float table[] = { 1.0f, 10.0f, 100.0f, 1000.0f, 10000.0f, 100000.0f, 1000000.0f };
    return e < (sizeof(table) / sizeof(table[0])) ? table[e] : 1.0f;
}

static bool DecodePoint(const CM_PointConfig_t *p, const CM_ReadPlan_t *plan,
                        const uint8_t *raw, CM_PointValue_t *out)
{
    uint16_t plan_end = (uint16_t)(plan->start + plan->count);
    if (p->function_code != plan->function_code || p->address < plan->start ||
        (uint32_t)p->address + p->register_count > plan_end) return false;
    uint16_t off = (uint16_t)(p->address - plan->start);
    memset(out, 0, sizeof(*out));
    out->decimals = p->decimals;

    if (p->data_type == CM_DATA_ASCII)
    {
        size_t n = (size_t)p->register_count * 2U;
        if (n >= CM_TEXT_LENGTH) n = CM_TEXT_LENGTH - 1U;
        memcpy(out->value.text, &raw[2U * off], n);
        while (n > 0U && (out->value.text[n - 1U] == '\0' || out->value.text[n - 1U] == ' ' ||
                          (uint8_t)out->value.text[n - 1U] == 0xFFU)) n--;
        out->value.text[n] = '\0';
        for (size_t i = 0U; i < n; i++)
        {
            if (out->value.text[i] == ',' || out->value.text[i] == '*' || out->value.text[i] == '$')
                out->value.text[i] = '_';
        }
        out->type = CM_VALUE_TEXT;
        out->valid = n > 0U;
        return out->valid;
    }

    MbCoreNumber_t num;
    if (!MbCore_Decode((uint8_t)p->data_type, &raw[2U * off], (uint8_t)p->transform_parameter, &num))
    {
        return false;
    }
    float numeric = num.f;

    if (p->transform == CM_TRANSFORM_GOODWE_STATUS || p->transform == CM_TRANSFORM_GOODWE_GRID)
    {
        const char *text;
        if (p->transform == CM_TRANSFORM_GOODWE_GRID)
            text = ((uint16_t)numeric == 1U) ? "connected" : "disconnected";
        else if ((uint16_t)numeric == 0U) text = "standby";
        else if ((uint16_t)numeric == 1U) text = "on_grid";
        else if ((uint16_t)numeric == 2U) text = "fault";
        else text = "unknown";
        snprintf(out->value.text, sizeof(out->value.text), "%s", text);
        out->type = CM_VALUE_TEXT;
        out->valid = true;
        return true;
    }

    if (p->transform == CM_TRANSFORM_LARKIN_UNSIGNED || p->transform == CM_TRANSFORM_LARKIN_SIGNED)
    {
        if (p->auxiliary_address < plan->start || p->auxiliary_address >= plan_end) return false;
        uint16_t aux = Modbus_U16(raw, (uint16_t)(p->auxiliary_address - plan->start));
        uint8_t exp = (uint8_t)((aux >> (p->transform == CM_TRANSFORM_LARKIN_UNSIGNED ?
                              (uint8_t)p->transform_parameter : 8U)) & 0xFFU);
        if (exp > 6U) return false;
        int16_t signed_raw = (int16_t)Modbus_U16(raw, off);
        uint16_t magnitude = (uint16_t)(signed_raw < 0 ? -signed_raw : signed_raw);
        numeric = ((float)magnitude / 10000.0f) * Pow10Small(exp);
        if (p->transform == CM_TRANSFORM_LARKIN_SIGNED)
        {
            uint8_t sign_bits = (uint8_t)(aux & 0xFFU);
            if (((sign_bits >> (uint8_t)p->transform_parameter) & 1U) == 0U) numeric = -numeric;
        }
    }
    else
    {
        /* Keep unscaled integer registers exact.  Converting a U32 counter to
         * float first loses integer precision above 16,777,216. */
        if (p->scale == 1.0f && p->offset == 0.0f && p->decimals == 0U)
        {
            if (num.kind == MBC_NUM_U32)
            {
                out->type = CM_VALUE_U32;
                out->value.u32 = num.u;
                out->valid = true;
                return true;
            }
            if (num.kind == MBC_NUM_I32)
            {
                out->type = CM_VALUE_I32;
                out->value.i32 = num.i;
                out->valid = true;
                return true;
            }
        }
        numeric = numeric * p->scale + p->offset;
    }

    if (!isfinite(numeric)) return false;
    out->type = CM_VALUE_FLOAT;
    out->value.real = numeric;
    out->valid = true;
    return true;
}

static void DecodeDerived(uint8_t slot)
{
    const CM_DeviceConfig_t *d = &s_config[slot];
    const CM_PointConfig_t *points = &s_points[d->first_point];
    CM_PointValue_t *values = &s_values[d->first_point];
    for (uint8_t i = 0U; i < d->point_count; i++)
    {
        const CM_PointConfig_t *p = &points[i];
        if (!p->enabled || !IsDerived(p)) continue;
        float a, b, c = 0.0f;
        if (!NumericValue(&values[(uint8_t)p->source_a], &a) ||
            !NumericValue(&values[(uint8_t)p->source_b], &b)) continue;
        if (p->transform == CM_TRANSFORM_AVERAGE3 &&
            !NumericValue(&values[(uint8_t)p->source_c], &c)) continue;
        float value = p->transform == CM_TRANSFORM_MULTIPLY ? a * b :
                      p->transform == CM_TRANSFORM_ADD ? a + b : (a + b + c) / 3.0f;
        if (!isfinite(value)) continue;
        values[i].valid = true;
        values[i].type = CM_VALUE_FLOAT;
        values[i].decimals = p->decimals;
        values[i].value.real = value * p->scale + p->offset;
    }
}

static int SlotFromBus(const ModbusDevice_t *dev)
{
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++)
        if (&s_runtime[i].bus_device == dev) return (int)i;
    return -1;
}

static bool PollConfiguredDevice(const ModbusDevice_t *dev)
{
    int slot = SlotFromBus(dev);
    if (slot < 0) return false;
    const CM_DeviceConfig_t *d = &s_config[slot];
    const CM_RuntimeDevice_t *r = &s_runtime[slot];
    CM_PointValue_t *values = &s_values[d->first_point];
    memset(values, 0, (size_t)d->point_count * sizeof(*values));
    bool any = false;
    uint8_t raw[2U * CM_MAX_READ_REGS];

    for (uint8_t i = 0U; i < r->plan_count; i++)
    {
        const CM_ReadPlan_t *plan = &s_plans[r->first_plan + i];
        uint8_t exc = 0U;
        ModbusStatus_t st = Modbus_ReadRegisters(dev->slave_id, plan->function_code,
                                                  plan->start, plan->count, raw, &exc);
        if (st != MB_OK)
        {
            RESS_LOG("CM", "%s FC%02u %u+%u failed: %s", d->device_key,
                     (unsigned)plan->function_code, (unsigned)plan->start,
                     (unsigned)plan->count, Modbus_StatusStr(st));
            if (st == MB_ERR_TIMEOUT || st == MB_ERR_UART) break;
            continue;
        }
        any = true;
        for (uint8_t p = 0U; p < d->point_count; p++)
        {
            const CM_PointConfig_t *cfg = &s_points[d->first_point + p];
            if (cfg->enabled && !IsDerived(cfg) && !values[p].valid)
                (void)DecodePoint(cfg, plan, raw, &values[p]);
        }
    }
    DecodeDerived((uint8_t)slot);
    return any;
}

void CM_Init(void)
{
    memset(s_runtime, 0, sizeof(s_runtime));
    memset(s_config, 0, sizeof(s_config));
    memset(&s_staging, 0, sizeof(s_staging));
    s_point_count = 0U;
    s_revision = 0U;
    s_stage_active = false;
    RESS_LOG("CM", "runtime Modbus ready: %u device slots, %u points in total",
             (unsigned)CM_MAX_DEVICES, (unsigned)CM_MAX_POINTS);
}

static bool s_allow_no_devices;

void CM_AllowNoDevices(bool allow) { s_allow_no_devices = allow; }

bool CM_StageBegin(uint32_t revision)
{
    memset(&s_staging, 0, sizeof(s_staging));
    s_staging.revision = revision;
    s_stage_active = true;
    s_stage_tick = HAL_GetTick();
    return true;
}

bool CM_ConfigBusy(void)
{
    return s_stage_active && HAL_GetTick() - s_stage_tick < CM_STAGE_IDLE_MS;
}

bool CM_StageDevice(uint32_t revision, uint8_t slot, const CM_DeviceConfig_t *device)
{
    if (!s_stage_active || revision != s_staging.revision || slot >= CM_MAX_DEVICES ||
        device == NULL || s_staging.device_received[slot] ||
        device->point_count > CM_MAX_DEVICE_POINTS ||
        (uint32_t)s_staging.point_count + device->point_count > CM_MAX_POINTS) return false;
    s_staging.devices[slot] = *device;
    s_staging.devices[slot].first_point = s_staging.point_count;
    s_staging.point_count = (uint16_t)(s_staging.point_count + device->point_count);
    s_staging.device_received[slot] = true;
    s_stage_tick = HAL_GetTick();
    return true;
}

bool CM_StagePoint(uint32_t revision, uint8_t slot, uint8_t index,
                   const CM_PointConfig_t *point)
{
    if (!s_stage_active || revision != s_staging.revision || slot >= CM_MAX_DEVICES ||
        point == NULL || !s_staging.device_received[slot] ||
        index >= s_staging.devices[slot].point_count) return false;
    uint16_t at = (uint16_t)(s_staging.devices[slot].first_point + index);
    s_staging.points[at] = *point;
    s_staging.point_received[at] = true;
    s_stage_tick = HAL_GetTick();
    return true;
}

CM_DeviceConfig_t *CM_StageDevices(void) { return s_staging.devices; }
CM_PointConfig_t *CM_StagePoints(void) { return s_staging.points; }

bool CM_StageLoaded(uint16_t point_count)
{
    if (!s_stage_active || point_count > CM_MAX_POINTS) return false;
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++)
    {
        const CM_DeviceConfig_t *d = &s_staging.devices[i];
        if (d->point_count > CM_MAX_DEVICE_POINTS ||
            (uint32_t)d->first_point + d->point_count > point_count) return false;
        s_staging.device_received[i] = true;
    }
    for (uint16_t p = 0U; p < point_count; p++) s_staging.point_received[p] = true;
    s_staging.point_count = point_count;
    return true;
}

const CM_DeviceConfig_t *CM_GetDevices(void) { return s_config; }

const CM_PointConfig_t *CM_GetPoints(uint16_t *count)
{
    if (count != NULL) *count = s_point_count;
    return s_points;
}

bool CM_StageCommit(uint32_t revision, char *reason, uint16_t reason_size)
{
    if (!s_stage_active || revision != s_staging.revision)
    {
        SetReason(reason, reason_size, "no matching staging revision"); return false;
    }
    uint8_t enabled = 0U;
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++)
    {
        const CM_DeviceConfig_t *d = &s_staging.devices[i];
        if (!s_staging.device_received[i])
        {
            SetReason(reason, reason_size, "missing device slot"); return false;
        }
        for (uint8_t p = 0U; p < d->point_count; p++)
        {
            if (!s_staging.point_received[d->first_point + p])
            {
                SetReason(reason, reason_size, "incomplete point table"); return false;
            }
        }
        if (!ValidateDevice(d, &s_staging.points[d->first_point], reason, reason_size)) return false;
        if (d->enabled) enabled++;
    }
    if (enabled == 0U && !s_allow_no_devices) { SetReason(reason, reason_size, "enable at least one device"); return false; }
    for (uint8_t a = 0U; a < CM_MAX_DEVICES; a++)
    {
        for (uint8_t b = (uint8_t)(a + 1U); b < CM_MAX_DEVICES; b++)
        {
            if (s_staging.devices[a].enabled && s_staging.devices[b].enabled &&
                strcmp(s_staging.devices[a].device_key, s_staging.devices[b].device_key) == 0)
            {
                SetReason(reason, reason_size, "device keys must be unique"); return false;
            }
        }
    }

    memcpy(s_config, s_staging.devices, sizeof(s_config));
    memcpy(s_points, s_staging.points, sizeof(s_points));
    s_point_count = s_staging.point_count;
    memset(s_values, 0, sizeof(s_values));

    static const char *const names[CM_MAX_DEVICES] = {
        "DEVICE1", "DEVICE2", "DEVICE3", "DEVICE4", "DEVICE5", "DEVICE6", "DEVICE7", "DEVICE8",
        "DEVICE9", "DEVICE10", "DEVICE11", "DEVICE12", "DEVICE13", "DEVICE14", "DEVICE15",
        "DEVICE16" };
    uint16_t plan = 0U;
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++)
    {
        CM_RuntimeDevice_t *r = &s_runtime[i];
        const CM_DeviceConfig_t *d = &s_config[i];
        CompilePlans(i, plan);
        plan = (uint16_t)(plan + r->plan_count);
        if (!r->registered)
        {
            if (!d->enabled) continue; /* never used: nothing to poll */
            memset(&r->bus_device, 0, sizeof(r->bus_device));
            r->bus_device.name = names[i];
            r->bus_device.poll = PollConfiguredDevice;
            r->bus_device.channel = d->channel;
            if (!Modbus_RegisterDevice(&r->bus_device))
            {
                SetReason(reason, reason_size, "Modbus device table full"); return false;
            }
            r->registered = true;
        }
        r->bus_device.slave_id = d->slave_id;
        r->bus_device.channel = d->channel;
        r->bus_device.baud_rate = d->baud_rate;
        r->bus_device.dev_type = DEVICE_TYPE_POWER_METER;
        r->bus_device.format = d->format;
        r->bus_device.poll_interval_ms = d->poll_interval_ms;
        r->bus_device.offline_retry_ms = d->offline_retry_ms;
        r->bus_device.enabled = d->enabled;
        r->bus_device.has_polled = false;
        r->bus_device.is_online = false;
        r->bus_device.fail_streak = 0U;
    }
    s_revision = revision;
    s_stage_active = false;
    SetReason(reason, reason_size, "OK");
    RESS_LOG("CM", "configuration revision %lu active (%u device%s, %u points)",
             (unsigned long)s_revision, (unsigned)enabled, enabled == 1U ? "" : "s",
             (unsigned)s_point_count);
    return true;
}

uint32_t CM_GetRevision(void) { return s_revision; }

uint8_t CM_GetEnabledDeviceCount(void)
{
    uint8_t n = 0U;
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++) if (s_config[i].enabled) n++;
    return n;
}

bool CM_GetSnapshot(CM_Snapshot_t *out)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    out->revision = s_revision;
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++)
    {
        const CM_DeviceConfig_t *c = &s_config[i];
        CM_DeviceSnapshot_t *d = &out->devices[i];
        if (!c->enabled) continue;
        out->device_count++;
        d->enabled = true;
        d->online = s_runtime[i].bus_device.is_online;
        snprintf(d->device_key, sizeof(d->device_key), "%s", c->device_key);
        d->first_point = out->point_count;

        for (uint8_t p = 0U; p < c->point_count && out->point_count < CM_MAX_POINTS; p++)
        {
            const CM_PointConfig_t *cfg = &s_points[c->first_point + p];
            if (!cfg->enabled || !cfg->publish) continue;
            CM_SnapshotPoint_t *q = &out->points[out->point_count++];
            d->point_count++;
            memcpy(q->key, cfg->key, sizeof(q->key));
            q->value = s_values[c->first_point + p];
            q->value.decimals = cfg->decimals;
            if (!d->online) q->value.valid = false;
        }
    }
    return out->device_count > 0U;
}

bool CM_GetDeviceView(uint8_t slot, CM_DeviceView_t *view)
{
    if (view == NULL || slot >= CM_MAX_DEVICES || !s_config[slot].enabled) return false;
    const CM_DeviceConfig_t *d = &s_config[slot];
    view->device_key = d->device_key;
    view->online = s_runtime[slot].bus_device.is_online;
    view->point_count = d->point_count;
    view->points = &s_points[d->first_point];
    view->values = &s_values[d->first_point];
    return true;
}

bool CM_GetDeviceOnline(uint8_t slot)
{
    return slot < CM_MAX_DEVICES && s_config[slot].enabled &&
           s_runtime[slot].bus_device.is_online;
}

void CM_PrintStatus(void)
{
    RESS_LOG("CM", "revision=%lu enabled=%u points=%u of %u", (unsigned long)s_revision,
             (unsigned)CM_GetEnabledDeviceCount(), (unsigned)s_point_count,
             (unsigned)CM_MAX_POINTS);
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++)
    {
        const CM_DeviceConfig_t *d = &s_config[i];
        if (!d->enabled) continue;
        HAL_IWDG_Refresh(&hiwdg);
        RESS_LOG("CM", "D%u key=%s online=%u port=%u slave=%u baud=%lu points=%u reads=%u",
                 (unsigned)(i + 1U), d->device_key,
                 (unsigned)s_runtime[i].bus_device.is_online, (unsigned)(d->channel + 1U),
                 (unsigned)d->slave_id, (unsigned long)d->baud_rate, (unsigned)d->point_count,
                 (unsigned)s_runtime[i].plan_count);
    }
}

/* ---- Inverter remote control (GoodWe GW10KT-DT register map) ---- */
#define GW_REG_CTRL_ON       288U
#define GW_REG_CTRL_OFF      289U
#define GW_REG_CTRL_RESTART  290U
#define GW_REG_WORK_MODE     564U
#define GW_VERIFY_WINDOW_MS  5000U
#define GW_VERIFY_STEP_MS    500U

/* The IWDG times out in ~0.5 s, so long waits must be sliced and refreshed. */
static void DelayWithWatchdog(uint32_t ms)
{
    while (ms > 0U)
    {
        uint32_t slice = (ms > 100U) ? 100U : ms;
        HAL_Delay(slice);
        HAL_IWDG_Refresh(&hiwdg);
        ms -= slice;
    }
}

static const char *WorkModeText(uint16_t mode)
{
    switch (mode)
    {
    case 0U: return "standby";
    case 1U: return "on_grid";
    case 2U: return "fault";
    default: return "unknown";
    }
}

static void CtrlSet(CM_CtrlResult_t *res, bool ok, const char *reason, const char *detail)
{
    res->ok = ok;
    snprintf(res->reason, sizeof(res->reason), "%s", reason);
    snprintf(res->detail, sizeof(res->detail), "%s", detail);
}

static bool ReadWorkMode(uint8_t slave, uint16_t *mode)
{
    uint8_t buf[2];
    if (Modbus_ReadRegisters(slave, MB_FC_READ_HOLDING, GW_REG_WORK_MODE, 1U, buf, NULL) != MB_OK)
        return false;
    *mode = Modbus_U16(buf, 0U);
    return true;
}

void CM_InverterControl(uint8_t action, CM_CtrlResult_t *res)
{
    uint16_t reg;
    const char *name;

    HAL_IWDG_Refresh(&hiwdg);
    switch (action)
    {
    case CM_CTRL_OFF:     reg = GW_REG_CTRL_OFF;     name = "POWER OFF"; break;
    case CM_CTRL_ON:      reg = GW_REG_CTRL_ON;      name = "POWER ON";  break;
    case CM_CTRL_RESTART: reg = GW_REG_CTRL_RESTART; name = "RESTART";   break;
    default:
        CtrlSet(res, false, "INVALID", "NA");
        return;
    }

    CM_RuntimeDevice_t *r = NULL;
    const CM_DeviceConfig_t *d = NULL;
    for (uint8_t i = 0U; i < CM_MAX_DEVICES; i++)
    {
        if (s_runtime[i].registered && s_config[i].enabled &&
            strcmp(s_config[i].device_key, CM_INV_DEVICE_KEY) == 0)
        {
            r = &s_runtime[i];
            d = &s_config[i];
            break;
        }
    }
    if (r == NULL || !r->bus_device.is_online)
    {
        RESS_LOG("CM", "%s refused: inverter offline/not configured", name);
        CtrlSet(res, false, "OFFLINE", "NA");
        return;
    }

    const uint8_t slave = d->slave_id;
    if (!Modbus_SelectChannel(d->channel))
    {
        CtrlSet(res, false, "OFFLINE", "NA");
        return;
    }
    Modbus_SetLineSettings(d->baud_rate, d->format);

    uint8_t exc = 0U;
    ModbusStatus_t st = Modbus_WriteRegister(slave, reg, 0U, &exc);
    if (st != MB_OK)
    {
        RESS_LOG("CM", "%s write FAILED: %s", name, Modbus_StatusStr(st));
        if (st == MB_ERR_EXCEPTION)
        {
            char code[12];
            snprintf(code, sizeof(code), "0x%02X", (unsigned)exc);
            CtrlSet(res, false, "EXC", code);
        }
        else
        {
            CtrlSet(res, false, "TIMEOUT", "NA");
        }
        r->bus_device.has_polled = false;
        return;
    }
    RESS_LOG("CM", "%s accepted by inverter (reg %u)", name, (unsigned)reg);

    uint16_t mode = 0xFFFFU;
    bool have_mode = false;

    if (action == CM_CTRL_OFF)
    {
        /* Power Off must leave normal generation within a few seconds. */
        for (uint32_t t = 0U; t < GW_VERIFY_WINDOW_MS; t += GW_VERIFY_STEP_MS)
        {
            DelayWithWatchdog(GW_VERIFY_STEP_MS);
            have_mode = ReadWorkMode(slave, &mode);
            if (have_mode && mode != 1U) break;
        }
        if (!have_mode || mode == 1U)
        {
            CtrlSet(res, false, "VERIFY", have_mode ? WorkModeText(mode) : "unknown");
            r->bus_device.has_polled = false;
            return;
        }
    }
    else
    {
        /* Power On / Restart: the inverter needs its own reconnect time, so the
         * accepted write is the result; report the state seen right after. */
        DelayWithWatchdog(1000U);
        have_mode = ReadWorkMode(slave, &mode);
    }

    CtrlSet(res, true, "OK", have_mode ? WorkModeText(mode) : "unknown");
    r->bus_device.has_polled = false; /* refresh telemetry on the next loop */
}
