#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "flash_queue.c"

#define FLASH_SIZE (16u * 1024u * 1024u)
static uint8_t g_flash[FLASH_SIZE];
static int g_busy_polls;           /* > 0: an erase is running */
static long g_cut_after = -1;      /* bytes programmed before power fails */
static jmp_buf g_cut;
static uint32_t g_tick;
static unsigned g_reports[8];
static unsigned long g_erases;
SPI_HandleTypeDef hspi3;
int hiwdg;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

uint32_t HAL_GetTick(void) { return g_tick; }
void HAL_Delay(uint32_t ms) { g_tick += ms; }
void Health_Report(HealthComp_t c, int reason, const char *d) { (void)c; (void)d; g_reports[reason & 7]++; }

/* ---- NOR flash: programming only clears bits; no access while erasing ---- */
void W25Q16_Init(W25Q16_Handle_t *d, SPI_HandleTypeDef *s, GPIO_TypeDef *p, uint16_t n) { (void)d; (void)s; (void)p; (void)n; }
HAL_StatusTypeDef W25Q16_ReadJedecId(W25Q16_Handle_t *d, uint8_t id[3]) { (void)d; id[0] = 0xEF; id[1] = 0x40; id[2] = 0x18; return HAL_OK; }
HAL_StatusTypeDef W25Q16_Read(W25Q16_Handle_t *d, uint32_t a, uint8_t *out, uint32_t len)
{
    (void)d; CHECK(g_busy_polls == 0); CHECK(a + len <= FLASH_SIZE);
    memcpy(out, &g_flash[a], len); return HAL_OK;
}
HAL_StatusTypeDef W25Q16_Write(W25Q16_Handle_t *d, uint32_t a, const uint8_t *in, uint32_t len)
{
    (void)d; CHECK(g_busy_polls == 0); CHECK(a + len <= FLASH_SIZE);
    for (uint32_t i = 0; i < len; i++)
    {
        if (g_cut_after == 0) longjmp(g_cut, 1);
        if (g_cut_after > 0) g_cut_after--;
        g_flash[a + i] &= in[i];
    }
    return HAL_OK;
}
static void DoErase(uint32_t a)
{
    a &= ~4095u; g_erases++;
    if (g_cut_after >= 0 && g_cut_after < 300) /* power fails mid-erase */
    {
        for (int i = 0; i < 4096; i++) if (rand() & 1) g_flash[a + i] = 0xFF;
        longjmp(g_cut, 1);
    }
    if (g_cut_after > 0) g_cut_after -= 300;
    memset(&g_flash[a], 0xFF, 4096);
}
HAL_StatusTypeDef W25Q16_EraseSector(W25Q16_Handle_t *d, uint32_t a) { (void)d; CHECK(g_busy_polls == 0); DoErase(a); return HAL_OK; }
HAL_StatusTypeDef W25Q16_StartEraseSector(W25Q16_Handle_t *d, uint32_t a) { (void)d; CHECK(g_busy_polls == 0); DoErase(a); g_busy_polls = 3; return HAL_OK; }
bool W25Q16_IsBusy(W25Q16_Handle_t *d) { (void)d; if (g_busy_polls > 0) g_busy_polls--; return g_busy_polls > 0; }

/* ---- test data: everything is derived from seq, so it can be checked ---- */
static void Make(RessSnapshot_t *s, uint32_t seq, int layout)
{
    memset(s, 0, sizeof(*s));
    s->seq = seq; s->epoch = 1797000000u + seq * 60u;
    s->time = (DS3231_Time_t){ 2026, 12, 13, (uint8_t)(seq % 24), (uint8_t)(seq % 60), 0 };
    s->gateway_health_valid = true; s->gateway_rssi = -(int)(seq % 90); s->gateway_uptime = seq * 3;
    strcpy(s->gateway_fw_version, "0.1.0");
    s->relays = seq & 3;
    s->modbus.revision = 10 + layout;
    /* 3: like 0 with board inputs; 4: inputs only; 5: the largest of both. */
    int devices = layout == 2 || layout == 5 ? 16 : (layout == 4 ? 0 : 2);
    int points = layout == 0 || layout == 3 ? 25 : (layout == 1 ? 12 : 16);
    s->io.count = layout < 3 ? 0 : (layout == 3 ? 2 : IO_COUNT);
    for (int i = 0; i < s->io.count; i++)
    {
        CM_SnapshotPoint_t *p = &s->io.points[i];
        snprintf(p->key, sizeof(p->key), "input_%d_%04d", i, layout);
        p->value.valid = (seq + i) % 5 != 0;
        p->value.decimals = (uint8_t)(i % 3);
        if (i % 2 == 0) { p->value.type = CM_VALUE_FLOAT; p->value.value.real = (float)seq * 0.25f + (float)i; }
        else { p->value.type = CM_VALUE_FIXED; p->value.value.u32 = seq * 100000u + i; }
    }
    for (int n = 0; n < devices; n++)
    {
        int slot = n == 1 && devices == 2 ? 2 : n;
        CM_DeviceSnapshot_t *d = &s->modbus.devices[slot];
        d->enabled = true; d->online = !(seq % 7 == 0 && slot == 0);
        snprintf(d->device_key, sizeof(d->device_key), "dev%d_%d", layout, slot);
        d->point_count = (uint8_t)points;
        d->first_point = s->modbus.point_count;
        s->modbus.device_count++;
        for (int i = 0; i < points; i++)
        {
            CM_SnapshotPoint_t *p = &s->modbus.points[s->modbus.point_count++];
            snprintf(p->key, sizeof(p->key), "p%d_%d_%d", layout, slot, i);
            CM_PointValue_t *v = &p->value;
            v->valid = (seq + i) % 11 != 0;
            v->decimals = i % 4;
            if (i == 1) { v->type = CM_VALUE_TEXT; snprintf(v->value.text, sizeof(v->value.text), "SN%u", (unsigned)seq); }
            else if (i % 3 == 0) { v->type = CM_VALUE_U32; v->value.u32 = seq * 1000u + i; }
            else if (i % 3 == 1) { v->type = CM_VALUE_I32; v->value.i32 = -(int32_t)(seq + i); }
            else { v->type = CM_VALUE_FLOAT; v->value.real = (float)seq + (float)i / 10.0f; }
        }
    }
}

