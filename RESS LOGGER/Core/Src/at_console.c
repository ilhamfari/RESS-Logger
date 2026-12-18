#include "at_console.h"
#include "i2c.h"
#include "iwdg.h"
#include "ads1115.h"
#include "ress_sensors.h"
#include "ds3231.h"
#include "at24c256.h"
#include "fatfs.h"
#include "sd_spi.h"
#include "spi.h"
#include "w25q16.h"
#include "w5500_port.h"
#include "ethernet.h"
#include "reset_cause.h"
#include "esp_bridge.h"
#include <stdlib.h>
#include "ress_app.h"
#include "ress_config.h"
#include "datalogger.h"
#include "relay.h"
#include "health.h"
#include "esp_watch.h"
#include "flash_queue.h"
#include "modbus_master.h"
#include "modbus_core.h"
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <stdbool.h>

#define RX_RINGBUF_SIZE   256U  /* power of 2 */
#define LINE_BUF_SIZE     96U

static uint8_t  s_rx_ring[RX_RINGBUF_SIZE];
static volatile uint16_t s_rx_head; /* written by ISR (producer) */
static volatile uint16_t s_rx_tail; /* written by main loop (consumer) */

static char     s_line_buf[LINE_BUF_SIZE];
static uint16_t s_line_len;
static volatile uint32_t s_last_rx_tick;

#define IDLE_FLUSH_MS   150U /* dispatch a pending line if the terminal never sends CR/LF */

void AT_Console_OnUsbRx(const uint8_t *data, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
    {
        uint16_t next_head = (uint16_t)((s_rx_head + 1U) % RX_RINGBUF_SIZE);
        if (next_head != s_rx_tail) /* drop byte silently if ring is full */
        {
            s_rx_ring[s_rx_head] = data[i];
            s_rx_head = next_head;
        }
    }
    if (len > 0U)
    {
        s_last_rx_tick = HAL_GetTick();
    }
}

static bool RingBuf_Pop(uint8_t *out_byte)
{
    if (s_rx_tail == s_rx_head)
    {
        return false;
    }
    *out_byte = s_rx_ring[s_rx_tail];
    s_rx_tail = (uint16_t)((s_rx_tail + 1U) % RX_RINGBUF_SIZE);
    return true;
}

#define RULE_THICK  "============================================================\r\n"
#define RULE_THIN   "------------------------------------------------------------\r\n"

static const char *OnOff(bool v)
{
    return v ? "ON" : "OFF";
}

static void Print_I2CScan(void)
{
    static const struct { uint8_t addr7; const char *name; } known[] = {
        { 0x3CU,              "OLED (SSD1306/SH1106)" },
        { 0x3DU,              "OLED (SSD1306/SH1106)" },
        { ADS1115_ADDR  >> 1, "ADS1115 (ADC)"      },
        { DS3231_ADDR   >> 1, "DS3231 (RTC)"       },
        { AT24C256_ADDR >> 1, "AT24C256 (EEPROM)"  },
    };

    /* I2C1 is normally initialized at boot for the RTC.  Keep
     * this guard so CHECK also works after a peripheral-level reset. */
    if (hi2c1.Instance != I2C1 || hi2c1.State == HAL_I2C_STATE_RESET)
    {
        MX_I2C1_Init();
    }

    printf("\r\nI2C1 BUS SCAN (PB6=SCL, PB7=SDA):\r\n");
    uint8_t found_count = 0U;

    for (uint8_t addr7 = 0x08U; addr7 <= 0x77U; addr7++)
    {
        /* A complete scan can exceed the watchdog period when the bus is
         * empty, because each address must wait for its timeout. */
        HAL_IWDG_Refresh(&hiwdg);
        if (HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(addr7 << 1), 2U, 5U) == HAL_OK)
        {
            const char *name = "unknown device";
            for (uint8_t k = 0U; k < (uint8_t)(sizeof(known) / sizeof(known[0])); k++)
            {
                if (known[k].addr7 == addr7)
                {
                    name = known[k].name;
                    break;
                }
            }
            printf("  0x%02X  %s\r\n", addr7, name);
            found_count++;
        }
    }

    if (found_count == 0U)
    {
        printf("  (nothing responded)\r\n");
    }
    else
    {
        printf("  Devices found     : %u\r\n", (unsigned)found_count);
    }
}

