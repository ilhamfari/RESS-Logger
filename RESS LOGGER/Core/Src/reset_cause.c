#include "reset_cause.h"
#include "main.h"
#include "trace.h"
#include <stdio.h>

/* Not cleared at start-up: a restart keeps them. The magic tells whether they are valid. */
volatile uint8_t g_trace_ring[TRACE_LEN] __attribute__((section(".noinit")));
volatile uint8_t g_trace_pos __attribute__((section(".noinit")));
static volatile uint32_t s_trace_magic __attribute__((section(".noinit")));
static char s_trace_text[3U * TRACE_LEN + 8U];
#define TRACE_MAGIC 0x54524331UL

static const char *s_text = "unknown";

void ResetCause_Capture(void)
{
    /* Make the old breadcrumbs readable, then start a new trail. */
    unsigned n = 0U;
    s_trace_text[0] = '\0';
    if (s_trace_magic == TRACE_MAGIC && g_trace_pos < TRACE_LEN)
    {
        for (unsigned i = 0U; i < TRACE_LEN && n + 4U < sizeof(s_trace_text); i++)
        {
            uint8_t id = g_trace_ring[(g_trace_pos + i) % TRACE_LEN];
            if (id != 0U) n += (unsigned)snprintf(&s_trace_text[n], sizeof(s_trace_text) - n, "%u ", (unsigned)id);
        }
    }
    for (unsigned i = 0U; i < TRACE_LEN; i++) g_trace_ring[i] = 0U;
    g_trace_pos = 0U;
    s_trace_magic = TRACE_MAGIC;

    /* Several flags can be set together. The first match is the real cause:
     * a brown-out or power-on also sets the pin flag, a watchdog reset too. */
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST))        s_text = "watchdog (the main loop stalled for more than 0.5 s, or a fault)";
    else if (__HAL_RCC_GET_FLAG(RCC_FLAG_WWDGRST))   s_text = "window watchdog";
    else if (__HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST))   s_text = "software reset";
    else if (__HAL_RCC_GET_FLAG(RCC_FLAG_LPWRRST))   s_text = "low-power reset";
    else if (__HAL_RCC_GET_FLAG(RCC_FLAG_PORRST))    s_text = "power-on";
    else if (__HAL_RCC_GET_FLAG(RCC_FLAG_BORRST))    s_text = "brown-out (the 3.3 V supply dipped)";
    else if (__HAL_RCC_GET_FLAG(RCC_FLAG_PINRST))    s_text = "reset pin (button or debugger)";
    __HAL_RCC_CLEAR_RESET_FLAGS();
}

const char *ResetCause_Trace(char *text, unsigned size)
{
    snprintf(text, size, "%s", s_trace_text[0] != '\0' ? s_trace_text : "none");
    return text;
}

const char *ResetCause_Text(void)
{
    return s_text;
}
