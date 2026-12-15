#include "flash_queue.h"
#include "w25q16.h"
#include "spi.h"
#include "iwdg.h"
#include "health.h"
#include "ress_config.h"
#include "ress_util.h"
#include <string.h>

#define SECTOR          W25Q16_SECTOR_SIZE
#define RING_BASE       0x100000UL
#define RING_SECTORS    ((uint16_t)((W25Q16_SIZE_BYTES - RING_BASE) / SECTOR))
#define LAYOUT_BASE     0x010000UL
#define LAYOUT_SLOTS    128U

#define SECTOR_MAGIC    0x32515346UL  /* "FSQ2": up to 16 devices */
#define LAYOUT_MAGIC    0x3254594CUL  /* "LYT2" */
#define RECORD_MAGIC    0x5251U
#define REC_MAX         2048U
#define IO_TAIL_MARK    0x49U    /* 'I': board input values follow */
#define IO_TAIL_POINT   (CM_KEY_LENGTH + 6U)    /* name, decimals, type, value */

/* Flag bits start as 1 (erased flash) and are cleared once, never set again. */
#define FLAG_UNCOMMITTED 0x01U
#define FLAG_WAIT(reader) ((uint8_t)(0x02U << (reader)))

typedef struct __attribute__((packed))
{
    uint32_t magic;
    uint32_t serial;    /* grows with every sector opened */
    uint8_t done;       /* bit n cleared: reader n has finished this sector */
    uint8_t reserved[3];
} SectorHeader_t;

typedef struct __attribute__((packed))
{
    uint16_t magic;
    uint16_t length;    /* whole record */
    uint8_t flags;
    uint8_t layout_slot;
    uint16_t crc;       /* of everything after this field */
    uint32_t layout_hash;
    uint32_t seq;
    uint32_t epoch;
    uint32_t revision;
    DS3231_Time_t time;
    uint8_t gateway_valid;
    int16_t rssi;
    uint32_t uptime;
    char fw[16];
    uint8_t relays;
    uint16_t enabled_mask;
    uint16_t online_mask;
} RecordHeader_t;

#define CRC_START       8U    /* offset of layout_hash */

typedef struct __attribute__((packed))
{
    uint32_t magic;
    uint32_t serial;
    uint32_t hash;
} LayoutHeader_t;

typedef struct __attribute__((packed))
{
    uint8_t enabled;
    char key[CM_DEVICE_KEY_LENGTH];
    uint8_t count;      /* published points */
} LayoutDevice_t;

typedef struct __attribute__((packed))
{
    char key[CM_KEY_LENGTH];
    uint8_t decimals;
} LayoutPoint_t;

typedef struct
{
    uint16_t sector;
    uint16_t offset;
} Cursor_t;

_Static_assert(sizeof(SectorHeader_t) + REC_MAX <= SECTOR, "a record must fit in one sector");
_Static_assert(sizeof(LayoutHeader_t) + CM_MAX_DEVICES * sizeof(LayoutDevice_t) +
               CM_MAX_POINTS * sizeof(LayoutPoint_t) <= SECTOR, "the names must fit in one sector");

static W25Q16_Handle_t s_flash;
static bool s_ready, s_erasing, s_spare_ready, s_copy_all;
static Cursor_t s_head;                 /* next free position */
static uint32_t s_head_serial;
static uint16_t s_tail;                 /* oldest sector in use */
static Cursor_t s_read[FQ_READERS];
static uint32_t s_waiting[FQ_READERS];
static uint32_t s_layout_hash[LAYOUT_SLOTS];
static uint32_t s_layout_serial;
static uint8_t s_layout_next;
static uint8_t s_buf[REC_MAX];

/* ------------------------------------------------------------------------- */
/* Flash access                                                               */
/* ------------------------------------------------------------------------- */

static uint32_t SectorAddr(uint16_t sector) { return RING_BASE + (uint32_t)sector * SECTOR; }
static uint16_t Next(uint16_t sector) { return (uint16_t)((sector + 1U) % RING_SECTORS); }
static uint32_t LayoutAddr(uint8_t slot) { return LAYOUT_BASE + (uint32_t)slot * SECTOR; }

