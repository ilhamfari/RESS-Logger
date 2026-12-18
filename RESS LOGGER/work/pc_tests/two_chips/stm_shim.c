/* The STM32 side: real modules, fake hardware. Driven by test.cpp. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_bridge.h"
#include "settings_store.h"
#include "flash_queue.h"
#include "modbus_master.h"
#include "at24c256.h"
#include "w25q16.h"
#include "health.h"
#include "ress_sensors.h"
#include "eth_bridge.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL stm line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* from test.cpp */
void link_to_esp(const uint8_t *d, size_t n);

int hiwdg;
volatile uint8_t g_trace_ring[24];
volatile uint8_t g_trace_pos;
SPI_HandleTypeDef hspi3;
I2C_HandleTypeDef hi2c1;
static UART_HandleTypeDef s_uart = { { 115200 }, 0 };
static uint8_t *s_rx_ptr;
static uint32_t s_tick;
unsigned stm_reports;

uint32_t HAL_GetTick(void) { return s_tick; }
void HAL_Delay(uint32_t ms) { s_tick += ms; }
void Health_Report(HealthComp_t c, int reason, const char *d) { printf("health %d.%d %s\n", c, reason, d); stm_reports++; }
HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *h, const uint8_t *d, uint16_t n, uint32_t t) { (void)h; (void)t; link_to_esp(d, n); return HAL_OK; }
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *h, uint8_t *d, uint16_t n) { (void)h; (void)n; s_rx_ptr = d; return HAL_OK; }

/* EEPROM and flash in RAM */
static uint8_t s_eeprom_data[32768];
void AT24C256_Init(AT24C256_Handle_t *dev, I2C_HandleTypeDef *h) { dev->hi2c = h; }
HAL_StatusTypeDef AT24C256_Read(AT24C256_Handle_t *dev, uint16_t a, uint8_t *d, uint16_t n) { (void)dev; CHECK(a + n <= 32768); memcpy(d, &s_eeprom_data[a], n); return HAL_OK; }
HAL_StatusTypeDef AT24C256_Write(AT24C256_Handle_t *dev, uint16_t a, const uint8_t *d, uint16_t n) { (void)dev; CHECK(a + n <= 32768); memcpy(&s_eeprom_data[a], d, n); return HAL_OK; }

static uint8_t s_flash[16u * 1024u * 1024u];
void W25Q16_Init(W25Q16_Handle_t *d, SPI_HandleTypeDef *s, GPIO_TypeDef *p, uint16_t n) { (void)d; (void)s; (void)p; (void)n; }
HAL_StatusTypeDef W25Q16_ReadJedecId(W25Q16_Handle_t *d, uint8_t id[3]) { (void)d; id[0] = 0xEF; id[1] = 0x40; id[2] = 0x18; return HAL_OK; }
HAL_StatusTypeDef W25Q16_Read(W25Q16_Handle_t *d, uint32_t a, uint8_t *o, uint32_t n) { (void)d; memcpy(o, &s_flash[a], n); return HAL_OK; }
HAL_StatusTypeDef W25Q16_Write(W25Q16_Handle_t *d, uint32_t a, const uint8_t *in, uint32_t n) { (void)d; for (uint32_t i = 0; i < n; i++) s_flash[a + i] &= in[i]; return HAL_OK; }
HAL_StatusTypeDef W25Q16_EraseSector(W25Q16_Handle_t *d, uint32_t a) { (void)d; memset(&s_flash[a & ~4095u], 0xFF, 4096); return HAL_OK; }
HAL_StatusTypeDef W25Q16_StartEraseSector(W25Q16_Handle_t *d, uint32_t a) { return W25Q16_EraseSector(d, a); }
bool W25Q16_IsBusy(W25Q16_Handle_t *d) { (void)d; return false; }

/* Board inputs: pins not active, fixed voltages on AIN0..AIN3. */
RTC_TypeDef fake_rtc;
PWR_TypeDef fake_pwr;
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin) { (void)port; (void)pin; return GPIO_PIN_SET; }
void Health_Ok(HealthComp_t c) { (void)c; }
static const int16_t s_raw[4] = { 12000, 7200, 0, 2400 };    /* 5 V, 3 V, 0 V, 1 V */
static int s_mux;
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t sz, uint8_t *d, uint16_t n, uint32_t t)
{
    (void)h; (void)a; (void)mem; (void)sz; (void)n; (void)t;
    s_mux = (((d[0] << 8 | d[1]) >> 12) & 7) - 4;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t sz, uint8_t *d, uint16_t n, uint32_t t)
{
    (void)h; (void)a; (void)mem; (void)sz; (void)n; (void)t;
    d[0] = (uint8_t)(s_raw[s_mux] >> 8); d[1] = (uint8_t)s_raw[s_mux];
    return HAL_OK;
}
/* Let the ADC go round its channels a few times. */
void stm_run(void) { for (int i = 0; i < 2000; i++) { s_tick++; RESS_IO_Tick1ms(); RESS_IO_Process(); } }
unsigned stm_inputs(void) { IO_Snapshot_t s; RESS_IO_GetSnapshot(&s); return s.count; }