/* The decoded record holds only the published points, in order. */
static void Same(const RessSnapshot_t *got, int layout)
{
    static RessSnapshot_t want;
    Make(&want, got->seq, layout);
    CHECK(got->epoch == want.epoch && got->relays == want.relays);
    CHECK(got->time.hour == want.time.hour && got->time.minute == want.time.minute);
    CHECK(got->gateway_rssi == want.gateway_rssi && got->gateway_uptime == want.gateway_uptime);
    CHECK(strcmp(got->gateway_fw_version, want.gateway_fw_version) == 0);
    CHECK(got->modbus.revision == want.modbus.revision);
    CHECK(got->modbus.device_count == want.modbus.device_count);
    for (int slot = 0; slot < CM_MAX_DEVICES; slot++)
    {
        const CM_DeviceSnapshot_t *w = &want.modbus.devices[slot], *g = &got->modbus.devices[slot];
        CHECK(w->enabled == g->enabled);
        if (!w->enabled) continue;
        CHECK(w->online == g->online && strcmp(w->device_key, g->device_key) == 0);
        CHECK(w->point_count == g->point_count);
        for (int i = 0; i < w->point_count; i++)
        {
            const CM_SnapshotPoint_t *x = &want.modbus.points[w->first_point + i];
            const CM_SnapshotPoint_t *y = &got->modbus.points[g->first_point + i];
            CHECK(strcmp(x->key, y->key) == 0);
            bool valid = w->online && x->value.valid;
            CHECK(y->value.valid == valid);
            if (valid)
            {
                CHECK(y->value.type == x->value.type && y->value.decimals == x->value.decimals);
                if (x->value.type == CM_VALUE_TEXT) CHECK(strcmp(y->value.value.text, x->value.value.text) == 0);
                else CHECK(y->value.value.u32 == x->value.value.u32);
            }
        }
    }
    CHECK(got->modbus.point_count == want.modbus.point_count);
    CHECK(got->io.count == want.io.count);
    for (int i = 0; i < want.io.count; i++)
    {
        const CM_SnapshotPoint_t *x = &want.io.points[i], *y = &got->io.points[i];
        CHECK(strcmp(x->key, y->key) == 0 && x->value.valid == y->value.valid);
        CHECK(x->value.decimals == y->value.decimals);
        if (x->value.valid) CHECK(x->value.type == y->value.type && x->value.value.u32 == y->value.value.u32);
    }
}

static int LayoutOf(uint32_t rev) { return (int)rev - 10; }

static void Run(int ticks) { for (int i = 0; i < ticks; i++) FlashQueue_Process(); }

static bool Push(uint32_t seq, int layout)
{
    static RessSnapshot_t s;
    Make(&s, seq, layout);
    bool ok = FlashQueue_Push(&s);
    Run(5);
    return ok;
}

static volatile uint32_t g_taking[2];

static bool Take(FQ_Reader_t r, uint32_t *seq)
{
    static RessSnapshot_t got;
    FQ_Result_t res;
    while ((res = FlashQueue_Peek(r, &got)) == FQ_BUSY) { }
    if (res != FQ_OK) return false;
    Same(&got, LayoutOf(got.modbus.revision));
    *seq = got.seq;
    g_taking[r] = got.seq;
    FlashQueue_Done(r, got.seq);
    return true;
}

static void Reboot(void) { g_busy_polls = 0; g_cut_after = -1; CHECK(FlashQueue_Init()); }

