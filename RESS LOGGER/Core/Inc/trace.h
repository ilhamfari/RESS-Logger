/**
  * @file    trace.h
  * @brief   Breadcrumbs that survive a restart (the RAM is kept): the last 24 steps
  *          before it, printed after the next boot. For finding a restart whose
  *          cause the reset flags do not explain.
  */
#ifndef TRACE_H
#define TRACE_H

#include <stdint.h>

#define TRACE_LEN 24U

/* Defined in reset_cause.c. */
extern volatile uint8_t g_trace_ring[TRACE_LEN];
extern volatile uint8_t g_trace_pos;

static inline void Trace_Mark(uint8_t id)
{
    g_trace_ring[g_trace_pos % TRACE_LEN] = id;
    g_trace_pos = (uint8_t)((g_trace_pos + 1U) % TRACE_LEN);
}

/* Step numbers. 1x Ethernet, 2x frames from the ESP32, 3x main loop. */
enum
{
    TR_ETH_CHIP_INIT = 10, TR_ETH_CHIP_OK, TR_ETH_POLL, TR_ETH_DHCP_START, TR_ETH_DHCP_RUN, TR_ETH_DHCP_DONE,
    TR_ETH_ASSIGN, TR_ETH_LINK_LOST, TR_ETH_STATIC,
    TR_FRAME_IN = 20, TR_FRAME_BACKUP, TR_FRAME_CONFIG, TR_FRAME_ETH, TR_FRAME_OTHER, TR_FRAME_OUT,
    TR_LOOP_CONSOLE = 30, TR_LOOP_APP, TR_LOOP_ETH, TR_LOOP_END
};

#endif /* TRACE_H */
