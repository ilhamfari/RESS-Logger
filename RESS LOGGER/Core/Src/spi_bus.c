#include "spi_bus.h"
#include "spi.h"
#include "health.h"

/* SPI3 is on APB1 (42 MHz): prescaler 2 = 21 MHz, which every slave accepts. */
static uint32_t s_prescaler[SPIBUS_DEV_COUNT] =
{
    SPI_BAUDRATEPRESCALER_2,   /* flash */
    SPI_BAUDRATEPRESCALER_2,   /* W5500 */
    SPI_BAUDRATEPRESCALER_2    /* SD (changed by the SD driver) */
};

static uint32_t s_applied = 0xFFFFFFFFUL;
static uint32_t s_conflicts;

static void Apply(uint32_t prescaler)
{
    if (prescaler == s_applied)
    {
        return;
    }
    __HAL_SPI_DISABLE(&hspi3);
    hspi3.Instance->CR1 = (hspi3.Instance->CR1 & ~SPI_CR1_BR) | prescaler;
    __HAL_SPI_ENABLE(&hspi3);
    s_applied = prescaler;
}

static GPIO_PinState CsLevel(SpiBusDev_t dev)
{
    switch (dev)
    {
    case SPIBUS_DEV_FLASH: return HAL_GPIO_ReadPin(FLASH_CS_GPIO_Port, FLASH_CS_Pin);
    case SPIBUS_DEV_W5500: return HAL_GPIO_ReadPin(W5500_1_CS_GPIO_Port, W5500_1_CS_Pin);
    default:               return HAL_GPIO_ReadPin(SD_CS_GPIO_Port, SD_CS_Pin);
    }
}

void SPIBus_Select(SpiBusDev_t dev)
{
    if (dev >= SPIBUS_DEV_COUNT)
    {
        return;
    }
    for (uint8_t i = 0; i < (uint8_t)SPIBUS_DEV_COUNT; i++)
    {
        if (i != (uint8_t)dev && CsLevel((SpiBusDev_t)i) == GPIO_PIN_RESET)
        {
            s_conflicts++;
            Health_Report(HC_SPIBUS, 1U, "CS of another slave still low");
            break;
        }
    }
    Apply(s_prescaler[dev]);
}

void SPIBus_SetSdPrescaler(uint32_t prescaler)
{
    s_prescaler[SPIBUS_DEV_SD] = prescaler;
    s_applied = 0xFFFFFFFFUL; /* force re-apply on the next select */
    Apply(prescaler);
}

uint32_t SPIBus_ConflictCount(void)
{
    return s_conflicts;
}