static void Report_Devices(void)
{
    bool goodwe;
    RESS_App_GetDeviceStatus(NULL, &goodwe, NULL);

    uint32_t ms = HAL_GetTick();
    uint32_t sec = ms / 1000U;

    printf("\r\n[1] SYSTEM & DEVICE INFO:\r\n");
    printf("  Device ID         : %s\r\n", RESS_DEVICE_ID);
    printf("  Firmware Version  : %s (STM32F407VGT6 @ %lu MHz)\r\n", RESS_FW_VERSION,
           (unsigned long)(HAL_RCC_GetSysClockFreq() / 1000000UL));
    printf("  System Uptime     : %luh %lum %lus (%lu ms)\r\n", (unsigned long)(sec / 3600U),
           (unsigned long)((sec / 60U) % 60U), (unsigned long)(sec % 60U), (unsigned long)ms);
    printf("  Power Meter       : DISABLED\r\n");
    printf("  GoodWe Inverter   : %s (Modbus ID %u)\r\n", goodwe ? "ONLINE" : "OFFLINE", (unsigned)RESS_GOODWE_SLAVE_ID);
    printf("  Sungrow Inverter  : DISABLED\r\n");
    HAL_IWDG_Refresh(&hiwdg);

    /* W25Q16 */
    W25Q16_Handle_t flash;
    uint8_t id[3] = { 0, 0, 0 };
    W25Q16_Init(&flash, &hspi3, FLASH_CS_GPIO_Port, FLASH_CS_Pin);
    if (W25Q16_ReadJedecId(&flash, id) != HAL_OK)
    {
        printf("  W25Q16 Flash      : ERROR (SPI read failed)\r\n");
    }
    else if (id[0] == 0x00U || id[0] == 0xFFU)
    {
        printf("  W25Q16 Flash      : NOT DETECTED (ID=%02X %02X %02X)\r\n", id[0], id[1], id[2]);
    }
    else if (id[0] == W25Q16_JEDEC_MANUFACTURER && id[1] == W25Q16_JEDEC_MEMTYPE)
    {
        printf("  W25Q16 Flash      : OK (Winbond %lu MB, JEDEC: %02X %02X %02X%s)\r\n",
               (unsigned long)(W25Q16_SIZE_BYTES / (1024UL * 1024UL)), id[0], id[1], id[2],
               (id[2] == W25Q16_JEDEC_CAPACITY) ? "" : ", capacity differs from W25Q16");
    }
    else
    {
        printf("  W25Q16 Flash      : UNKNOWN CHIP (JEDEC: %02X %02X %02X)\r\n", id[0], id[1], id[2]);
    }
    HAL_IWDG_Refresh(&hiwdg);

    /* W5500 */
    W5500_Select(W5500_LAN);
    uint8_t ver = getVERSIONR();
    if (ver != 0x04U)
    {
        printf("  W5500 Ethernet    : NOT DETECTED (VERSIONR=0x%02X)\r\n", ver);
    }
    else
    {
        uint8_t ip[4];
        getSIPR(ip);
        printf("  W5500 Ethernet    : OK (Link: %s, IP: %u.%u.%u.%u)\r\n",
               (wizphy_getphylink() == PHY_LINK_ON) ? "UP" : "DOWN", ip[0], ip[1], ip[2], ip[3]);
    }
}

