/**
  * @file    ethernet.h
  * @brief   W5500 Ethernet on the STM32: connects by itself whenever a cable
  *          with a live link is plugged in, no link-mode setting needed.
  *
  *          Cable in and stable   -> DHCP. No lease in time and a static address
  *                                   is set -> that address. Mode "static" skips DHCP.
  *          Cable out             -> back to "no link"; everything starts again
  *                                   at the next plug-in.
  *          No cable is normal and not an error. Only a missing chip is (E0601).
  *
  *          Runs in the main loop, never blocks for more than one SPI transfer.
  */

#ifndef ETHERNET_H
#define ETHERNET_H

#include "eth_config.h"
#include "eth_raw.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    ETH_NO_CHIP = 0,    /* W5500 does not answer (tried again every 10 s) */
    ETH_NO_LINK,        /* no cable or no link partner */
    ETH_DHCP,           /* link is up, waiting for the router */
    ETH_UP_DHCP,        /* address from the router */
    ETH_UP_STATIC       /* the static address (chosen, or DHCP fallback) */
} Eth_State_t;

typedef struct
{
    Eth_State_t state;
    bool link;
    bool fallback;      /* ETH_UP_STATIC because DHCP gave nothing */
    uint8_t mac[6];
    uint8_t ip[4], mask[4], gw[4], dns[4];
} Eth_Info_t;

/** After Settings_Init() and W5500_Port_Init(). Loads the setting; the chip is
  * started from Eth_Process(). */
void Eth_Init(void);

/** Main loop. */
void Eth_Process(void);

bool Eth_IsUp(void);
void Eth_GetInfo(Eth_Info_t *info);
void Eth_GetConfig(Eth_Config_t *cfg);

/** Validate, store in the EEPROM and restart the connection cycle. */
bool Eth_SetConfig(const Eth_Config_t *cfg, const char **why);

const char *Eth_StateText(Eth_State_t state);

/** Raw frames seen on the cable (stage 1 of the bridge to the ESP32: counted, then dropped). */
void Eth_GetRaw(Eth_RawStats_t *stats);
/** Switch the raw frame socket on or off (not stored; on after every start). */
void Eth_SetRaw(bool on);

/** Stage 2: where the frames meant for the ESP32 go (the UART). May be NULL. Returns false if
  * the frame could not be sent. Only called while the ESP32 has reported its MAC address. */
void Eth_SetFrameSink(bool (*sink)(const uint8_t *frame, uint16_t len));
/** Send a frame from the ESP32 on the cable. False if there is no cable or the chip is busy. */
bool Eth_RawSend(const uint8_t *frame, uint16_t len);

/** Console report (command ETH). */
void Eth_Print(void);

/** For the ESP32 web page (see ESP_EthHooks_t): the status line
  * "ETH,<state>,<link>,<fallback>,<mode>,<ip>,<mask>,<gw>,<dns>,<set ip>,<set mask>,<set gw>,<set dns>,<mac>"
  * and the ",<state>,<ip>" tail of $ACK,STAT. They return the length. */
size_t Eth_FormatStatus(char *text, size_t size);
size_t Eth_FormatStatSuffix(char *text, size_t size);

/** Hook for the TCP tunnel (later): called when the link goes down. May be NULL. */
void Eth_SetLinkLostHook(void (*hook)(void));

#ifdef __cplusplus
}
#endif

#endif /* ETHERNET_H */
