#ifndef W5500_PORT_H
#define W5500_PORT_H

#include "main.h"
#include "spi.h"
#include "wizchip_conf.h"
#include <stdbool.h>

typedef enum
{
    W5500_LAN = 0,
    W5500_COUNT
} W5500_Instance_t;

typedef struct
{
    SPI_HandleTypeDef *hspi;
    GPIO_TypeDef *cs_port;  uint16_t cs_pin;
    GPIO_TypeDef *rst_port; uint16_t rst_pin;
    GPIO_TypeDef *int_port; uint16_t int_pin;   /* int_port == NULL: unused */
} W5500_Ctx_t;

/* Registers HAL SPI/GPIO callbacks with ioLibrary (once) and prepares the
 * per-instance context table. Must run after MX_SPI3_Init() and
 * MX_GPIO_Init(). */
void W5500_Port_Init(void);

/* Points every subsequent ioLibrary call at this chip's SPI/CS/RST. ioLibrary
 * itself has no concept of multiple chips, so every call site touching a
 * given instance's registers/sockets must call this first. */
void W5500_Select(W5500_Instance_t inst);

/* Call at the start of a long W5500 job (one pass of the Ethernet module). For the
 * next 3 s every register access feeds the watchdog, because a library call may wait
 * for the chip (for example an ARP timeout) longer than the 0.5 s the watchdog allows.
 * After that the watchdog is left alone, so a real hang still ends in a restart. */
void W5500_BeginBusy(void);

/* ---- Raw frames (MACRAW) on socket 0, for the Ethernet bridge ---- */

/* Opens socket 0 in MACRAW mode: every frame the chip sees except IPv6 is kept. The chip
 * still runs its own IP stack for the other sockets. False if it did not open. */
bool W5500_RawOpen(void);
void W5500_RawClose(void);

/* Takes one frame from the raw socket. Returns its length, 0 if none is waiting, or -1
 * if a damaged or oversized one was skipped. 'backlog' (may be NULL) gets the number of
 * bytes that were waiting before the read. */
int W5500_RawRead(uint8_t *buf, uint16_t capacity, uint16_t *backlog);

/* Sends one frame (14..1514 bytes, without CRC) on the cable. A frame shorter than 60 bytes
 * is padded with zeros. False if the socket has no room or the chip did not finish in time. */
bool W5500_RawWrite(const uint8_t *frame, uint16_t len);

/* Hardware reset pulse per W5500 datasheet timing (active-low RST). */
void W5500_Reset(W5500_Instance_t inst);

/* Full bring-up: select -> reset -> wizchip_init -> setnetinfo -> verify
 * chip version register. Returns 1 on success (VERSIONR == 0x04), 0 on
 * failure (chip not responding / mis-wired). */
uint8_t W5500_HardInit(W5500_Instance_t inst, const wiz_NetInfo *net);

#endif /* W5500_PORT_H */
