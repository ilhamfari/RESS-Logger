#pragma once

#include <Arduino.h>
#include "modbus_config.h"
#include "nvs_config.h"

// Health of this gateway: heartbeat to the STM32 (which resets the ESP32 when it
// stops), a status line every minute and the ERR serial command.
namespace GatewayStatus {

void init(SystemConfig &cfg, const ModbusSystemConfig &modbus);
void process();  // from loop(): heartbeat, status line, serial command
void tick();     // heartbeat only: call from long blocking work
void notePublish(bool ok, uint32_t seq);
void printConnections();   // console NET: which links are up, their addresses, who carries the data
const char *resetReasonText();

}  // namespace GatewayStatus
