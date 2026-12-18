"""Copy the real Ethernet module and write stand-ins for the HAL and the W5500 port."""
import shutil
from pathlib import Path

CORE = str(Path(__file__).resolve().parents[3] / 'Core') + '/'
for f in ('Inc/eth_raw.h', 'Src/eth_raw.c', 'Inc/eth_bridge.h', 'Src/eth_bridge.c', 'Inc/ethernet.h', 'Inc/eth_config.h', 'Inc/trace.h', 'Inc/settings_store.h', 'Src/ethernet.c'):
    shutil.copy(CORE + f, f.split('/')[1])

stubs = {
    'main.h': '''#pragma once
#include <stdint.h>
#include <stddef.h>
uint32_t HAL_GetTick(void);
uint32_t HAL_GetUIDw0(void);
uint32_t HAL_GetUIDw1(void);
uint32_t HAL_GetUIDw2(void);
''',
    'w5500_port.h': '''#pragma once
#include "main.h"
#include "wizchip_conf.h"
typedef enum { W5500_LAN = 0, W5500_COUNT } W5500_Instance_t;
void W5500_Select(W5500_Instance_t inst);
uint8_t W5500_HardInit(W5500_Instance_t inst, const wiz_NetInfo *net);
void W5500_BeginBusy(void);
#include <stdbool.h>
bool W5500_RawOpen(void);
void W5500_RawClose(void);
int W5500_RawRead(uint8_t *buf, uint16_t capacity, uint16_t *backlog);
bool W5500_RawWrite(const uint8_t *frame, uint16_t len);
''',
    'iwdg.h': '#pragma once\nextern int hiwdg;\nstatic inline void HAL_IWDG_Refresh(int *h) { (void)h; }\n',
    'health.h': '''#pragma once
typedef enum { HC_ETH = 6 } HealthComp_t;
void Health_Report(HealthComp_t c, unsigned reason, const char *detail);
void Health_Ok(HealthComp_t c);
''',
    'ress_util.h': '''#pragma once
#include <stdio.h>
#define RESS_LOG(tag, ...) do { } while (0)
''',
}
for name, text in stubs.items():
    open(name, 'w').write(text)