/* The chip ignores reads and writes while it erases. */
static void WaitIdle(void)
{
    if (!s_erasing) return;
    uint32_t start = HAL_GetTick();
    while (W25Q16_IsBusy(&s_flash) && HAL_GetTick() - start < 1000UL)
    {
        HAL_IWDG_Refresh(&hiwdg);
        HAL_Delay(1U);
    }
    s_erasing = false;
    s_spare_ready = true;
}

static bool Read(uint32_t addr, void *data, uint32_t len)
{
    WaitIdle();
    HAL_IWDG_Refresh(&hiwdg);
    return W25Q16_Read(&s_flash, addr, data, len) == HAL_OK;
}

static bool Write(uint32_t addr, const void *data, uint32_t len)
{
    WaitIdle();
    HAL_IWDG_Refresh(&hiwdg);
    if (W25Q16_Write(&s_flash, addr, data, len) == HAL_OK) return true;
    Health_Report(HC_FLASH, 2U, "flash write failed");
    return false;
}

static bool Erase(uint32_t addr)
{
    WaitIdle();
    HAL_IWDG_Refresh(&hiwdg);
    if (W25Q16_EraseSector(&s_flash, addr) == HAL_OK) return true;
    Health_Report(HC_FLASH, 2U, "flash erase failed");
    return false;
}

/* Programming can only clear bits, so writing ~bit clears just that bit. */
static void ClearBit(uint32_t addr, uint8_t bit)
{
    uint8_t value = (uint8_t)~bit;
    (void)Write(addr, &value, 1U);
}

static bool IsBlank(uint32_t addr, uint32_t len)
{
    uint8_t part[64];
    while (len > 0U)
    {
        uint32_t n = len < sizeof(part) ? len : sizeof(part);
        if (!Read(addr, part, n)) return false;
        for (uint32_t i = 0U; i < n; i++)
        {
            if (part[i] != 0xFFU) return false;
        }
        addr += n;
        len -= n;
    }
    return true;
}

static uint32_t Hash(uint32_t h, const void *data, uint32_t len)
{
    const uint8_t *p = data;
    while (len-- > 0U) h = (h ^ *p++) * 16777619UL;
    return h;
}

static uint16_t Crc(const uint8_t *record, uint16_t length)
{
    uint32_t h = Hash(2166136261UL, record + CRC_START, (uint32_t)length - CRC_START);
    return (uint16_t)(h ^ (h >> 16));
}

/* ------------------------------------------------------------------------- */
/* Walking the records                                                        */
/* ------------------------------------------------------------------------- */

/* Only a sector that is in use gets the mark, never a blank one. */
static void MarkSectorDone(uint16_t sector, uint8_t bit)
{
    uint32_t magic = 0U;
    if (Read(SectorAddr(sector), &magic, sizeof(magic)) && magic == SECTOR_MAGIC)
    {
        ClearBit(SectorAddr(sector) + 8U, bit);
    }
}

/* Move to the next committed record that still has 'bit' set (bit 0: any).
 * 'done' marks the sectors left behind, so a restart can skip them. */
static bool Seek(Cursor_t *c, uint8_t bit, uint8_t done, RecordHeader_t *h)
{
    for (;;)
    {
        if (c->sector == s_head.sector && c->offset >= s_head.offset) return false;

        bool end = (uint32_t)c->offset + sizeof(*h) > SECTOR;
        if (!end)
        {
            if (!Read(SectorAddr(c->sector) + c->offset, h, sizeof(*h))) return false;
            end = h->magic != RECORD_MAGIC || h->length < sizeof(*h) || h->length > REC_MAX ||
                  (uint32_t)c->offset + h->length > SECTOR;
        }
        if (end)
        {
            if (c->sector == s_head.sector) return false;
            if (done != 0U) MarkSectorDone(c->sector, done);
            c->sector = Next(c->sector);
            c->offset = sizeof(SectorHeader_t);
            continue;
        }
        if ((h->flags & FLAG_UNCOMMITTED) == 0U && (bit == 0U || (h->flags & bit) != 0U)) return true;
        c->offset = (uint16_t)(c->offset + h->length);
    }
}

