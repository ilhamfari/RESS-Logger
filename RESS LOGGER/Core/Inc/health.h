/**
  * @file    health.h
  * @brief   Component health and error codes (HW v2).
  *
  * Rule: every component is probed or checked. A failure is recorded here with
  * Health_Report() and the firmware carries on; there is no alternate code
  * path. The driver of a failed component simply reports "not ready".
  *
  * Code format E<CC><RR>: CC = component number, RR = reason, printed as
  * E0101 = RTC (01), reason 01.
  */

#ifndef HEALTH_H
#define HEALTH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    HC_NONE = 0,
    HC_RTC = 1,     /* E01xx: 01 no ACK, 02 oscillator stop / invalid time, 03 write failed */
    HC_EEPROM = 2,  /* E02xx: 01 no ACK, 02 config CRC bad, 03 write verify failed */
    HC_FLASH = 3,   /* E03xx: 01 JEDEC mismatch / no answer, 02 erase/write timeout */
    HC_SD = 4,      /* E04xx: 01 no card, 02 mount failed, 03 write failed */
    HC_ADS = 5,     /* E05xx: 01 no ACK, 02 conversion timeout, 03 config mismatch */
    HC_ETH = 6,     /* E06xx: 01 W5500 not found, 02 link down */
    HC_MB1 = 7,     /* E07xx: 01 timeout, 02 CRC, 03 exception, 04 offline */
    HC_MB2 = 8,     /* E08xx */
    HC_MB3 = 9,     /* E09xx */
    HC_ESP = 10,    /* E10xx: 01 no answer, 02 frame checksum errors */
    HC_IO = 11,     /* E11xx: 01 relay readback mismatch */
    HC_SPIBUS = 12, /* E12xx: 01 chip-select conflict */
    HC_COUNT
} HealthComp_t;

/** Printable code, e.g. 101 for E0101. */
#define HEALTH_CODE(comp, reason)  ((uint16_t)((comp) * 100U + (reason)))

void Health_Init(void);

/** Record an error. Repeats of the same (component, reason) only raise a counter. */
void Health_Report(HealthComp_t comp, uint8_t reason, const char *detail);

/** The component works again: clears its active flag. */
void Health_Ok(HealthComp_t comp);

bool Health_IsActive(HealthComp_t comp);
uint16_t Health_ActiveMask(void);   /* bit n = component n active */
uint8_t Health_ActiveCount(void);

/** Run the one-time boot probes (RTC, EEPROM, flash, SD, ADS1115, W5500). */
void Health_BootProbe(void);

/** Console output for the ERR command. */
void Health_Print(void);
void Health_Clear(void);

#ifdef __cplusplus
}
#endif

#endif /* HEALTH_H */
