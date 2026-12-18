#ifndef TIMER_H
#define TIMER_H

#include <stdint.h>

/*
 * The clock of the kernel. It does not count interrupts: it reads the time stamp
 * counter of the CPU, so it stays right when the timer interrupt is served late
 * or not at all, as it happens during a long system call. A tick is a unit of
 * time (10 ms), not an event.
 *
 * The timer interrupt only serves to regain control: at every tick, and at the
 * end of the next sleep if that comes first.
 *
 * A CPU without a time stamp counter (486) gets one interrupt for each tick and
 * the clock counts them; see timer_let_interrupts_in().
 */
#define TIMER_HZ 100u
#define TIMER_TICK_MS (1000u / TIMER_HZ)

void timer_init(void);

/* Both can be called at any moment, with interrupts on or off. */
uint32_t timer_ticks(void);
uint64_t timer_now_us(void);

/* How much the clock may be behind: a deadline has to add it, so as not to
   expire too early. */
uint32_t timer_resolution_us(void);

/* Asks for an interrupt no later than the given time. */
void timer_request(uint64_t when_us);

/* Serves the interrupts that are waiting, if any, and returns with the interrupt
   flag as it was. Long operations of the kernel call it now and then: an
   interrupt controller remembers one timer interrupt and forgets the others.
   The handlers never switch process here. */
void timer_let_interrupts_in(void);

/* Interrupt handler; from_user is 1 if it interrupted ring 3. */
void timer_tick(uint32_t from_user);

#endif