static void Report_Time(void)
{
    DS3231_Time_t t;
    bool valid;
    uint32_t age_s;

    (void)RESS_App_GetTimeInfo(&t, &valid);
    RessTimeSource_t src = RESS_App_GetTimeSource(&age_s);

    printf("\r\n[2] TIME INFO:\r\n");
    if (valid)
    {
        DS3231_Time_t local;
        (void)RESS_App_GetLocalTime(&local);
        printf("  Current Time      : %04u-%02u-%02u %02u:%02u:%02u UTC%s\r\n", (unsigned)local.year,
               (unsigned)local.month, (unsigned)local.date, (unsigned)local.hour,
               (unsigned)local.minute, (unsigned)local.second, RESS_App_TimezoneText());
        printf("  UTC Time          : %04u-%02u-%02u %02u:%02u:%02u\r\n", (unsigned)t.year, (unsigned)t.month,
               (unsigned)t.date, (unsigned)t.hour, (unsigned)t.minute, (unsigned)t.second);
    }
    else
    {
        printf("  Current Time      : (not set)\r\n");
    }

    if (!valid)
    {
        printf("  Time Status       : NOT VALID - Waiting for NTP\r\n");
    }
    else if (src == TIME_SRC_NTP)
    {
        printf("  Time Status       : VALID (Calculated via NTP from ESP32, synced %lu s ago)\r\n", (unsigned long)age_s);
    }
    else if (src == TIME_SRC_RTC)
    {
        printf("  Time Status       : VALID (from the RTC, read %lu s ago; no NTP lately)\r\n", (unsigned long)age_s);
    }
    else
    {
        printf("  Time Status       : VALID (set manually via SETTIME %lu s ago, NO NTP yet)\r\n", (unsigned long)age_s);
    }
    printf("  FatFs FAT Timestamp: 0x%08lX\r\n", (unsigned long)DataLogger_GetFatTime());
}

static void Report_SD(void)
{
    printf("\r\n[3] SD CARD STORAGE (SPI3, shared bus):\r\n");
    bool mounted = DataLogger_CheckCard();

    if (!mounted)
    {
        printf("  Card Status       : NOT DETECTED (check card, FAT32 format, SPI3 wiring)\r\n");
        printf("  Total Capacity    : -\r\n");
    }
    else
    {
        uint32_t mb = (uint32_t)(((uint64_t)SD_SPI_GetSectorCount() * SD_SPI_BLOCK_SIZE) / (1024U * 1024U));
        printf("  Card Status       : MOUNTED\r\n");
        printf("  Total Capacity    : ~%lu MB\r\n", (unsigned long)mb);
    }
    printf("  Log Directory     : %sGWLOG2/\r\n", USERPath);
    printf("  Send Queue        : W25Q128 flash\r\n");
}

static void Report_SDStatus(void)
{
    printf("\r\n[4] SD WRITE STATUS:\r\n");
    printf("  Total Rows Written: %lu rows\r\n", (unsigned long)DataLogger_GetRowsWritten());
    printf("  Log Trigger       : every record interval, from the STM32 clock\r\n");

    printf("\r\n[5] SD TRANSMISSION STATUS (MQTT Store-and-Forward):\r\n");
    printf("  Waiting for MQTT   : %lu record(s) in flash\r\n",
           (unsigned long)FlashQueue_Waiting(FQ_MQTT));
    printf("  Waiting for SD     : %lu record(s) in flash\r\n",
           (unsigned long)FlashQueue_Waiting(FQ_SD));
}

static void Report_Relays(void)
{
    printf("\r\n[6] RELAY OUTPUTS (PA7, PC0):\r\n");
    for (uint8_t ch = 1; ch <= RESS_RELAY_COUNT; ch++)
    {
        printf("  Relay %u (%s)     : %s\r\n", (unsigned)ch, (ch == 1U) ? "PA7" : "PC0", OnOff(Relay_Get(ch)));
    }

    uint8_t mask = Relay_GetMask();
    uint8_t saved = 0;
    int st = Relay_SavedStatus(&saved);

    printf("  Bitmask           : 0x%X\r\n", (unsigned)mask);
    if (st == 0)
    {
        printf("  EEPROM Persistent  : NO SAVED STATE\r\n");
    }
    else if (saved == mask)
    {
        printf("  EEPROM Persistent  : SYNCED\r\n");
    }
    else
    {
        printf("  EEPROM Persistent  : OUT OF SYNC (stored mask=0x%X)\r\n", (unsigned)saved);
    }
}

