"""Copy the real sources of both chips and write stand-ins for HAL and Arduino."""
import os
import shutil
from pathlib import Path

ROOT = str(Path(__file__).resolve().parents[3]) + '/'
os.makedirs('stm', exist_ok=True)
os.makedirs('esp', exist_ok=True)

for f in ('Inc/esp_bridge.h', 'Inc/esp_watch.h', 'Inc/configurable_modbus.h', 'Inc/modbus_master.h',
          'Inc/modbus_core.h', 'Inc/ress_snapshot.h', 'Inc/flash_queue.h', 'Inc/w25q16.h',
          'Inc/settings_store.h', 'Inc/eth_config.h', 'Inc/trace.h', 'Inc/at24c256.h', 'Inc/ress_sensors.h', 'Inc/ads1115.h',
          'Src/ress_sensors.c', 'Src/ads1115.c', 'Inc/eth_bridge.h', 'Src/eth_bridge.c',
          'Src/esp_bridge.c', 'Src/configurable_modbus.c', 'Src/settings_store.c',
          'Src/flash_queue.c', 'Src/modbus_core.c'):
    shutil.copy(ROOT + 'Core/' + f, 'stm/' + f.split('/')[1])
for f in ('include/modbus_config.h', 'include/stm32_uart.h', 'src/modbus_config.cpp', 'src/stm32_uart.cpp',
          'include/io_config.h', 'src/io_config.cpp', 'include/config.h', 'include/nvs_config.h',
          'src/nvs_config.cpp', 'include/backup_blob.h', 'src/backup_blob.cpp', 'include/restore.h',
          'include/restore_logic.h', 'src/restore.cpp', 'include/eth_frames.h', 'src/eth_frames.cpp'):
    shutil.copy(ROOT + 'ESP32/' + f, 'esp/' + f.split('/')[1])

stm = {
    'main.h': '''#pragma once
#include <stdint.h>
#include <stddef.h>
typedef int GPIO_TypeDef;
typedef int SPI_HandleTypeDef;
typedef int I2C_HandleTypeDef;
typedef enum { HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
typedef struct { struct { uint32_t BaudRate; } Init; uint32_t ErrorCode; } UART_HandleTypeDef;
#define HAL_UART_ERROR_NONE 0
#define USART2_IRQn 38
#define FLASH_CS_GPIO_Port ((GPIO_TypeDef *)0)
#define FLASH_CS_Pin 0
#define __HAL_UART_CLEAR_OREFLAG(h) ((void)(h))
static inline void HAL_NVIC_SetPriority(int a, int b, int c) { (void)a; (void)b; (void)c; }
static inline void HAL_NVIC_EnableIRQ(int a) { (void)a; }
uint32_t HAL_GetTick(void);
void HAL_Delay(uint32_t ms);
HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *h);
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *h, const uint8_t *d, uint16_t n, uint32_t t);
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *h, uint8_t *d, uint16_t n);
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *h);
#define I2C_MEMADD_SIZE_8BIT 1
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t size, uint8_t *d, uint16_t n, uint32_t t);
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t size, uint8_t *d, uint16_t n, uint32_t t);
typedef enum { GPIO_PIN_RESET, GPIO_PIN_SET } GPIO_PinState;
#define DI1_GPIO_Port ((GPIO_TypeDef *)0)
#define DI1_Pin 0x20
#define DI2_GPIO_Port ((GPIO_TypeDef *)0)
#define DI2_Pin 0x40
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin);
typedef struct { volatile uint32_t BKP0R, BKP1R, BKP2R, BKP3R, BKP4R; } RTC_TypeDef;
typedef struct { volatile uint32_t CR; } PWR_TypeDef;
extern RTC_TypeDef fake_rtc;
extern PWR_TypeDef fake_pwr;
#define RTC (&fake_rtc)
#define PWR (&fake_pwr)
#define PWR_CR_DBP 0x100U
#define __HAL_RCC_PWR_CLK_ENABLE() ((void)0)
#define __disable_irq() ((void)0)
#define __enable_irq() ((void)0)
''',
    'spi.h': '#pragma once\n#include "main.h"\nextern SPI_HandleTypeDef hspi3;\n',
    'i2c.h': '#pragma once\n#include "main.h"\nextern I2C_HandleTypeDef hi2c1;\n',
    'iwdg.h': '#pragma once\nextern int hiwdg;\nstatic inline void HAL_IWDG_Refresh(int *h) { (void)h; }\n',
    'health.h': '''#pragma once
typedef enum { HC_EEPROM = 2, HC_FLASH = 3, HC_ADS = 5, HC_MB1 = 6 } HealthComp_t;
void Health_Report(HealthComp_t c, int reason, const char *detail);
void Health_Ok(HealthComp_t c);
''',
    'ress_config.h': '#pragma once\n#define RESS_ESP_BAUD 460800UL\n#define RESS_RELAY_COUNT 2U\n',
    'ress_util.h': '''#pragma once
#include <stdio.h>
#include <stdint.h>
#define RESS_LOG(tag, ...) do { } while (0)
static inline int RESS_FmtFixed(char *b, size_t n, float v, uint8_t d) { return snprintf(b, n, "%.*f", d, (double)v); }
''',
    'ds3231.h': '''#pragma once
#include <stdint.h>
typedef struct { uint16_t year; uint8_t month, date, hour, minute, second; } DS3231_Time_t;
''',
    'inverters.h': '''#pragma once
#include <stddef.h>
typedef struct { int x; } GoodWe_Data_t;
typedef struct { int x; } Inverter_Data_t;
#define GOODWE_FIELD_COUNT 41U
static inline int GoodWe_FormatFields(char *b, size_t n, const GoodWe_Data_t *g) { (void)b; (void)n; (void)g; return -1; }
''',
    'power_meter.h': '#pragma once\ntypedef struct { int x; } PowerMeter_Data_t;\n',
}
for name, text in stm.items():
    open('stm/' + name, 'w').write(text)

