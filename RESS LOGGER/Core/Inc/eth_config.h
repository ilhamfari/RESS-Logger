/**
  * @file    eth_config.h
  * @brief   Ethernet setting kept in the STM32 EEPROM (the STM32 owns it: the
  *          ESP32 web page reads and writes it over the UART).
  */

#ifndef ETH_CONFIG_H
#define ETH_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    ETH_MODE_DHCP = 0,      /* ask the router; the static address below is the fallback */
    ETH_MODE_STATIC = 1     /* always the static address */
} Eth_Mode_t;

typedef struct
{
    uint8_t mode;           /* Eth_Mode_t */
    uint8_t ip[4];          /* static address; all zero = none */
    uint8_t mask[4];
    uint8_t gw[4];
    uint8_t dns[4];
} Eth_Config_t;

/** Factory setting: DHCP, no static address. */
void Eth_ConfigDefaults(Eth_Config_t *cfg);

/** True if the setting can be used. Writes the reason to 'why' (may be NULL). */
bool Eth_ConfigValid(const Eth_Config_t *cfg, const char **why);

#endif /* ETH_CONFIG_H */