/* Ring full: the oldest sector is about to be erased. */
static void DropTail(void)
{
    for (uint8_t r = 0U; r < FQ_READERS; r++)
    {
        if (s_read[r].sector != s_tail) continue;
        RecordHeader_t h;
        uint32_t lost = 0U;
        while (Seek(&s_read[r], FLAG_WAIT(r), 0U, &h) && s_read[r].sector == s_tail)
        {
            lost++;
            s_read[r].offset = (uint16_t)(s_read[r].offset + h.length);
        }
        if (lost > 0U)
        {
            s_waiting[r] = s_waiting[r] > lost ? s_waiting[r] - lost : 0U;
            Health_Report(HC_FLASH, 5U, r == FQ_MQTT ? "ring full: unsent records overwritten"
                                                     : "ring full: records not copied to SD lost");
        }
        s_read[r].sector = Next(s_tail);
        s_read[r].offset = sizeof(SectorHeader_t);
    }
    s_tail = Next(s_tail);
}

/* Sector and layout headers start with their magic, and it is written last: a
 * power cut must not leave a valid header with a half-written serial number. */
static bool WriteHeader(uint32_t addr, const void *header, uint32_t len)
{
    const uint8_t *h = header;
    return Write(addr + sizeof(uint32_t), h + sizeof(uint32_t), len - sizeof(uint32_t)) &&
           Write(addr, h, sizeof(uint32_t));
}

static bool OpenSector(uint16_t sector)
{
    SectorHeader_t h = { SECTOR_MAGIC, s_head_serial + 1U, 0xFFU, { 0xFFU, 0xFFU, 0xFFU } };
    if (!WriteHeader(SectorAddr(sector), &h, sizeof(h))) return false;
    s_head_serial++;
    s_head.sector = sector;
    s_head.offset = sizeof(SectorHeader_t);
    return true;
}

static bool AdvanceHead(void)
{
    uint16_t next = Next(s_head.sector);
    WaitIdle();
    if (!s_spare_ready)
    {
        if (next == s_tail) DropTail();
        if (!Erase(SectorAddr(next))) return false;
    }
    s_spare_ready = false;
    return OpenSector(next);
}

void FlashQueue_Process(void)
{
    if (!s_ready) return;
    if (s_erasing)
    {
        if (W25Q16_IsBusy(&s_flash)) return;
        s_erasing = false;
        s_spare_ready = true;
        return;
    }
    if (s_spare_ready) return;

    uint16_t next = Next(s_head.sector);
    if (next == s_tail) DropTail();
    if (IsBlank(SectorAddr(next), SECTOR))
    {
        s_spare_ready = true;
    }
    else if (W25Q16_StartEraseSector(&s_flash, SectorAddr(next)) == HAL_OK)
    {
        s_erasing = true;
    }
}

/* ------------------------------------------------------------------------- */
/* Parameter names, one copy per setup version                                */
/* ------------------------------------------------------------------------- */

/* Runs over the layout of a snapshot: hashes it, and writes it if addr != 0. */
static bool WalkLayout(const CM_Snapshot_t *m, uint32_t addr, uint32_t *hash)
{
    uint32_t h = 2166136261UL;
    for (uint8_t slot = 0U; slot < CM_MAX_DEVICES; slot++)
    {
        const CM_DeviceSnapshot_t *d = &m->devices[slot];
        LayoutDevice_t dev;
        memset(&dev, 0, sizeof(dev));
        if (d->enabled)
        {
            dev.enabled = 1U;
            dev.count = d->point_count;
            memcpy(dev.key, d->device_key, sizeof(dev.key));
        }
        h = Hash(h, &dev, sizeof(dev));
        if (addr != 0U)
        {
            if (!Write(addr, &dev, sizeof(dev))) return false;
            addr += sizeof(dev);
        }
        for (uint8_t i = 0U; d->enabled && i < d->point_count; i++)
        {
            const CM_SnapshotPoint_t *p = &m->points[d->first_point + i];
            LayoutPoint_t pt;
            memcpy(pt.key, p->key, sizeof(pt.key));
            pt.decimals = p->value.decimals;
            h = Hash(h, &pt, sizeof(pt));
            if (addr != 0U)
            {
                if (!Write(addr, &pt, sizeof(pt))) return false;
                addr += sizeof(pt);
            }
        }
    }
    *hash = h;
    return true;
}

