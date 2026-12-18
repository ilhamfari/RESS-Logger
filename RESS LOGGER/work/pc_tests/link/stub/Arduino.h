#pragma once
#include "../../web/stub/Arduino.h"
/* The clock of the test: it moves only when the test says so. */
extern uint32_t g_now;
inline uint32_t millis() { return g_now; }