esp = {
    'Arduino.h': '''#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <string>
#define SERIAL_8N1 0
uint32_t millis();
void delay(uint32_t ms);
static inline void feedLoopWDT() {}
static inline size_t strlcpy(char *d, const char *s, size_t n)
{
    size_t len = strlen(s);
    if (n) { size_t c = len < n - 1 ? len : n - 1; memcpy(d, s, c); d[c] = 0; }
    return len;
}
struct String : std::string {
    using std::string::string;
    String() = default;
    String(const std::string &s) : std::string(s) {}
    String(unsigned v) : std::string(std::to_string(v)) {}
};
struct FakeConsole {
    void printf(const char *f, ...) {}
    void println(const char *) {}
    void println() {}
};
struct FakeLink {
    void setRxBufferSize(size_t) {}
    void begin(uint32_t, int, int, int) {}
    int available();
    int read();
    size_t write(const uint8_t *d, size_t n);
};
extern FakeConsole Serial;
extern FakeLink Serial1;
''',
    'Preferences.h': '''#pragma once
#include <map>
#include <string>
#include <string.h>
#include <stdint.h>
/* The NVS in RAM: forgetting it (g_nvs.kv.clear()) is a new ESP32. */
struct FakeNvs { std::map<std::string, std::string> kv; };
extern FakeNvs g_nvs;
struct Preferences {
    bool begin(const char *, bool) { return true; }
    void clear() {}
    void end() {}
    bool isKey(const char *k) { return g_nvs.kv.count(k) != 0; }
    size_t putString(const char *k, const char *v) { g_nvs.kv[k] = v; return strlen(v); }
    size_t getString(const char *k, char *out, size_t n) {
        auto it = g_nvs.kv.find(k);
        if (it == g_nvs.kv.end()) return 0;
        size_t c = it->second.size() < n - 1 ? it->second.size() : n - 1;
        memcpy(out, it->second.data(), c); out[c] = 0;
        return c;
    }
    template <class T> size_t put(const char *k, T v) { g_nvs.kv[k] = std::string((const char *)&v, sizeof(T)); return sizeof(T); }
    template <class T> T get(const char *k, T d) {
        auto it = g_nvs.kv.find(k);
        if (it == g_nvs.kv.end()) return d;
        T v; memcpy(&v, it->second.data(), sizeof(T)); return v;
    }
    size_t putBool(const char *k, bool v) { return put<uint8_t>(k, v); }
    bool getBool(const char *k, bool d) { return get<uint8_t>(k, d) != 0; }
    size_t putUChar(const char *k, uint8_t v) { return put<uint8_t>(k, v); }
    uint8_t getUChar(const char *k, uint8_t d) { return get<uint8_t>(k, d); }
    size_t putShort(const char *k, int16_t v) { return put<int16_t>(k, v); }
    int16_t getShort(const char *k, int16_t d) { return get<int16_t>(k, d); }
    size_t putUShort(const char *k, uint16_t v) { return put<uint16_t>(k, v); }
    uint16_t getUShort(const char *k, uint16_t d) { return get<uint16_t>(k, d); }
    size_t putUInt(const char *k, uint32_t v) { return put<uint32_t>(k, v); }
    uint32_t getUInt(const char *k, uint32_t d) { return get<uint32_t>(k, d); }
};
''',
    'LittleFS.h': '''#pragma once
#include <map>
#include <string>
#include <string.h>
struct File {
    std::string *data = nullptr; size_t pos = 0;
    explicit operator bool() const { return data != nullptr; }
    size_t read(uint8_t *out, size_t n) { size_t c = data->size() - pos; if (n < c) c = n; memcpy(out, data->data() + pos, c); pos += c; return c; }
    size_t write(const uint8_t *in, size_t n) { data->append((const char *)in, n); return n; }
    void close() {}
};
struct FakeFS {
    std::map<std::string, std::string> files;
    bool begin(bool) { return true; }
    bool exists(const char *p) { return files.count(p) != 0; }
    File open(const char *p, const char *mode) { File f; if (mode[0] == 'w') files[p].clear(); else if (!exists(p)) return f; f.data = &files[p]; return f; }
    bool rename(const char *a, const char *b) { files[b] = files[a]; files.erase(a); return true; }
};
extern FakeFS LittleFS;
''',
    'inv_control.h': '#pragma once\n#include <stdint.h>\nstruct InverterControl { static void onStm32Result(uint8_t, bool, const char *, const char *) {} };\n',
}
for name, text in esp.items():
    open('esp/' + name, 'w').write(text)
