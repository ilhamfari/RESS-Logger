/**
  * @file    datalogger.h
  * @brief   SD card CSV datalogger with persistent store-and-forward.
  *          Daily CSV files live under 0:/GWLOG2/. Each unsent row also has
  *          a durable queue record under 0:/GWPEND/ so replay survives reset.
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

/* The two functions below only drain the SD card queue (GWPEND) left by the
 * previous firmware; new records are queued in the flash (flash_queue.h). */
bool DataLogger_MarkSent(uint32_t seq);

/** Load the oldest durable unsent snapshot. Returns false when the queue is empty. */
bool DataLogger_LoadOldestPending(RessSnapshot_t *out);

/** Append a line to GWLOG2/<name> (8.3 name), writing the header first if new. */
bool DataLogger_AppendLine(const char *name, const char *header, const char *line);

uint32_t DataLogger_GetRowsWritten(void);
uint32_t DataLogger_GetRowsSent(void);
uint8_t  DataLogger_GetPendingCount(void);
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
