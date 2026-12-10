/**
  * @file    spi_bus.h
  * @brief   One shared SPI bus (SPI3: PB3 SCK, PB4 MISO, PB5 MOSI) used by the
  *          SD card, the W25Q128 flash and the W5500. Each slave keeps its own
  *          clock speed; SPIBus_Select() applies it right before the chip
  *          select goes low. The main loop is the only user (no ISR access),
  *          so selection is cooperative.
  */

#ifndef SPI_BUS_H
#define SPI_BUS_H

#include "main.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    SPIBUS_DEV_FLASH = 0,
    SPIBUS_DEV_W5500,
    SPIBUS_DEV_SD,
    SPIBUS_DEV_COUNT
} SpiBusDev_t;

/** Apply the clock settings of @p dev. Call immediately before CS goes low.
  * Reports a health error if another slave's CS is still low (bus conflict). */
void SPIBus_Select(SpiBusDev_t dev);

/** The SD card changes its own speed (400 kHz identification, then full speed). */
void SPIBus_SetSdPrescaler(uint32_t prescaler);

/** Number of detected chip-select conflicts since boot. */
uint32_t SPIBus_ConflictCount(void);

#ifdef __cplusplus
}
#endif

#endif /* SPI_BUS_H */