static void Basics(void)
{
    memset(g_flash, 0x5A, FLASH_SIZE); /* junk from earlier use */
    Reboot();
    uint32_t seq;
    CHECK(!Take(FQ_MQTT, &seq) && !Take(FQ_SD, &seq));
    for (uint32_t i = 1; i <= 100; i++) CHECK(Push(i, (int)((i - 1) / 17))); /* every layout */
    CHECK(FlashQueue_Waiting(FQ_MQTT) == 100 && FlashQueue_Waiting(FQ_SD) == 100);
    for (uint32_t i = 1; i <= 60; i++) CHECK(Take(FQ_MQTT, &seq) && seq == i);
    CHECK(FlashQueue_Waiting(FQ_MQTT) == 40 && FlashQueue_Waiting(FQ_SD) == 100);
    Reboot();
    CHECK(FlashQueue_Waiting(FQ_MQTT) == 40 && FlashQueue_Waiting(FQ_SD) == 100);
    for (uint32_t i = 61; i <= 100; i++) CHECK(Take(FQ_MQTT, &seq) && seq == i);
    CHECK(!Take(FQ_MQTT, &seq));
    for (uint32_t i = 1; i <= 100; i++) CHECK(Take(FQ_SD, &seq) && seq == i);
    CHECK(!Take(FQ_SD, &seq));
    Reboot();
    CHECK(FlashQueue_Waiting(FQ_MQTT) == 0 && FlashQueue_Waiting(FQ_SD) == 0);

    /* a new card: everything again, without disturbing MQTT */
    FlashQueue_CopyAllToSd();
    CHECK(Push(101, 0));
    for (uint32_t i = 1; i <= 101; i++) CHECK(Take(FQ_SD, &seq) && seq == i);
    CHECK(!Take(FQ_SD, &seq) && !FlashQueue_CopyingAll());
    CHECK(Take(FQ_MQTT, &seq) && seq == 101);
    printf("basics ok\n");
}

static void FullRing(void)
{
    memset(g_flash, 0xFF, FLASH_SIZE);
    memset(g_reports, 0, sizeof(g_reports));
    Reboot();
    const uint32_t total = 30000; /* largest setup: about 5 records per sector */
    uint32_t seq, sd_next = 1;
    for (uint32_t i = 1; i <= total; i++)
    {
        CHECK(Push(i, 5));
        CHECK(Take(FQ_MQTT, &seq) && seq == i);           /* MQTT keeps up */
        if (i <= 5000) { CHECK(Take(FQ_SD, &seq) && seq == sd_next++); } /* then the card is gone */
    }
    CHECK(g_reports[5] > 0 && g_reports[4] == 0 && g_reports[2] == 0);
    uint32_t waiting = FlashQueue_Waiting(FQ_SD), first = 0, count = 0, prev = 0;
    Reboot();
    CHECK(FlashQueue_Waiting(FQ_SD) == waiting);
    while (Take(FQ_SD, &seq))
    {
        if (count == 0) first = seq; else CHECK(seq == prev + 1);
        prev = seq; count++;
    }
    CHECK(prev == total && count == waiting && first > 5001);
    printf("full ring ok: keeps %u records of the largest setup, oldest %u overwritten\n",
           (unsigned)count, (unsigned)(first - 1));
}

/* Power fails at a random moment; after restart nothing confirmed is lost. */
static void PowerCuts(unsigned rounds)
{
    memset(g_flash, 0xFF, FLASH_SIZE);
    Reboot();
    static uint8_t stored[200000], done[2][200000];
    static uint32_t next = 1;
    unsigned checks = 0;
    for (unsigned round = 0; round < rounds; round++)
    {
        volatile uint32_t pushing = 0;
        g_cut_after = rand() % 20000;
        if (setjmp(g_cut) == 0)
        {
            for (;;)
            {
                int what = rand() % 5;
                uint32_t seq;
                if (what <= 2)
                {
                    pushing = next++;
                    if (Push(pushing, (int)(round / 40) % 6)) stored[pushing] = 1;
                    pushing = 0;
                }
                else
                {
                    FQ_Reader_t r = what == 3 ? FQ_MQTT : FQ_SD;
                    for (int k = 0; k < 2 && Take(r, &seq); k++) done[r][seq] = 1;
                }
            }
        }
        for (int r = 0; r < 2; r++) if (g_taking[r] != 0) done[r][g_taking[r]] = 1;
        Reboot();
        /* every stored, unfinished record is still delivered, in order */
        if (round % 25 == 24)
        {
            for (int r = 0; r < 2; r++)
            {
                uint32_t seq, prev = 0;
                while (Take((FQ_Reader_t)r, &seq))
                {
                    CHECK(seq > prev);
                    for (uint32_t i = prev + 1; i < seq; i++) CHECK(!stored[i] || done[r][i]);
                    prev = seq; done[r][seq] = 1;
                }
                for (uint32_t i = prev + 1; i < next; i++) CHECK(!stored[i] || done[r][i]);
                checks++;
            }
        }
    }
    CHECK(Push(next, 0));
    uint32_t seq;
    CHECK(Take(FQ_MQTT, &seq) && seq == next);
    printf("power cuts ok: %u cuts, %u records, %u full checks\n", rounds, (unsigned)next, checks);
}

int main(int argc, char **argv)
{
    srand(argc > 1 ? (unsigned)atoi(argv[1]) : 12345);
    Basics();
    FullRing();
    PowerCuts(1500);
    return 0;
}