/* Modbus: every register holds its own address. */
static ModbusDevice_t *s_devices[MB_MAX_DEVICES];
static unsigned s_device_count;
bool Modbus_RegisterDevice(ModbusDevice_t *d) { if (s_device_count >= MB_MAX_DEVICES) return false; s_devices[s_device_count++] = d; return true; }
bool Modbus_SelectChannel(uint8_t c) { return c < 3; }
void Modbus_SetLineSettings(uint32_t b, ModbusFormat_t f) { (void)b; (void)f; }
ModbusStatus_t Modbus_ReadRegisters(uint8_t slave, uint8_t fc, uint16_t start, uint16_t count, uint8_t *out, uint8_t *exc)
{
    (void)slave; (void)fc; (void)exc;
    CHECK(count >= 1 && count <= 64);
    for (uint16_t i = 0; i < count; i++) { uint16_t v = (uint16_t)(start + i); out[2 * i] = v >> 8; out[2 * i + 1] = v & 0xFF; }
    return MB_OK;
}
ModbusStatus_t Modbus_WriteRegister(uint8_t a, uint16_t b, uint16_t c, uint8_t *d) { (void)a; (void)b; (void)c; (void)d; return MB_OK; }
ModbusStatus_t Modbus_RawTransaction(uint8_t c, const uint8_t *tx, uint16_t n, uint8_t *rx, uint16_t cap, uint16_t *len, uint32_t t) { (void)c; (void)tx; (void)n; (void)rx; (void)cap; (void)t; *len = 0; return MB_ERR_TIMEOUT; }
uint16_t Modbus_U16(const uint8_t *d, uint16_t i) { return (uint16_t)((d[2 * i] << 8) | d[2 * i + 1]); }
const char *Modbus_StatusStr(ModbusStatus_t s) { (void)s; return "?"; }

static int s_applied;
static uint32_t s_acked_seq;
static int s_acked_ok = -1;
static void Applied(void) { s_applied++; }
static void AckTele(uint32_t seq, bool ok) { s_acked_seq = seq; s_acked_ok = ok; }

void stm_boot(void)
{
    static const ESP_Handlers_t h = { .on_config_applied = Applied, .on_ack_tele = AckTele };
    CM_Init();
    Settings_Init();
    RESS_IO_Init(&hi2c1);
    ESP_Bridge_Init(&s_uart, &h);
    CHECK(s_uart.Init.BaudRate == 460800);
    CHECK(FlashQueue_Init());
}

void stm_feed(uint8_t byte)
{
    *s_rx_ptr = byte;
    HAL_UART_RxCpltCallback(&s_uart);
    if (byte == '\n') ESP_Bridge_Process();
}

int stm_applied(void) { return s_applied; }
int stm_acked(uint32_t *seq) { *seq = s_acked_seq; return s_acked_ok; }
unsigned stm_devices(void) { return CM_GetEnabledDeviceCount(); }
unsigned stm_points(void) { uint16_t n; (void)CM_GetPoints(&n); return n; }
uint32_t stm_revision(void) { return CM_GetRevision(); }

/* Save to EEPROM, forget everything, load again. */
void stm_eeprom_roundtrip(void)
{
    uint16_t before = 0, after = 0;
    static CM_PointConfig_t points[CM_MAX_POINTS];
    static CM_DeviceConfig_t devices[CM_MAX_DEVICES];
    const CM_PointConfig_t *p = CM_GetPoints(&before);
    memcpy(points, p, sizeof(points));
    memcpy(devices, CM_GetDevices(), sizeof(devices));
    uint32_t rev = CM_GetRevision();
    CHECK(Settings_SaveConfig());
    CM_Init();
    s_device_count = 0;
    CHECK(CM_GetEnabledDeviceCount() == 0);
    CHECK(Settings_LoadConfig());
    p = CM_GetPoints(&after);
    CHECK(after == before && CM_GetRevision() == rev);
    CHECK(memcmp(points, p, before * sizeof(*p)) == 0);
    CHECK(memcmp(devices, CM_GetDevices(), sizeof(devices)) == 0);
}

