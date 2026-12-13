#include "relay.h"
#include "ress_config.h"
#include "ress_util.h"
#include "w25q16.h"
#include "settings_store.h"
#include "spi.h"
#include <string.h>

static GPIO_TypeDef *const s_port[RESS_RELAY_COUNT] =
    { RELAY1_GPIO_Port, RELAY2_GPIO_Port };
static const uint16_t s_pin[RESS_RELAY_COUNT] =
    { RELAY1_Pin, RELAY2_Pin };

void Relay_Init(void)
{
    for (uint8_t i = 0; i < RESS_RELAY_COUNT; i++)
    {
        HAL_GPIO_WritePin(s_port[i], s_pin[i], GPIO_PIN_RESET);
    }
    RESS_LOG("RELAY", "init: PA7 (OUT_0), PC0 (OUT_1) all OFF");
}

bool Relay_Set(uint8_t channel, bool on)
{
    if (channel < 1U || channel > RESS_RELAY_COUNT)
    {
        RESS_LOG("RELAY", "invalid channel %u", (unsigned)channel);
        return false;
    }

    HAL_GPIO_WritePin(s_port[channel - 1U], s_pin[channel - 1U], on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    RESS_LOG("RELAY", "relay %u -> %s", (unsigned)channel, on ? "ON" : "OFF");
    return true;
}

bool Relay_Get(uint8_t channel)
{
    if (channel < 1U || channel > RESS_RELAY_COUNT)
    {
        return false;
    }
    return HAL_GPIO_ReadPin(s_port[channel - 1U], s_pin[channel - 1U]) == GPIO_PIN_SET;
}

uint8_t Relay_GetMask(void)
{
    uint8_t m = 0;
    for (uint8_t i = 1; i <= RESS_RELAY_COUNT; i++)
    {
        if (Relay_Get(i))
        {
            m |= (uint8_t)(1U << (i - 1U));
        }
    }
    return m;
}

/* ------------------------------------------------------------------------- */
/* Persistence in the EEPROM (settings_store)                                 */
/* ------------------------------------------------------------------------- */

bool Relay_Save(void)
{
    return Settings_SaveRelays(Relay_GetMask()); /* writes only if changed */
}

/* State kept in the flash by earlier firmware, taken over once. */
static bool ReadOldFlashState(uint8_t *mask)
{
    W25Q16_Handle_t flash;
    RelayFlashConfig_t c;
    W25Q16_Init(&flash, &hspi3, FLASH_CS_GPIO_Port, FLASH_CS_Pin);
    if (W25Q16_Read(&flash, RELAY_FLASH_ADDR, (uint8_t *)&c, sizeof(c)) != HAL_OK ||
        c.magic != RELAY_FLASH_MAGIC || c.checksum != (uint8_t)(c.r1 ^ c.r2 ^ c.r3 ^ c.r4) ||
        c.r1 > 1U || c.r2 > 1U)
    {
        return false;
    }
    *mask = (uint8_t)(c.r1 | (c.r2 << 1));
    return true;
}

bool Relay_Restore(void)
{
    uint8_t mask = 0U;
    bool found = Settings_LoadRelays(&mask);
    if (!found && ReadOldFlashState(&mask))
    {
        found = true;
        (void)Settings_SaveRelays(mask);
    }
    (void)Relay_Set(1, (mask & 1U) != 0U);
    (void)Relay_Set(2, (mask & 2U) != 0U);
    if (found) RESS_LOG("RELAY", "restored: mask=0x%X", (unsigned)mask);
    else RESS_LOG("RELAY", "no saved state, all OFF");
    return found;
}

bool Relay_SetAndSave(uint8_t channel, bool on)
{
    if (!Relay_Set(channel, on))
    {
        return false;
    }
    (void)Relay_Save(); /* relay is already switched even if saving fails */
    return true;
}

int Relay_SavedStatus(uint8_t *saved_mask)
{
    return Settings_LoadRelays(saved_mask) ? 1 : 0;
}