static volatile bool s_heartbeat_enabled = true;

bool AT_Console_HeartbeatEnabled(void)
{
    return s_heartbeat_enabled;
}

static void Cmd_At(void)
{
    s_heartbeat_enabled = !s_heartbeat_enabled;
    printf("OK heartbeat %s\r\n", s_heartbeat_enabled ? "ON" : "OFF");
}

static void Cmd_Check(void)
{
    printf("\r\n" RULE_THICK);
    printf("              RESS LOGGER - SYSTEM STATUS REPORT\r\n");
    printf(RULE_THICK);
    Print_I2CScan();
    Report_Devices();
    HAL_IWDG_Refresh(&hiwdg);
    Report_Time();
    Report_SD();
    HAL_IWDG_Refresh(&hiwdg);
    Report_SDStatus();
    Report_Relays();
    HAL_IWDG_Refresh(&hiwdg);
    printf("\r\n" RULE_THICK);
}

/* MB <1..3> <hex bytes without CRC>   e.g.  MB 1 11 03 00 6B 00 03 */
static void Cmd_ModbusRaw(const char *args)
{
    char *end = NULL;
    long ch = strtol(args, &end, 10);
    if (end == args || ch < 1 || ch > (long)MB_CHANNELS)
    {
        printf("ERROR: usage: MB <1..3> <hex bytes without CRC>%s", "\r\n");
        return;
    }
    uint8_t tx[64];
    int n = MbCore_BuildRawRequest(end, tx, sizeof(tx));
    if (n < 4)
    {
        printf("ERROR: need slave id, function and data as hex (CRC is added automatically)\r\n");
        return;
    }
    printf("TX (%d bytes, CRC added):", n);
    for (int i = 0; i < n; i++) printf(" %02X", tx[i]);
    printf("\r\n");

    uint8_t rx[128];
    uint16_t rn = 0;
    ModbusStatus_t st = Modbus_RawTransaction((uint8_t)(ch - 1), tx, (uint16_t)n, rx, sizeof(rx), &rn, 500U);
    if (st != MB_OK)
    {
        printf("RX: none (%s)\r\n", Modbus_StatusStr(st));
        return;
    }
    printf("RX (%u bytes):", (unsigned)rn);
    for (uint16_t i = 0; i < rn; i++) printf(" %02X", rx[i]);
    printf("\r\n");
    uint8_t exc = 0;
    MbCoreStatus_t cs = MbCore_CheckResponse(rx, rn, tx[0], tx[1], &exc, NULL, NULL);
    printf("frame: %s", MbCore_StatusStr(cs));
    if (cs == MBC_EXCEPTION) printf(" code %02X", (unsigned)exc);
    printf("\r\n");
}

