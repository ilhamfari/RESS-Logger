/**
  * @file    esp_bridge.h
  * @brief   STM32 <-> ESP32-S3 link on USART2 (115200 8N1).
  *          Frames: '$' <payload> '*' <XX> "\r\n", XX = two hex digits,
  *          XOR of every character between '$' and '*'.
  *
  *   ESP32 -> STM32:  $STAT,ESP,<up>,<reset>,<wifi>,<rssi>,<mqtt>,<ap>,<ota>,<heap>,
  *                             <pubage>,<interval>,<fw>      heartbeat, every 10 s
  *                    $CMD,RELAY,<ch>,<s>  set relay ch(1..4) to s(0/1)
  *                    $CMD,GOODWE,<s>      enable/disable GoodWe acquisition
  *                    $CMD,INV,<a>         inverter power: 0=off 1=on 2=restart
  *                    $ACK,TELE,<seq>,SUCCESS  MQTT PUBACK received
  *   STM32 -> ESP32:  $DATA,BEGIN|GWID|GWSTATUS|GWDC|GWAC1|GWAC2|GWENERGY|GWHEALTH|RELAY|END,...
  *                    $ACK,STAT,<config revision>,<data waiting>,<resets>
  *                    $ACK,RELAY,<ch>,<s>
  *                    $ACK,INV,<a>,<mode>             mode=standby|on_grid|fault|unknown
  *                    $ERR,INV,<a>,<reason>,<detail>  reason=INVALID|OFFLINE|EXC|TIMEOUT|VERIFY
  *                    $ERR,<what>,<reason>
  *
  *   Backup of the ESP32's settings in the EEPROM, and reading the setup back
  *   (a replaced ESP32; see ESP32/src/restore.cpp). All are stop-and-wait:
  *                    $CMD,BKPUT,<id>,<len>,<crc>,<stamp>   start a copy (invalidates the old one)
  *                    $CMD,BKDAT,<id>,<offset>,<hex>        up to 96 bytes
  *                    $CMD,BKEND,<id>                       verify and make it valid
  *                    $CMD,BKINFO,<id>      -> $BKI,<id>,<len>,<crc>,<stamp>   (len 0: none)
  *                    $CMD,BKRD,<id>,<off>  -> $BKD,<id>,<off>,<hex>
  *                    $CMD,CFGINFO          -> $CFGR,INFO,<revision>,<points>  (0: no setup)
  *                    $CMD,CFGGET,<slot>    -> $CFGR,DEV, $CFGR,PT (each point), $CFGR,END
  *                    $CMD,IOGET            -> $CFGR,IO (6 inputs), $CFGR,IOEND
  *
  *   The STM32 decides when to record and pushes each queued record as a DATA
  *   block, one at a time, waiting for $ACK,TELE.
  *
  *   RX is interrupt driven (1 byte at a time into a ring buffer), TX is a
  *   short blocking transmit (a frame is ~10 ms at 115200).
  */

#ifndef ESP_BRIDGE_H
#define ESP_BRIDGE_H

#include "main.h"
#include "ress_snapshot.h"
#include "configurable_modbus.h"
#include "esp_watch.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    /** ESP32 heartbeat. */
    void (*on_stat)(const EspStatus_t *status);
    /** A new Modbus setup was accepted. */
    void (*on_config_applied)(void);
    /** Apply a relay command; return the resulting state, or -1 if invalid. */
    int  (*on_cmd_relay)(uint8_t channel, uint8_t state);
    void (*on_cmd_goodwe)(bool enabled);
    /** Blocking inverter power control (0=off, 1=on, 2=restart). */
    void (*on_cmd_inv)(uint8_t action, CM_CtrlResult_t *res);
    void (*on_ack_tele)(uint32_t seq, bool success);
    /** Apply time synchronization; return true if accepted. */
    bool (*on_cmd_time)(uint16_t year, uint8_t month, uint8_t date,
                        uint8_t hour, uint8_t minute, uint8_t second, uint32_t epoch);
} ESP_Handlers_t;

void ESP_Bridge_Init(UART_HandleTypeDef *huart, const ESP_Handlers_t *handlers);

/** Main-loop hook: assemble received bytes into frames and dispatch them. */
void ESP_Bridge_Process(void);

/** Ask the ESP32 for the NTP time ($REQ,TIME); it replies with $CMD,TIME. */
bool ESP_Bridge_SendReqTime(void);

/** Send one complete GoodWe batch. Invalid values are transmitted as NA. */
bool ESP_Bridge_SendSnapshot(const RessSnapshot_t *snap);

/** Answer to a heartbeat. */
bool ESP_Bridge_SendStatAck(uint32_t revision, bool data_waiting, uint32_t resets);

#ifdef __cplusplus
}
#endif

#endif /* ESP_BRIDGE_H */
