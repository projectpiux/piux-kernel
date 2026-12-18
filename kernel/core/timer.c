#include <stdint.h>
#include "timer.h"
#include "io.h"
#include "process.h"
#include "cpu.h"
#include "vga_log.h"

#define PIT_HZ 1193182u
#define PIT_CHANNEL_0 0x40
#define PIT_COMMAND 0x43
#define PIT_LATCH 0x00          /* channel 0: freeze the count for reading */
#define PIT_PERIODIC 0x34       /* channel 0, low and high byte, mode 2 */
#define PIT_ONE_SHOT 0x38       /* channel 0, low and high byte, mode 4 */
#define PIT_COUNTS_PER_TICK (PIT_HZ / TIMER_HZ)
/* An interrupt is never asked for sooner than this (about 20 us). */
#define PIT_MIN_COUNT 24u

#define TICK_US (1000000u / TIMER_HZ)

/* Time since timer_init(), in microseconds, and the part of it in whole ticks. */
static uint64_t clock_us;
static uint64_t tick_start_us;
static uint32_t ticks;
static int running;

/* Microseconds in a cycle of the time stamp counter, as a fraction of 2^32; 0 if
   the CPU has no usable counter. */
static uint32_t us_per_cycle;
static uint64_t last_stamp;
static uint32_t us_fraction;

/* The next interrupt asked to the PIT. */
static uint64_t event_us;

static void pic_wait(void) { outb(0x80, 0); }