/* NET: which links are up, their addresses, who carries the data. */
static void Cmd_Net(void)
{
    Eth_Info_t eth;
    Eth_GetInfo(&eth);
    const EspStatus_t *esp = EspWatch_Status();
    const ESP_NetInfo_t *net = ESP_Bridge_NetInfo();

    printf("\r\nCONNECTIONS\r\n");
    if (eth.state == ETH_UP_DHCP || eth.state == ETH_UP_STATIC)
    {
        printf("  Ethernet       : %s, IP %u.%u.%u.%u\r\n", Eth_StateText(eth.state), eth.ip[0], eth.ip[1],
               eth.ip[2], eth.ip[3]);
    }
    else
    {
        printf("  Ethernet       : %s\r\n", Eth_StateText(eth.state));
    }
    if (esp == NULL)
    {
        printf("  ESP32          : NOT ANSWERING (Wi-Fi, 4G and MQTT unknown)\r\n");
        return;
    }
    if (net == NULL)
    {
        printf("  Wi-Fi (router) : %s, %d dBm (the ESP32 firmware does not report its address)\r\n",
               esp->wifi ? "connected" : "NOT connected", (int)esp->rssi);
        printf("  MQTT           : %s\r\n", esp->mqtt ? "connected" : "not connected");
        return;
    }
    if (!net->wifi_enabled)
    {
        printf("  Wi-Fi (router) : OFF (switched off; WIFI ON on the ESP32 console or the web page Settings)\r\n");
    }
    else if (net->wifi_up)
    {
        printf("  Wi-Fi (router) : connected, IP %s, %d dBm\r\n", net->wifi_ip, (int)esp->rssi);
    }
    else
    {
        printf("  Wi-Fi (router) : NOT connected\r\n");
    }
    printf("  Setup Wi-Fi    : IP %s, %u client(s)\r\n", net->ap_ip, (unsigned)esp->ap_clients);
    printf("  4G             : %s\r\n", net->lte);
    printf("  MQTT           : %s\r\n", net->mqtt ? "connected via Wi-Fi" : "not connected");
    printf("  Data goes out over Wi-Fi only for now; Ethernet and 4G carry no data yet.\r\n");
    printf("  Web page       :\r\n");
    if (net->wifi_up) printf("    http://%s   (router Wi-Fi)\r\n", net->wifi_ip);
    printf("    http://%s   (setup Wi-Fi)\r\n", net->ap_ip);
    if (eth.state == ETH_UP_DHCP || eth.state == ETH_UP_STATIC)
    {
        printf("    Ethernet %u.%u.%u.%u: the web page over Ethernet is not built yet\r\n", eth.ip[0], eth.ip[1],
               eth.ip[2], eth.ip[3]);
    }
}

/* "a.b.c.d" -> 4 bytes */
static bool Cmd_ParseIp(const char *text, uint8_t ip[4])
{
    for (uint8_t i = 0U; i < 4U; i++)
    {
        char *end = NULL;
        unsigned long v = strtoul(text, &end, 10);
        if (end == text || v > 255UL || (i < 3U && *end != '.') || (i == 3U && *end != '\0')) return false;
        ip[i] = (uint8_t)v;
        text = end + 1;
    }
    return true;
}

/* ETH | ETH DHCP | ETH STATIC ip mask gw [dns] | ETH FALLBACK ip mask gw [dns] */
static void Cmd_Eth(const char *args)
{
    while (*args == ' ') args++;
    if (*args == '\0')
    {
        Eth_Print();
        return;
    }
    if (strcmp(args, "RAW OFF") == 0 || strcmp(args, "RAW ON") == 0)
    {
        Eth_SetRaw(args[4] == 'O' && args[5] == 'N');
        printf("Raw frame socket %s.\r\n", args[5] == 'N' ? "on" : "off");
        return;
    }
    Eth_Config_t cfg;
    Eth_GetConfig(&cfg);
    bool ok = true;
    if (strcmp(args, "DHCP") == 0)
    {
        Eth_ConfigDefaults(&cfg);       /* DHCP, no fallback address */
    }
    else if (strncmp(args, "STATIC ", 7) == 0 || strncmp(args, "FALLBACK ", 9) == 0)
    {
        char text[80];
        char *part[4] = { NULL, NULL, NULL, NULL };
        bool is_static = (args[0] == 'S');
        snprintf(text, sizeof(text), "%s", args + (is_static ? 7 : 9));
        char *save = NULL;
        uint8_t n = 0U;
        for (char *p = strtok_r(text, " ", &save); p != NULL && n < 4U; p = strtok_r(NULL, " ", &save)) part[n++] = p;
        Eth_Config_t next;
        Eth_ConfigDefaults(&next);
        next.mode = is_static ? ETH_MODE_STATIC : ETH_MODE_DHCP;
        ok = n >= 3U && Cmd_ParseIp(part[0], next.ip) && Cmd_ParseIp(part[1], next.mask) &&
             Cmd_ParseIp(part[2], next.gw) && (n < 4U || Cmd_ParseIp(part[3], next.dns));
        if (ok && n < 4U) memcpy(next.dns, next.gw, 4);      /* most routers also answer DNS */
        cfg = next;
    }
    else
    {
        ok = false;
    }
    const char *why = "usage: ETH DHCP | ETH STATIC ip mask gw [dns] | ETH FALLBACK ip mask gw [dns]";
    if (ok && Eth_SetConfig(&cfg, &why))
    {
        printf("Ethernet setting stored.\r\n");
        Eth_Print();
    }
    else
    {
        printf("ERROR: %s\r\n", why);
    }
}