static int FindLayout(uint32_t hash)
{
    for (uint16_t i = 0U; i < LAYOUT_SLOTS; i++)
    {
        if (s_layout_hash[i] == hash) return (int)i;
    }
    return -1;
}

/* Slot holding the names of this snapshot, storing them first if new. */
static int StoreLayout(const CM_Snapshot_t *m, uint32_t *hash)
{
    if (!WalkLayout(m, 0U, hash)) return -1;
    int slot = FindLayout(*hash);
    if (slot >= 0) return slot;

    uint8_t next = s_layout_next;
    uint32_t addr = LayoutAddr(next);
    s_layout_hash[next] = 0U;
    uint32_t written = 0U;
    if (!Erase(addr) || !WalkLayout(m, addr + sizeof(LayoutHeader_t), &written)) return -1;
    /* Header last: a half-written layout is never used. */
    LayoutHeader_t h = { LAYOUT_MAGIC, s_layout_serial + 1U, *hash };
    if (!WriteHeader(addr, &h, sizeof(h))) return -1;
    s_layout_serial++;
    s_layout_hash[next] = *hash;
    s_layout_next = (uint8_t)((next + 1U) % LAYOUT_SLOTS);
    return (int)next;
}

/* ------------------------------------------------------------------------- */
/* Records                                                                    */
/* ------------------------------------------------------------------------- */

static uint16_t Encode(const RessSnapshot_t *s, uint8_t slot_index, uint32_t hash)
{
    RecordHeader_t h;
    memset(&h, 0, sizeof(h));
    h.magic = RECORD_MAGIC;
    h.flags = 0xFFU;
    h.layout_slot = slot_index;
    h.layout_hash = hash;
    h.seq = s->seq;
    h.epoch = s->epoch;
    h.revision = s->modbus.revision;
    h.time = s->time;
    h.gateway_valid = s->gateway_health_valid ? 1U : 0U;
    h.rssi = s->gateway_rssi;
    h.uptime = s->gateway_uptime;
    memcpy(h.fw, s->gateway_fw_version, sizeof(h.fw));
    h.relays = s->relays;

    uint32_t pos = sizeof(h);
    uint8_t inputs = s->io.count <= IO_COUNT ? s->io.count : 0U;
    uint32_t tail = inputs > 0U ? 2U + (uint32_t)inputs * IO_TAIL_POINT : 0U;
    for (uint8_t slot = 0U; slot < CM_MAX_DEVICES; slot++)
    {
        const CM_DeviceSnapshot_t *d = &s->modbus.devices[slot];
        if (!d->enabled) continue;
        h.enabled_mask |= (uint16_t)(1U << slot);
        if (d->online) h.online_mask |= (uint16_t)(1U << slot);

        for (uint8_t i = 0U; i < d->point_count; i++)
        {
            const CM_PointValue_t *v = &s->modbus.points[d->first_point + i].value;
            uint8_t type = (d->online && v->valid) ? (uint8_t)v->type : (uint8_t)CM_VALUE_NONE;
            uint32_t len = 4U;
            if (type == (uint8_t)CM_VALUE_TEXT)
            {
                len = 0U;
                while (len < CM_TEXT_LENGTH - 1U && v->value.text[len] != '\0') len++;
                len++; /* length byte */
            }
            /* Keep room for one byte per remaining point. */
            if (pos + 1U + len > REC_MAX - (uint32_t)CM_MAX_POINTS - tail)
            {
                type = (uint8_t)CM_VALUE_NONE;
            }
            s_buf[pos++] = type;
            if (type == (uint8_t)CM_VALUE_NONE) continue;
            if (type == (uint8_t)CM_VALUE_TEXT)
            {
                s_buf[pos++] = (uint8_t)(len - 1U);
                memcpy(&s_buf[pos], v->value.text, len - 1U);
                pos += len - 1U;
            }
            else
            {
                memcpy(&s_buf[pos], &v->value.u32, 4U);
                pos += 4U;
            }
        }
    }

    /* Board inputs, with their names: they are few and need no stored layout.
     * Records without them end before this, so old ones still read back. */
    if (inputs > 0U)
    {
        s_buf[pos++] = IO_TAIL_MARK;
        s_buf[pos++] = inputs;
        for (uint8_t i = 0U; i < inputs; i++)
        {
            const CM_SnapshotPoint_t *p = &s->io.points[i];
            memcpy(&s_buf[pos], p->key, CM_KEY_LENGTH);
            pos += CM_KEY_LENGTH;
            s_buf[pos++] = p->value.decimals;
            s_buf[pos++] = p->value.valid ? (uint8_t)p->value.type : (uint8_t)CM_VALUE_NONE;
            if (!p->value.valid) continue;
            memcpy(&s_buf[pos], &p->value.value.u32, 4U);
            pos += 4U;
        }
    }

    h.length = (uint16_t)pos;
    memcpy(s_buf, &h, sizeof(h));
    h.crc = Crc(s_buf, h.length);
    memcpy(s_buf, &h, sizeof(h));
    return h.length;
}

