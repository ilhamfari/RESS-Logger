/**
  * @file    usb_cdc_stdio.c
  * @brief   Retargets printf()/stdio to the USB CDC virtual COM port.
  *          Overrides the weak _write() from syscalls.c.
  */

#include "main.h"
#include "iwdg.h"
#include "usbd_cdc_if.h"
extern USBD_HandleTypeDef hUsbDeviceFS;

/* The watchdog allows only about 0.5 s per main-loop pass. A host that opened the
 * port but reads slowly (or not at all) must not stall the loop: after one short
 * wait the output is dropped for a moment instead of waiting for every line. */
#define USB_TX_WAIT_MS    20U
#define USB_TX_PAUSE_MS   300U
static uint32_t s_drop_until;

int _write(int file, char *ptr, int len)
{
    (void)file;

    /* No host has configured the CDC port: drop instead of stalling the
     * main loop 100 ms on every debug line. */
    if (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED)
    {
        return len;
    }

    if (s_drop_until != 0U && (int32_t)(HAL_GetTick() - s_drop_until) < 0)
    {
        return len;     /* the host is not reading right now */
    }

    uint32_t timeout = HAL_GetTick() + USB_TX_WAIT_MS;

    while (CDC_Transmit_FS((uint8_t *)ptr, (uint16_t)len) == USBD_BUSY)
    {
        HAL_IWDG_Refresh(&hiwdg);
        if ((int32_t)(HAL_GetTick() - timeout) > 0)
        {
            s_drop_until = (HAL_GetTick() + USB_TX_PAUSE_MS) | 1U;
            return len;
        }
    }

    return len;
}