static void Cmd_Help(void)
{
    printf("\r\nSTM32 console commands (type the word and press Enter, upper or lower case):\r\n");
    printf("\r\n Network\r\n");
    printf("  NET        which links are up (Wi-Fi, Ethernet, 4G), their IP addresses, who carries the data\r\n");
    printf("  ETH        Ethernet status: state, IP, mask, gateway, DNS, MAC\r\n");
    printf("  ETH DHCP                         get the address from the router (no fixed address)\r\n");
    printf("  ETH STATIC ip mask gw [dns]      fixed address only, e.g. ETH STATIC 192.168.1.50 255.255.255.0 192.168.1.1\r\n");
    printf("  ETH FALLBACK ip mask gw [dns]    router first, this address if the router does not answer\r\n");
    printf("  ETH RAW ON | ETH RAW OFF  (debug) the raw socket that feeds the ESP32 bridge; OFF stops the ESP32 Ethernet\r\n");
    printf("  ESPRESET   reset the ESP32 now        ESPAUTO 0|1   automatic ESP32 reset off / on\r\n");
    printf("\r\n Status and errors\r\n");
    printf("  ERR        (or HEALTH) last restart cause, active error codes, recording and ESP32 status\r\n");
    printf("  ERR CLEAR  clear the error history\r\n");
    printf("  CHECK      full report: I2C scan, devices, time, SD card, W5500, relays\r\n");
    printf("  AT         switch the 1 Hz sensor print on / off\r\n");
    printf("\r\n Data and devices\r\n");
    printf("  IO         board analog and digital inputs        METER   power meter values\r\n");
    printf("  INV        GoodWe inverter values                 LOG     record one row now\r\n");
    printf("  RELAY n s  set relay n (1..2) to s (0 or 1)\r\n");
    printf("  SDCOPY ALL copy every record held in flash to the SD card\r\n");
    printf("  MB n hex   raw Modbus request on RS485 channel n (1..3), the CRC is added      MBTEST   Modbus self-test\r\n");
    printf("\r\n Time\r\n");
    printf("  SETTIME YYYY-MM-DD HH:MM:SS   set the clock in local time (normally it comes from the ESP32)\r\n");
    printf("\r\n  HELP or ?  this list.  The ESP32 has its own console on its USB port: type HELP there.\r\n");
}

