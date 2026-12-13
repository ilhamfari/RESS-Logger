/**
  * @file    datalogger.h
  * @brief   SD card CSV datalogger: the permanent archive. Daily CSV files
  *          live under 0:/GWLOG2/. Records waiting to be sent are queued in
  *          the flash (flash_queue.h).
  */

#ifndef DATALOGGER_H
#define DATALOGGER_H

#include "ress_snapshot.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DL_REMOUNT_RETRY_MS       10000U
void DataLogger_Init(void);

/** Append one record to the CSV file of each device. Mounts the card if needed. */
bool DataLogger_WriteCsv(const RessSnapshot_t *snap);

/** Append a line to GWLOG2/<name> (8.3 name), writing the header first if new. */
bool DataLogger_AppendLine(const char *name, const char *header, const char *line);

uint32_t DataLogger_GetRowsWritten(void);
bool     DataLogger_IsMounted(void);

/** Probe the card now, (re)mounting if needed. Reports/clears the SD health error itself. */
bool     DataLogger_CheckCard(void);

/** FAT timestamp for get_fattime(); 0 until an RTC time has been seen. */
uint32_t DataLogger_GetFatTime(void);
void     DataLogger_UpdateFatTime(const DS3231_Time_t *now);

#ifdef __cplusplus
}
#endif

#endif /* DATALOGGER_H */