/* Rebuild a snapshot from the record at 'addr' and its parameter names. */
static bool Decode(uint32_t addr, uint16_t length, RessSnapshot_t *out)
{
    RecordHeader_t h;
    if (length < sizeof(h) || length > REC_MAX || !Read(addr, s_buf, length)) return false;
    memcpy(&h, s_buf, sizeof(h));
    if (h.crc != Crc(s_buf, length)) return false;

    int slot_index = (h.layout_slot < LAYOUT_SLOTS && s_layout_hash[h.layout_slot] == h.layout_hash)
                         ? (int)h.layout_slot : FindLayout(h.layout_hash);
    if (slot_index < 0) return false;

    memset(out, 0, sizeof(*out));
    out->valid = out->time_valid = out->replayed = true;
    out->seq = h.seq;
    out->epoch = h.epoch;
    out->time = h.time;
    out->modbus.revision = h.revision;
    out->gateway_health_valid = h.gateway_valid != 0U;
    out->gateway_rssi = h.rssi;
    out->gateway_uptime = h.uptime;
    memcpy(out->gateway_fw_version, h.fw, sizeof(h.fw));
    out->relays = h.relays;

    uint32_t names = LayoutAddr((uint8_t)slot_index) + sizeof(LayoutHeader_t);
    uint32_t pos = sizeof(h);
    for (uint8_t slot = 0U; slot < CM_MAX_DEVICES; slot++)
    {
        LayoutDevice_t dev;
        if (!Read(names, &dev, sizeof(dev))) return false;
        names += sizeof(dev);
        CM_DeviceSnapshot_t *d = &out->modbus.devices[slot];
        d->enabled = dev.enabled != 0U;
        if (!d->enabled) continue;
        if (dev.count > CM_MAX_DEVICE_POINTS ||
            (uint32_t)out->modbus.point_count + dev.count > CM_MAX_POINTS) return false;
        out->modbus.device_count++;
        d->first_point = out->modbus.point_count;
        d->online = (h.online_mask & (1U << slot)) != 0U;
        memcpy(d->device_key, dev.key, sizeof(d->device_key));
        d->point_count = dev.count;

        for (uint8_t i = 0U; i < dev.count; i++)
        {
            LayoutPoint_t pt;
            if (!Read(names, &pt, sizeof(pt))) return false;
            names += sizeof(pt);
            CM_SnapshotPoint_t *q = &out->modbus.points[out->modbus.point_count++];
            memcpy(q->key, pt.key, sizeof(q->key));
            CM_PointValue_t *v = &q->value;
            v->decimals = pt.decimals;

            if (pos >= length) return false;
            uint8_t type = s_buf[pos++];
            if (type == (uint8_t)CM_VALUE_NONE) continue;
            v->valid = true;
            v->type = (CM_ValueType_t)type;
            if (type == (uint8_t)CM_VALUE_TEXT)
            {
                if (pos >= length) return false;
                uint8_t n = s_buf[pos++];
                if (n >= CM_TEXT_LENGTH || pos + n > length) return false;
                memcpy(v->value.text, &s_buf[pos], n);
                pos += n;
            }
            else
            {
                if (pos + 4U > length) return false;
                memcpy(&v->value.u32, &s_buf[pos], 4U);
                pos += 4U;
            }
        }
    }

    if (pos == length) return true;
    if (pos + 2U > length || s_buf[pos] != IO_TAIL_MARK || s_buf[pos + 1U] > IO_COUNT) return false;
    out->io.count = s_buf[pos + 1U];
    pos += 2U;
    for (uint8_t i = 0U; i < out->io.count; i++)
    {
        CM_SnapshotPoint_t *q = &out->io.points[i];
        if (pos + CM_KEY_LENGTH + 2U > length) return false;
        memcpy(q->key, &s_buf[pos], CM_KEY_LENGTH);
        q->key[CM_KEY_LENGTH - 1U] = '\0';
        pos += CM_KEY_LENGTH;
        q->value.decimals = s_buf[pos++];
        uint8_t type = s_buf[pos++];
        if (type == (uint8_t)CM_VALUE_NONE) continue;
        if (pos + 4U > length) return false;
        q->value.valid = true;
        q->value.type = (CM_ValueType_t)type;
        memcpy(&q->value.value.u32, &s_buf[pos], 4U);
        pos += 4U;
    }
    return true;
}

