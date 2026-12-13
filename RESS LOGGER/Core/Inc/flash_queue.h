/**
  * @file    flash_queue.h
  * @brief   Record queue in the W25Q128: the send buffer for MQTT and the source
  *          of the SD card CSV.
  *
  *          The ring uses 0x100000..0xFFFFFF. Each record carries two "still to
  *          do" marks, one per reader (MQTT, SD card), so the SD card can be
  *          missing for a while and catch up later. When the ring is full the
  *          oldest records are overwritten. Parameter names are stored once per
  *          setup version in the reserved area (0x010000..0x08FFFF).
  */

#ifndef FLASH_QUEUE_H
#define FLASH_QUEUE_H

#include "ress_snapshot.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    FQ_MQTT = 0,
    FQ_SD = 1,
    FQ_READERS
} FQ_Reader_t;

typedef enum
{
    FQ_OK,
    FQ_EMPTY,
    FQ_BUSY,     /* a sector erase is running: try again on a later pass */
    FQ_ERROR
} FQ_Result_t;

/** Find the stored records. False if the flash cannot be used. */
bool FlashQueue_Init(void);
bool FlashQueue_Ready(void);
/** Main-loop hook: erases the next sector ahead of time, without waiting. */
void FlashQueue_Process(void);

/** Append a record; it is waiting for both readers. */
bool FlashQueue_Push(const RessSnapshot_t *snapshot);

/** Load the oldest record this reader has not finished yet. */
FQ_Result_t FlashQueue_Peek(FQ_Reader_t reader, RessSnapshot_t *out);
/** Finish the record last returned by FlashQueue_Peek(), if it is still 'seq'. */
void FlashQueue_Done(FQ_Reader_t reader, uint32_t seq);

/** Records still waiting for this reader. */
uint32_t FlashQueue_Waiting(FQ_Reader_t reader);

/** Make the SD reader go through every record still held, for a new card. */
void FlashQueue_CopyAllToSd(void);
bool FlashQueue_CopyingAll(void);

#ifdef __cplusplus
}
#endif

#endif /* FLASH_QUEUE_H */
