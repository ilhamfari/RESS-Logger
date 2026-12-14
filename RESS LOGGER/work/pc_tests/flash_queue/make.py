"""Copy the real queue sources and write minimal stand-ins for the HAL headers."""
import shutil
from pathlib import Path

ROOT = str(Path(__file__).resolve().parents[3] / 'Core') + '/'
for f in ('Src/flash_queue.c', 'Inc/flash_queue.h', 'Inc/w25q16.h', 'Inc/ress_snapshot.h',
          'Inc/configurable_modbus.h'):
    shutil.copy(ROOT + f, f.split('/')[1])

stubs = {
    'main.h': '''#pragma once
#include <stdint.h>
typedef int GPIO_TypeDef;
typedef int SPI_HandleTypeDef;
typedef enum { HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
#define FLASH_CS_GPIO_Port ((GPIO_TypeDef *)0)
#define FLASH_CS_Pin 0
uint32_t HAL_GetTick(void);
void HAL_Delay(uint32_t ms);
''',
    'spi.h': '#pragma once\n#include "main.h"\nextern SPI_HandleTypeDef hspi3;\n',
    'iwdg.h': '#pragma once\nextern int hiwdg;\nstatic inline void HAL_IWDG_Refresh(int *h) { (void)h; }\n',
    'health.h': '#pragma once\ntypedef enum { HC_FLASH = 3 } HealthComp_t;\nvoid Health_Report(HealthComp_t c, int reason, const char *detail);\n',
    'ress_config.h': '#pragma once\n',
    'ress_util.h': '#pragma once\n#define RESS_LOG(tag, ...) do { } while (0)\n',
    'ds3231.h': '''#pragma once
#include <stdint.h>
typedef struct { uint16_t year; uint8_t month, date, hour, minute, second; } DS3231_Time_t;
''',
    'inverters.h': '#pragma once\ntypedef struct { int x; } GoodWe_Data_t;\ntypedef struct { int x; } Inverter_Data_t;\n',
    'power_meter.h': '#pragma once\ntypedef struct { int x; } PowerMeter_Data_t;\n',
    'modbus_master.h': '#pragma once\n#include <stdint.h>\ntypedef int ModbusFormat_t;\n',
}
for name, text in stubs.items():
    open(name, 'w').write(text)