static uint32_t interrupts_off(void) {
    uint32_t flags;
    asm volatile ("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static void interrupts_restore(uint32_t flags) {
    asm volatile ("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
}

static uint64_t read_stamp(void) {
    uint32_t low, high;
    asm volatile ("rdtsc" : "=a"(low), "=d"(high));
    return (uint64_t)high << 32 | low;
}

/* (high:low) / divisor, when the result fits in 32 bits. */
static uint32_t divide(uint32_t high, uint32_t low, uint32_t divisor) {
    uint32_t quotient, remainder;
    asm ("divl %4" : "=a"(quotient), "=d"(remainder) : "0"(low), "1"(high), "r"(divisor) : "cc");
    return quotient;
}

/* ---- calibration -------------------------------------------------------- */

/* The PIT counts down from 65536 in 55 ms. The measure starts in the first
   SAMPLE_COUNTS and ends in those after CALIBRATION_COUNTS. */
#define CALIBRATION_ROUNDS 3
#define CALIBRATION_COUNTS (PIT_HZ / 25)        /* 40 ms */
#define SAMPLE_COUNTS      (PIT_HZ / 250)       /*  4 ms */
#define SAMPLE_READINGS    200000u              /* far more than 44 ms can need */

/*
 * Position of the PIT and of the stamp counter at the same moment, once the PIT
 * has counted at least `from`. The count is frozen between the two readings of
 * the stamp: when they are far apart (a virtual machine can be suspended right
 * there) the moment is uncertain, so many pairs are taken and the closest kept.
 * Returns 0 if the PIT does not count.
 */
static uint32_t sample(uint32_t from, uint64_t *stamp) {
    uint32_t best = 0xFFFFFFFFu;
    uint32_t count = from;
    *stamp = 0;
    for (uint32_t reading = 0; reading < SAMPLE_READINGS; reading++) {
        uint64_t before = read_stamp();
        uint64_t after;
        uint32_t value;
        outb(PIT_COMMAND, PIT_LATCH);
        after = read_stamp();
        value = inb(PIT_CHANNEL_0);
        value |= (uint32_t)inb(PIT_CHANNEL_0) << 8;
        value = (0u - value) & 0xFFFFu;         /* counted since the start */
        if (value < from) continue;
        if ((uint32_t)(after - before) < best) {
            best = (uint32_t)(after - before);
            *stamp = before + best / 2;
            count = value;
        }
        if (value >= from + SAMPLE_COUNTS) return count;
    }
    return 0;
}

/* Cycles in a tick. */
static uint32_t measure_cycles_per_tick(void) {
    uint64_t first_stamp, stamp, cycles;
    uint32_t first, counts, product_high, product_low;
    outb(PIT_COMMAND, PIT_PERIODIC);
    outb(PIT_CHANNEL_0, 0);
    outb(PIT_CHANNEL_0, 0);
    for (int settle = 0; settle < 8; settle++) pic_wait();
    first = sample(1, &first_stamp);
    counts = first ? sample(CALIBRATION_COUNTS, &stamp) : 0;
    if (counts <= first) return 0;
    counts -= first;
    cycles = stamp - first_stamp;
    if (cycles >> 32) return 0;
    asm ("mull %3" : "=a"(product_low), "=d"(product_high)
                   : "0"((uint32_t)cycles), "rm"(PIT_COUNTS_PER_TICK) : "cc");
    return product_high < counts ? divide(product_high, product_low, counts) : 0;
}

/* The middle of three measures. Another one must agree with it within 1%, since
   only one is allowed to be disturbed: otherwise the counter is not a clock, and
   the interrupts are counted instead. */
static void calibrate(void) {
    uint32_t cycles[CALIBRATION_ROUNDS];
    uint32_t tolerance;
    us_per_cycle = 0;
    if (!(cpu_features() & CPU_FEATURE_TSC)) return;
    for (int round = 0; round < CALIBRATION_ROUNDS; round++) {
        uint32_t value = measure_cycles_per_tick();
        int place = round;
        while (place > 0 && cycles[place - 1] > value) {
            cycles[place] = cycles[place - 1];
            place--;
        }
        cycles[place] = value;
    }
    /* At least 10 cycles in a microsecond, so that the fraction fits. */
    tolerance = cycles[1] / 100;
    if (cycles[1] < TICK_US * 10 ||
        (cycles[1] - cycles[0] > tolerance && cycles[2] - cycles[1] > tolerance)) return;
    us_per_cycle = divide(TICK_US, 0, cycles[1]);
    last_stamp = read_stamp();
    vga_log_info("timer: time stamp counter at %u kHz", cycles[1] / TIMER_TICK_MS);
}

/* ---- the clock ----------------------------------------------------------- */

/* Interrupts are off in all the functions below. */
static void clock_advance(uint32_t us) {
    clock_us += us;
    while (clock_us - tick_start_us >= TICK_US) {
        tick_start_us += TICK_US;
        ticks++;
    }
}

static void clock_update(void) {
    uint64_t now, cycles;
    if (!us_per_cycle) return;
    now = read_stamp();
    /* The clock never goes back, whatever the counter does. */
    cycles = now > last_stamp ? now - last_stamp : 0;
    last_stamp = now;
    while (cycles) {
        uint32_t part = cycles >> 32 ? 0xFFFFFFFFu : (uint32_t)cycles;
        uint64_t product = (uint64_t)part * us_per_cycle + us_fraction;
        us_fraction = (uint32_t)product;
        clock_advance((uint32_t)(product >> 32));
        cycles -= part;
    }
}

static void arm(uint64_t when_us) {
    uint32_t delay = when_us <= clock_us ? 0 :
                     when_us - clock_us > TICK_US ? TICK_US : (uint32_t)(when_us - clock_us);
    uint32_t counts = (delay * 78197u >> 16) + 1;       /* 1.193182 in a microsecond */
    if (counts < PIT_MIN_COUNT) counts = PIT_MIN_COUNT;
    event_us = when_us;
    outb(PIT_CHANNEL_0, (uint8_t)counts);
    outb(PIT_CHANNEL_0, (uint8_t)(counts >> 8));
}

/* The end of the tick, or the end of a sleep before it. */
static void arm_next_event(void) {
    uint64_t when = tick_start_us + TICK_US;
    uint64_t wake;
    if (process_next_wake(&wake) && wake < when) when = wake;
    clock_update();
    arm(when);
}

uint32_t timer_ticks(void) {
    uint32_t flags = interrupts_off();
    uint32_t value;
    clock_update();
    value = ticks;
    interrupts_restore(flags);
    return value;
}

uint64_t timer_now_us(void) {
    uint32_t flags = interrupts_off();
    uint64_t value;
    clock_update();
    value = clock_us;
    interrupts_restore(flags);
    return value;
}

uint32_t timer_resolution_us(void) {
    return us_per_cycle ? 1 : TICK_US;
}

void timer_request(uint64_t when_us) {
    uint32_t flags = interrupts_off();
    if (running && us_per_cycle && when_us < event_us) {
        clock_update();
        arm(when_us);
    }
    interrupts_restore(flags);
}

void timer_let_interrupts_in(void) {
    uint32_t flags;
    if (!running) return;
    flags = interrupts_off();
    /* The instruction after STI still runs with interrupts held back. */
    asm volatile ("sti; nop; nop; cli" ::: "memory");
    interrupts_restore(flags);
}

/*
 * The end of interrupt is sent before any context switch: a switch from inside
 * this handler would otherwise leave the line in service and stop the timer.
 * Only ring 3 code is preempted, because kernel paths (spawn buffers, shell
 * capture, ext2 block buffer) are not reentrant.
 */
void timer_tick(uint32_t from_user) {
    outb(0x20, 0x20);
    if (us_per_cycle) clock_update();
    else clock_advance(TICK_US);
    process_timer_tick(ticks, clock_us);
    if (us_per_cycle) arm_next_event();
    if (from_user) process_preempt_point();
}

void timer_init(void) {
    asm volatile ("cli");
    outb(0x21, 0xff);
    outb(0xa1, 0xff);
    calibrate();
    if (us_per_cycle) {
        outb(PIT_COMMAND, PIT_ONE_SHOT);
    } else {
        vga_log_info("timer: no time stamp counter, the clock counts interrupts");
        outb(PIT_COMMAND, PIT_PERIODIC);
        outb(PIT_CHANNEL_0, (uint8_t)PIT_COUNTS_PER_TICK);
        outb(PIT_CHANNEL_0, (uint8_t)(PIT_COUNTS_PER_TICK >> 8));
    }

    outb(0x20, 0x11); pic_wait();
    outb(0xa0, 0x11); pic_wait();
    outb(0x21, 0x20); pic_wait();
    outb(0xa1, 0x28); pic_wait();
    outb(0x21, 0x04); pic_wait();
    outb(0xa1, 0x02); pic_wait();
    outb(0x21, 0x01); pic_wait();
    outb(0xa1, 0x01); pic_wait();
    outb(0x21, 0xfe);
    outb(0xa1, 0xff);
    running = 1;
    if (us_per_cycle) arm_next_event();
    asm volatile ("sti");
}
