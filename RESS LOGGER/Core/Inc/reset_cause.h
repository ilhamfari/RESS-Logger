/**
  * @file    reset_cause.h
  * @brief   Why the STM32 restarted last time (RCC_CSR flags), for the ERR command.
  */
#ifndef RESET_CAUSE_H
#define RESET_CAUSE_H

/** Read and clear the reset flags. Call once, first thing in main(). */
void ResetCause_Capture(void);

/** The breadcrumbs left before the last restart, as text ("none" if RAM was lost, e.g. power-on). */
const char *ResetCause_Trace(char *text, unsigned size);

/** "watchdog (a loop stalled longer than 0.5 s)", "power-on", "brown-out (supply dipped)", ... */
const char *ResetCause_Text(void);

#endif /* RESET_CAUSE_H */
