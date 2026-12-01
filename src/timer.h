#ifndef TIMER_H
#define TIMER_H

#include <stdint.h>

/* Timer interrupts per second. */
#define TIMER_HZ 100

/* Program the first tick and enable supervisor timer interrupts. */
void timer_init(void);

/* The same for a secondary hart; see timer.c. */
void timer_init_secondary(void);

/* Called from the trap handler on each supervisor timer interrupt. */
void timer_tick(void);

/* Ticks since timer_init(). */
uint64_t timer_ticks(void);

#endif /* TIMER_H */