/* The input setup: save, forget, load again, as after a restart. */
void stm_inputs_roundtrip(void)
{
    static IO_ChannelConfig_t before[IO_COUNT];
    memcpy(before, RESS_IO_GetConfig(), sizeof(before));
    CHECK(Settings_SaveIo());
    RESS_IO_Init(&hi2c1);
    CHECK(!RESS_IO_AnyEnabled());
    CHECK(Settings_LoadIo());
    CHECK(memcmp(before, RESS_IO_GetConfig(), sizeof(before)) == 0);
    CM_AllowNoDevices(RESS_IO_AnyEnabled());
}

/* Poll every device, take a record, queue it in flash, read it back, send it.
 * Returns the number of values the record should carry. */
unsigned stm_record(uint32_t seq)
{
    static RessSnapshot_t live, back;
    for (unsigned i = 0; i < s_device_count; i++)
    {
        if (!s_devices[i]->enabled) continue;
        CHECK(s_devices[i]->poll(s_devices[i]));
        s_devices[i]->is_online = true;
    }
    memset(&live, 0, sizeof(live));
    live.valid = live.time_valid = true;
    live.seq = seq;
    live.epoch = 1797000000u + seq;
    live.time = (DS3231_Time_t){ 2026, 12, 13, 1, 2, 0 };
    (void)CM_GetSnapshot(&live.modbus);    /* false without Modbus devices */
    RESS_IO_GetSnapshot(&live.io);

    CHECK(FlashQueue_Push(&live));
    FlashQueue_Process();
    CHECK(FlashQueue_Peek(FQ_MQTT, &back) == FQ_OK);
    CHECK(back.seq == seq && back.modbus.device_count == live.modbus.device_count);
    CHECK(back.modbus.point_count == live.modbus.point_count);

    unsigned values = 0;
    for (unsigned slot = 0; slot < CM_MAX_DEVICES; slot++)
    {
        const CM_DeviceSnapshot_t *a = &live.modbus.devices[slot], *b = &back.modbus.devices[slot];
        CHECK(a->enabled == b->enabled && a->point_count == b->point_count && a->first_point == b->first_point);
        if (!a->enabled) continue;
        CHECK(a->online == b->online && strcmp(a->device_key, b->device_key) == 0);
        for (unsigned i = 0; i < a->point_count; i++)
        {
            const CM_SnapshotPoint_t *x = &live.modbus.points[a->first_point + i];
            const CM_SnapshotPoint_t *y = &back.modbus.points[b->first_point + i];
            CHECK(strcmp(x->key, y->key) == 0 && x->value.valid == y->value.valid);
            if (!x->value.valid) continue;
            values++;
            CHECK(x->value.type == y->value.type && x->value.decimals == y->value.decimals);
            if (x->value.type == CM_VALUE_TEXT) CHECK(strcmp(x->value.value.text, y->value.value.text) == 0);
            else CHECK(x->value.value.u32 == y->value.value.u32);
        }
    }
    CHECK(back.io.count == live.io.count);
    for (unsigned i = 0; i < live.io.count; i++)
    {
        const CM_SnapshotPoint_t *x = &live.io.points[i], *y = &back.io.points[i];
        CHECK(strcmp(x->key, y->key) == 0 && x->value.valid == y->value.valid);
        if (!x->value.valid) continue;
        values++;
        CHECK(x->value.type == y->value.type && x->value.value.u32 == y->value.value.u32);
    }
    CHECK(ESP_Bridge_SendSnapshot(&back));
    FlashQueue_Done(FQ_MQTT, seq);
    return values;
}

/* ---- a new ESP32 next to an STM32 that kept its EEPROM ---- */

/* The STM32 loses its RAM and starts again from the EEPROM. */
void stm_power_cycle(void)
{
    s_device_count = 0;
    CM_Init();
    Settings_Init();
    RESS_IO_Init(&hi2c1);
    (void)Settings_LoadIo();
    CM_AllowNoDevices(RESS_IO_AnyEnabled());
    (void)Settings_LoadConfig();
}

/* Flips one bit inside a stored backup (id 1 or 2): a worn or damaged EEPROM. */
int stm_corrupt_backup(unsigned id)
{
    for (unsigned addr = 0; addr + 64 < sizeof(s_eeprom_data); addr += 64)
    {
        if (memcmp(&s_eeprom_data[addr], "RBKP", 4) == 0 && s_eeprom_data[addr + 14] == id)
        {
            s_eeprom_data[addr + 64 + 3] ^= 0x01;
            return 1;
        }
    }
    return 0;
}

/* Wipe the EEPROM: a new STM32. */
void stm_erase_eeprom(void) { memset(s_eeprom_data, 0xFF, sizeof(s_eeprom_data)); }