bool FlashQueue_Push(const RessSnapshot_t *s)
{
    if (!s_ready || s == NULL || (s->modbus.device_count == 0U && s->io.count == 0U)) return false;

    uint32_t hash = 0U;
    int slot = StoreLayout(&s->modbus, &hash);
    if (slot < 0) return false;

    uint16_t length = Encode(s, (uint8_t)slot, hash);
    if ((uint32_t)s_head.offset + length > SECTOR && !AdvanceHead()) return false;

    uint32_t addr = SectorAddr(s_head.sector) + s_head.offset;
    if (!Write(addr, s_buf, length))
    {
        s_head.offset = SECTOR; /* leave the damaged spot behind */
        return false;
    }
    /* Committed last: a power cut before this leaves a record that is skipped. */
    ClearBit(addr + 4U, FLAG_UNCOMMITTED);
    s_head.offset = (uint16_t)(s_head.offset + length);
    for (uint8_t r = 0U; r < FQ_READERS; r++) s_waiting[r]++;
    return true;
}

static bool CopyAllFor(FQ_Reader_t reader) { return reader == FQ_SD && s_copy_all; }

FQ_Result_t FlashQueue_Peek(FQ_Reader_t reader, RessSnapshot_t *out)
{
    if (!s_ready || reader >= FQ_READERS || out == NULL) return FQ_ERROR;
    if (s_erasing && W25Q16_IsBusy(&s_flash)) return FQ_BUSY;

    bool all = CopyAllFor(reader);
    RecordHeader_t h;
    for (;;)
    {
        if (!Seek(&s_read[reader], all ? 0U : FLAG_WAIT(reader), all ? 0U : FLAG_WAIT(reader), &h))
        {
            if (all) s_copy_all = false;
            s_waiting[reader] = 0U;
            return FQ_EMPTY;
        }
        if (Decode(SectorAddr(s_read[reader].sector) + s_read[reader].offset, h.length, out))
        {
            return FQ_OK;
        }
        Health_Report(HC_FLASH, 4U, "unreadable record skipped");
        FlashQueue_Done(reader, h.seq);
    }
}

void FlashQueue_Done(FQ_Reader_t reader, uint32_t seq)
{
    if (!s_ready || reader >= FQ_READERS) return;
    Cursor_t *c = &s_read[reader];
    if (c->sector == s_head.sector && c->offset >= s_head.offset) return;

    RecordHeader_t h;
    uint32_t addr = SectorAddr(c->sector) + c->offset;
    if (!Read(addr, &h, sizeof(h)) || h.magic != RECORD_MAGIC || h.seq != seq) return;
    if ((h.flags & FLAG_WAIT(reader)) != 0U)
    {
        ClearBit(addr + 4U, FLAG_WAIT(reader));
        if (s_waiting[reader] > 0U) s_waiting[reader]--;
    }
    c->offset = (uint16_t)(c->offset + h.length);
}

uint32_t FlashQueue_Waiting(FQ_Reader_t reader)
{
    return reader < FQ_READERS ? s_waiting[reader] : 0U;
}

void FlashQueue_CopyAllToSd(void)
{
    if (!s_ready) return;
    s_read[FQ_SD].sector = s_tail;
    s_read[FQ_SD].offset = sizeof(SectorHeader_t);
    s_copy_all = true;
}

