"""Copy the real STM32 sources and write stand-ins for HAL, FatFs and other modules."""
import shutil
from pathlib import Path

ROOT = str(Path(__file__).resolve().parents[3] / 'Core') + '/'
FILES = ('Inc/ress_app.h', 'Inc/ds3231.h', 'Inc/datalogger.h', 'Inc/esp_bridge.h', 'Inc/esp_watch.h',
         'Inc/flash_queue.h', 'Inc/w25q16.h', 'Inc/settings_store.h', 'Inc/at24c256.h',
         'Inc/configurable_modbus.h', 'Inc/modbus_master.h', 'Inc/modbus_core.h', 'Inc/ress_snapshot.h',
         'Inc/ress_config.h', 'Inc/eth_bridge.h', 'Src/eth_bridge.c', 'Inc/eth_config.h', 'Inc/trace.h', 'Inc/ress_sensors.h', 'Inc/ads1115.h', 'Src/ress_sensors.c', 'Src/ads1115.c',
         'Src/ress_app.c', 'Src/ds3231.c', 'Src/datalogger.c', 'Src/esp_bridge.c',
         'Src/flash_queue.c', 'Src/settings_store.c', 'Src/configurable_modbus.c', 'Src/modbus_core.c')
for f in FILES:
    shutil.copy(ROOT + f, f.split('/')[1])

stubs = {
    'main.h': '''#pragma once
#include <stdint.h>
#include <stddef.h>
typedef int GPIO_TypeDef;
typedef int SPI_HandleTypeDef;
typedef struct { void *Instance; int State; } I2C_HandleTypeDef;
typedef enum { HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
typedef struct { struct { uint32_t BaudRate; } Init; uint32_t ErrorCode; } UART_HandleTypeDef;
#define HAL_UART_ERROR_NONE 0
#define USART2_IRQn 38
#define I2C_MEMADD_SIZE_8BIT 1
#define I2C_MEMADD_SIZE_16BIT 2
#define FLASH_CS_GPIO_Port ((GPIO_TypeDef *)0)
#define FLASH_CS_Pin 0
#define __HAL_UART_CLEAR_OREFLAG(h) ((void)(h))
static inline void HAL_NVIC_SetPriority(int a, int b, int c) { (void)a; (void)b; (void)c; }
static inline void HAL_NVIC_EnableIRQ(int a) { (void)a; }
uint32_t HAL_GetTick(void);
void HAL_Delay(uint32_t ms);
HAL_StatusTypeDef HAL_I2C_IsDeviceReady(I2C_HandleTypeDef *h, uint16_t a, uint32_t trials, uint32_t t);
HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t size, uint8_t *d, uint16_t n, uint32_t t);
HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *h, uint16_t a, uint16_t mem, uint16_t size, uint8_t *d, uint16_t n, uint32_t t);
HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *h);
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *h, const uint8_t *d, uint16_t n, uint32_t t);
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *h, uint8_t *d, uint16_t n);
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *h);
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
    'usart.h': '#pragma once\n#include "main.h"\nextern UART_HandleTypeDef huart1, huart2, huart3, huart6;\n',
    'iwdg.h': '#pragma once\nextern int hiwdg;\nstatic inline void HAL_IWDG_Refresh(int *h) { (void)h; }\n',
    'health.h': '''#pragma once
#include <stdint.h>
typedef enum { HC_RTC = 1, HC_EEPROM, HC_FLASH, HC_SD, HC_ADS, HC_MB1 = 6 } HealthComp_t;
void Health_Init(void);
void Health_BootProbe(void);
void Health_Report(HealthComp_t c, int reason, const char *detail);
void Health_Ok(HealthComp_t c);
''',
    'ress_util.h': '''#pragma once
#include <stdio.h>
#include <stdint.h>
#include "main.h"
#define RESS_LOG(tag, fmt, ...) do { if (getenv("LOG")) printf("%s " fmt "\\n", tag, ##__VA_ARGS__); } while (0)
#include <stdlib.h>
static inline int RESS_FmtFixed(char *b, size_t n, float v, uint8_t d) { return snprintf(b, n, "%.*f", d, (double)v); }
''',
    'inverters.h': '''#pragma once
#include <stddef.h>
typedef struct { int x; } GoodWe_Data_t;
typedef struct { int x; } Inverter_Data_t;
#define GOODWE_FIELD_COUNT 41U
static inline int GoodWe_FormatFields(char *b, size_t n, const GoodWe_Data_t *g) { (void)b; (void)n; (void)g; return -1; }
''',
    'power_meter.h': '#pragma once\ntypedef struct { int x; } PowerMeter_Data_t;\n',
    'relay.h': '''#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline void Relay_Init(void) {}
static inline uint8_t Relay_GetMask(void) { return 0; }
static inline bool Relay_Get(uint8_t c) { (void)c; return false; }
static inline bool Relay_SetAndSave(uint8_t c, bool on) { (void)c; (void)on; return true; }
''',
    'sd_spi.h': '''#pragma once
#include <stdbool.h>
#include <stdint.h>
#define SD_SPI_BLOCK_SIZE 512
static inline bool SD_SPI_Init(void) { return true; }
static inline bool SD_SPI_ReadBlocks(uint8_t *d, uint32_t s, uint32_t n) { (void)d; (void)s; (void)n; return true; }
''',
    'fatfs.h': '''#pragma once
#include <stdint.h>
typedef unsigned int UINT;
typedef enum { FR_OK, FR_DISK_ERR, FR_EXIST = 8, FR_INVALID_PARAMETER = 19 } FRESULT;
typedef struct { int file; uint32_t pos; } FIL;
typedef int FATFS;
extern FATFS USERFatFS;
extern char USERPath[4];
#define FA_READ 1
#define FA_WRITE 2
#define FA_OPEN_ALWAYS 16
FRESULT f_mount(FATFS *fs, const char *path, int opt);
FRESULT f_mkdir(const char *path);
FRESULT f_open(FIL *f, const char *path, int mode);
FRESULT f_lseek(FIL *f, uint32_t pos);
FRESULT f_read(FIL *f, void *d, UINT n, UINT *br);
FRESULT f_write(FIL *f, const void *d, UINT n, UINT *bw);
FRESULT f_sync(FIL *f);
FRESULT f_close(FIL *f);
uint32_t f_size(FIL *f);
''',
}
for name, text in stubs.items():
    open(name, 'w').write(text)