static void Dispatch(char *line)
{
    /* trim leading/trailing whitespace in place */
    while (*line == ' ' || *line == '\t')
    {
        line++;
    }
    size_t len = strlen(line);
    while (len > 0U && (line[len - 1U] == ' ' || line[len - 1U] == '\t'))
    {
        line[--len] = '\0';
    }
    if (len == 0U)
    {
        return;
    }

    for (size_t i = 0; i < len; i++)
    {
        line[i] = (char)toupper((unsigned char)line[i]);
    }

    if (strcmp(line, "AT") == 0)
    {
        Cmd_At();
    }
    else if (strcmp(line, "CHECK") == 0)
    {
        Cmd_Check();
    }
    else if (strcmp(line, "MBTEST") == 0)
    {
        printf("Modbus core self-test: %s\r\n", MbCore_SelfTest() ? "PASS" : "FAIL");
    }
    else if (strncmp(line, "MB ", 3) == 0)
    {
        Cmd_ModbusRaw(line + 3);
    }
    else if (strcmp(line, "ERR") == 0 || strcmp(line, "HEALTH") == 0)
    {
        (void)DataLogger_CheckCard(); /* so the SD line shows the card's state now */
        printf("\r\nSTM32 last restart: %s\r\n", ResetCause_Text());
        Health_Print();
        RESS_App_PrintLink();
        EspWatch_Print();
    }
    else if (strcmp(line, "ESPRESET") == 0)
    {
        EspWatch_Reset("console command");
    }
    else if (strcmp(line, "ESPAUTO 0") == 0 || strcmp(line, "ESPAUTO 1") == 0)
    {
        EspWatch_SetAuto(line[8] == '1');
        printf("ESP32 auto reset %s\r\n", line[8] == '1' ? "ON" : "OFF");
    }
    else if (strcmp(line, "SDCOPY ALL") == 0)
    {
        if (FlashQueue_Ready())
        {
            FlashQueue_CopyAllToSd();
            printf("Copying every record still in flash to the SD card. ERR shows \"copying everything\" until it is done.\r\n");
        }
        else
        {
            printf("ERROR: flash queue not available\r\n");
        }
    }
    else if (strcmp(line, "ERR CLEAR") == 0)
    {
        Health_Clear();
        printf("OK\r\n");
    }
    else if (strcmp(line, "NET") == 0)
    {
        Cmd_Net();
    }
    else if (strcmp(line, "ETH") == 0 || strncmp(line, "ETH ", 4) == 0)
    {
        Cmd_Eth(line + 3);
    }
    else if (strcmp(line, "IO") == 0)
    {
        RESS_IO_Print();
    }
    else if (strcmp(line, "METER") == 0)
    {
        RESS_App_PrintMeter();
    }
    else if (strcmp(line, "INV") == 0)
    {
        RESS_App_PrintInverters();
    }
    else if (strncmp(line, "RELAY", 5) == 0)
    {
        unsigned ch, st;
        if (sscanf(line + 5, "%u %u", &ch, &st) == 2 && ch >= 1U && ch <= 4U && st <= 1U)
        {
            (void)RESS_App_SetRelay((uint8_t)ch, st != 0U);
        }
        else
        {
            printf("ERROR: usage: RELAY <1..2> <0|1>%s", "\r\n");
        }
    }
    else if (strcmp(line, "LOG") == 0)
    {
        RESS_App_LogNow();
    }
    else if (strncmp(line, "SETTIME", 7) == 0)
    {
        unsigned y, mo, d, h, mi, s;
        if (sscanf(line + 7, "%u-%u-%u %u:%u:%u", &y, &mo, &d, &h, &mi, &s) == 6)
        {
            (void)RESS_App_SetLocalTime((uint16_t)y, (uint8_t)mo, (uint8_t)d, (uint8_t)h, (uint8_t)mi, (uint8_t)s);
        }
        else
        {
            printf("ERROR: usage: SETTIME YYYY-MM-DD HH:MM:SS\r\n");
        }
    }
    else if ((strcmp(line, "HELP") == 0) || (strcmp(line, "?") == 0))
    {
        Cmd_Help();
    }
    else
    {
        printf("ERROR: unknown command '%s' (try HELP)\r\n", line);
    }
}

void AT_Console_Process(void)
{
    uint8_t byte;
    bool got_byte = false;

    while (RingBuf_Pop(&byte))
    {
        got_byte = true;
        if (byte == '\r' || byte == '\n')
        {
            if (s_line_len > 0U)
            {
                s_line_buf[s_line_len] = '\0';
                Dispatch(s_line_buf);
                s_line_len = 0U;
            }
        }
        else if (s_line_len < (LINE_BUF_SIZE - 1U))
        {
            s_line_buf[s_line_len++] = (char)byte;
        }
        else
        {
            /* line too long -- drop it and resync on next terminator */
            s_line_len = 0U;
        }
    }

    /* Some terminals send raw text with no CR/LF at all -- if a line has
     * been sitting unterminated for a while with no new bytes arriving,
     * treat the pause as the terminator instead of waiting forever. */
    if (!got_byte && s_line_len > 0U && (HAL_GetTick() - s_last_rx_tick) >= IDLE_FLUSH_MS)
    {
        s_line_buf[s_line_len] = '\0';
        Dispatch(s_line_buf);
        s_line_len = 0U;
    }
}
