#ifndef TIMER_H
#define TIMER_H

#include <stdint.h>

void timer_init(uint32_t frequency);
uint32_t timer_ticks(void);
void timer_tick(uint32_t from_user);

#endif