bool FlashQueue_CopyingAll(void) { return s_copy_all; }
bool FlashQueue_Ready(void) { return s_ready; }

/* ------------------------------------------------------------------------- */
/* Start-up                                                                   */
/* ------------------------------------------------------------------------- */

static bool ReadSectorHeader(uint16_t sector, SectorHeader_t *h)
{
    return Read(SectorAddr(sector), h, sizeof(*h)) && h->magic == SECTOR_MAGIC;
}

/* Find where the head sector ends. A damaged tail closes the sector. */
static void FindHeadOffset(void)
{
    uint32_t base = SectorAddr(s_head.sector);
    uint32_t off = sizeof(SectorHeader_t);
    while (off + sizeof(RecordHeader_t) <= SECTOR)
    {
        RecordHeader_t h;
        if (!Read(base + off, &h, sizeof(h))) break;
        if (h.magic != RECORD_MAGIC || h.length < sizeof(h) || h.length > REC_MAX ||
            off + h.length > SECTOR) break;
        off += h.length;
    }
    s_head.offset = (uint16_t)(IsBlank(base + off, SECTOR - off) ? off : SECTOR);
}

bool FlashQueue_Init(void)
{
    s_ready = s_erasing = s_spare_ready = s_copy_all = false;
    W25Q16_Init(&s_flash, &hspi3, FLASH_CS_GPIO_Port, FLASH_CS_Pin);

    uint8_t id[3] = { 0 };
    if (W25Q16_ReadJedecId(&s_flash, id) != HAL_OK || id[0] != W25Q16_JEDEC_MANUFACTURER ||
        id[2] != W25Q16_JEDEC_CAPACITY)
    {
        Health_Report(HC_FLASH, 1U, "W25Q128 not found: no queue");
        return false;
    }

    /* Stored parameter names. */
    s_layout_serial = 0U;
    s_layout_next = 0U;
    for (uint16_t i = 0U; i < LAYOUT_SLOTS; i++)
    {
        LayoutHeader_t h;
        s_layout_hash[i] = 0U;
        if (!Read(LayoutAddr((uint8_t)i), &h, sizeof(h)) || h.magic != LAYOUT_MAGIC) continue;
        s_layout_hash[i] = h.hash;
        if (h.serial >= s_layout_serial)
        {
            s_layout_serial = h.serial;
            s_layout_next = (uint8_t)((i + 1U) % LAYOUT_SLOTS);
        }
    }

    /* Newest and oldest sector. */
    bool found = false;
    uint32_t newest = 0U, oldest = 0xFFFFFFFFUL;
    for (uint16_t i = 0U; i < RING_SECTORS; i++)
    {
        SectorHeader_t h;
        if (!ReadSectorHeader(i, &h)) continue;
        found = true;
        if (h.serial >= newest) { newest = h.serial; s_head.sector = i; }
        if (h.serial <= oldest) { oldest = h.serial; s_tail = i; }
    }
    if (!found)
    {
        s_head_serial = 0U;
        s_tail = 0U;
        if (!Erase(SectorAddr(0U)) || !OpenSector(0U)) return false;
    }
    else
    {
        s_head_serial = newest;
        FindHeadOffset();
    }

    /* Where each reader continues, and how much is left for it. */
    for (uint8_t r = 0U; r < FQ_READERS; r++)
    {
        uint16_t sector = s_tail;
        while (sector != s_head.sector)
        {
            SectorHeader_t h;
            if (ReadSectorHeader(sector, &h) && (h.done & FLAG_WAIT(r)) != 0U) break;
            sector = Next(sector);
        }
        s_read[r].sector = sector;
        s_read[r].offset = sizeof(SectorHeader_t);

        Cursor_t c = s_read[r];
        RecordHeader_t h;
        s_waiting[r] = 0U;
        while (Seek(&c, FLAG_WAIT(r), 0U, &h))
        {
            s_waiting[r]++;
            c.offset = (uint16_t)(c.offset + h.length);
        }
    }

    s_ready = true;
    RESS_LOG("QUEUE", "flash queue ready: %lu waiting for MQTT, %lu for the SD card",
             (unsigned long)s_waiting[FQ_MQTT], (unsigned long)s_waiting[FQ_SD]);
    return true;
}
