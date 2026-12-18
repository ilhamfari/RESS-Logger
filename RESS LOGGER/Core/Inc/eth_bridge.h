/**
  * @file    eth_bridge.h
  * @brief   Ethernet frame bridge, STM32 side (stage 2).
  *          The W5500 hands over raw frames (MACRAW). The ones meant for the ESP32 go
  *          over the UART; the ESP32 gets its own MAC address and IP stack and
  *          sends its frames back the same way. This file holds the parts that need
  *          no hardware: which frames to pass on, and the counters.
  *
  *          The ESP32 tells us its MAC address with $CMD,NETMAC,<12 hex digits> in
  *          every heartbeat. Without a recent one nothing is passed on, so an ESP32
  *          that does not know the bridge, or one that is off, costs no UART time.
  */
#ifndef ETH_BRIDGE_H
#define ETH_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>

#define ETH_BRIDGE_MAX_FRAME    1514U   /* without the CRC */
#define ETH_BRIDGE_MIN_FRAME    14U
#define ETH_BRIDGE_MAC_TIMEOUT  35000U  /* ms; the heartbeat comes every 10 s */

typedef struct
{
    uint32_t to_esp;        /* frames passed to the ESP32 */
    uint32_t ignored;       /* frames the filter held back (while the bridge is active) */
    uint32_t esp_fail;      /* could not send to the ESP32 */
    uint32_t from_esp;      /* frames received from the ESP32 */
    uint32_t to_wire;       /* of those, sent on the cable */
    uint32_t wire_fail;     /* of those, not sent (no cable, chip busy, bad size) */
    uint32_t bad_frame;     /* a frame from the ESP32 with broken hex or a wrong size */
    uint32_t seen_for_esp;  /* diagnosis: frames on the cable addressed to the ESP32's MAC (passed or not) */
    uint32_t seen_dhcp;     /* diagnosis: frames on the cable that are UDP to port 68 (DHCP answers), any address */
    uint32_t uart_lost;     /* bytes from the ESP32 lost because the main loop was too slow */
} EthBridge_Stats_t;

void EthBridge_Init(void);

/** The ESP32 reported its MAC address (restarts the timeout). */
void EthBridge_SetMac(const uint8_t mac[6], uint32_t now_ms);

/** True while the ESP32 has reported its MAC address within the timeout. */
bool EthBridge_Active(uint32_t now_ms);

/** The ESP32's MAC address; false if none was ever reported. */
bool EthBridge_GetMac(uint8_t mac[6]);

/** Should this frame from the cable go to the ESP32? Passes: frames addressed to the
  * ESP32, ARP requests (broadcast) and DHCP answers (broadcast, UDP port 68). */
bool EthBridge_Wanted(const uint8_t *frame, uint16_t len);

/** Diagnosis only: count what the cable carries for the ESP32, whether or not it is passed on. */
void EthBridge_Look(const uint8_t *frame, uint16_t len);

/** Hex text <-> bytes. Return the number of bytes, or -1 for bad text or too little room. */
int EthBridge_HexToBytes(const char *hex, uint8_t *out, uint16_t capacity);
void EthBridge_BytesToHex(const uint8_t *in, uint16_t len, char *out);   /* out needs 2*len+1 */

EthBridge_Stats_t *EthBridge_Stats(void);

#endif /* ETH_BRIDGE_H */