/* A hash of the stored setup area, to prove it was not touched. */
uint32_t stm_setup_hash(void)
{
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < 0x7E00; i++) h = (h ^ s_eeprom_data[i]) * 16777619u;
    return h;
}

/* What ress_app does after a new setup arrived: store it in the EEPROM. */
void stm_store(void)
{
    CHECK(Settings_SaveIo());
    CHECK(Settings_SaveConfig());
}

/* An STM32 from before the backup existed: setup and settings, but no backup headers. */
void stm_erase_backups(void)
{
    for (unsigned addr = 0; addr + 64 < sizeof(s_eeprom_data); addr += 64)
    {
        if (memcmp(&s_eeprom_data[addr], "RBKP", 4) == 0) memset(&s_eeprom_data[addr], 0xFF, 64);
    }
}

/* ---- Ethernet frames: the module itself is tested in pc_tests/ethernet ---- */
static Eth_Config_t s_eth_cfg;
static size_t FakeEthGet(char *p, size_t n)
{
    int w = snprintf(p, n, "ETH,3,1,0,%u,192.168.1.77,255.255.255.0,192.168.1.1,8.8.8.8,%u.%u.%u.%u,255.255.255.0,%u.%u.%u.%u,%u.%u.%u.%u,02520A0B0C0D",
                     s_eth_cfg.mode, s_eth_cfg.ip[0], s_eth_cfg.ip[1], s_eth_cfg.ip[2], s_eth_cfg.ip[3],
                     s_eth_cfg.gw[0], s_eth_cfg.gw[1], s_eth_cfg.gw[2], s_eth_cfg.gw[3],
                     s_eth_cfg.dns[0], s_eth_cfg.dns[1], s_eth_cfg.dns[2], s_eth_cfg.dns[3]);
    return w > 0 ? (size_t)w : 0U;
}
static bool FakeEthSet(const Eth_Config_t *c, const char **why)
{
    if (c->mode == 1 && c->ip[0] == 0U) { *why = "address is not usable"; return false; }
    s_eth_cfg = *c;
    return true;
}
/* The cable: frames the ESP32 wants sent are kept here. */
static unsigned s_wire_count, s_wire_len;
static uint8_t s_wire_last[1536];
static int s_wire_ok = 1;
static bool FakeWire(const uint8_t *f, uint16_t n)
{
    if (!s_wire_ok) return false;
    s_wire_count++; s_wire_len = n; memcpy(s_wire_last, f, n);
    return true;
}
unsigned stm_wire_count(void) { return s_wire_count; }
unsigned stm_wire_last(uint8_t *out) { memcpy(out, s_wire_last, s_wire_len); return s_wire_len; }
void stm_wire_ok(int ok) { s_wire_ok = ok; }
int stm_send_eth_frame(const uint8_t *f, uint16_t n) { return ESP_Bridge_SendEthFrame(f, n); }
int stm_bridge_active(void) { return EthBridge_Active(HAL_GetTick()); }
void stm_bridge_time(uint32_t ms) { s_tick += ms; }
int stm_bridge_mac(uint8_t *mac) { return EthBridge_GetMac(mac); }
void stm_bridge_stats(unsigned *from_esp, unsigned *to_wire, unsigned *wire_fail, unsigned *bad)
{
    EthBridge_Stats_t *b = EthBridge_Stats();
    *from_esp = b->from_esp; *to_wire = b->to_wire; *wire_fail = b->wire_fail; *bad = b->bad_frame;
}
static size_t FakeEthSuffix(char *p, size_t n) { int w = snprintf(p, n, ",3,192.168.1.77"); return w > 0 ? (size_t)w : 0U; }
void stm_eth_hooks(int on)
{
    static const ESP_EthHooks_t h = { FakeEthGet, FakeEthSet, FakeEthSuffix, FakeWire };
    ESP_Bridge_SetEthHooks(on ? &h : NULL);
}
void stm_send_stat(void) { (void)ESP_Bridge_SendStatAck(5, false, 0); }
void stm_eth_last(unsigned *mode, unsigned char *ip, unsigned char *gw, unsigned char *dns)
{
    *mode = s_eth_cfg.mode;
    memcpy(ip, s_eth_cfg.ip, 4); memcpy(gw, s_eth_cfg.gw, 4); memcpy(dns, s_eth_cfg.dns, 4);
}

/* What the STM32 console would print about the Wi-Fi: -1 nothing reported, else wifi_enabled. */
int stm_net_wifi_on(char *ap_ip)
{
    const ESP_NetInfo_t *n = ESP_Bridge_NetInfo();
    if (n == NULL) return -1;
    if (ap_ip != NULL) strcpy(ap_ip, n->ap_ip);
    return n->wifi_enabled ? 1 : 0;
}
