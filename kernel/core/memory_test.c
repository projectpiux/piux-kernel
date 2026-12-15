#include <stdint.h>
#include "memory.h"
#include "vga_log.h"

/*
 * Boot-time self-test of the physical memory manager and the kernel heap.
 * Compiled in every build, run only by kernels built with `make MEMTEST=1`
 * (kmain calls memory_selftest() after the modules are loaded and before
 * init starts). Every check is logged on failure; a summary line closes the
 * run. Results go to the console and to the first serial port.
 *
 * The test drives both allocators to exhaustion and back, so it must run
 * before user processes exist: it expects nobody else to allocate meanwhile.
 */

extern char __kernel_end;

#define STRESS_SLOTS 64
#define STRESS_ROUNDS 20000
#define CHUNK_SIZE (1024U * 1024U)

static int checks;
static int failures;
static uint32_t random_state = 0x2545f491U;

static void expect(int condition, const char *what) {
    checks++;
    if (!condition) {
        failures++;
        vga_log_fail("memtest: %s", what);
    }
}

static uint32_t random_next(void) {
    random_state = random_state * 1103515245U + 12345U;
    return random_state >> 8;
}

static void pattern_fill(uint8_t *data, uint32_t size, uint32_t seed) {
    for (uint32_t index = 0; index < size; index++) data[index] = (uint8_t)(seed + index * 7U);
}

static int pattern_intact(const uint8_t *data, uint32_t size, uint32_t seed) {
    for (uint32_t index = 0; index < size; index++) {
        if (data[index] != (uint8_t)(seed + index * 7U)) return 0;
    }
    return 1;
}

static uint32_t page_end(void) {
    return ((uint32_t)(uintptr_t)&__kernel_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

static int frame_acceptable(uint32_t frame) {
    return frame && !(frame & (PAGE_SIZE - 1)) && frame >= page_end() &&
           (frame < USER_SPACE_BASE || frame >= USER_SPACE_TOP) && pmm_frame_is_managed(frame);
}

static void test_detection(void) {
    memory_pmm_stats_t stats;
    uint32_t bad = 0;
    memory_pmm_stats(&stats);
    vga_log_info("memtest: usable %u KiB, managed %u frames, free %u frames, highest frame 0x%x",
                 stats.usable_kb, stats.managed_frames, stats.free_frames, stats.highest_frame);
    expect(stats.usable_kb > 0, "no usable memory detected");
    expect(stats.managed_frames > 0 && stats.free_frames <= stats.managed_frames, "frame counters inconsistent");
    expect(stats.managed_frames * 4U <= stats.usable_kb, "more frames managed than usable RAM");
    expect(stats.region_count > 0, "empty memory map");
    for (uint32_t address = 0; address < page_end(); address += PAGE_SIZE) {
        if (pmm_frame_is_managed(address)) bad++;
    }
    expect(bad == 0, "low memory or kernel image frames are allocatable");
    bad = 0;
    for (uint32_t address = USER_SPACE_BASE; address < USER_SPACE_TOP; address += PAGE_SIZE) {
        if (pmm_frame_is_managed(address)) bad++;
    }
    expect(bad == 0, "user window frames are allocatable");
}

static void test_frames(void) {
    memory_pmm_stats_t before, after;
    uint32_t frame, again, head = 0, count = 0, bad = 0;

    memory_pmm_stats(&before);
    frame = pmm_alloc_frame();
    expect(frame_acceptable(frame), "allocated frame outside managed RAM");
    expect(frame && !pmm_frame_is_free(frame), "allocated frame still marked free");
    pmm_free_frame(frame);
    expect(pmm_frame_is_free(frame), "freed frame not marked free");
    again = pmm_alloc_frame();
    expect(again == frame, "freed frame not reused first");
    pmm_free_frame(again);

    vga_log_info("memtest: three refused frees follow (expected)");
    pmm_free_frame(again);                 /* double free */
    pmm_free_frame(0x1000);                /* real-mode memory, never managed */
    pmm_free_frame(USER_SPACE_BASE);       /* user window, never managed */
    memory_pmm_stats(&after);
    expect(after.free_frames == before.free_frames, "refused frees changed the free count");

    /* Exhaustion: take every frame, chaining them through their first word. */
    while ((frame = pmm_alloc_frame()) != 0) {
        if (!frame_acceptable(frame)) bad++;
        *(volatile uint32_t *)(uintptr_t)frame = head;
        head = frame;
        count++;
    }
    expect(bad == 0, "exhaustion handed out a reserved frame");
    expect(count == before.free_frames, "exhaustion count differs from the free count");
    expect(pmm_alloc_frame() == 0, "allocation succeeded with no free frame");
    {
        memory_heap_stats_t heap;
        memory_heap_stats(&heap);
        expect(kmalloc(heap.top - heap.base + PAGE_SIZE) == 0, "heap grew with no free frame");
    }
    vga_log_info("memtest: PMM exhausted after %u frames (%u KiB)", count, count * 4U);
    while (head) {
        uint32_t next = *(volatile uint32_t *)(uintptr_t)head;
        pmm_free_frame(head);
        head = next;
    }
    memory_pmm_stats(&after);
    expect(after.free_frames == before.free_frames, "free count not restored after exhaustion");
}

static int ranges_overlap(uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size) {
    return a < b + b_size && b < a + a_size;
}

static void test_heap_basics(void) {
    static const uint32_t sizes[] = { 1, 7, 15, 16, 17, 31, 32, 33, 63, 64, 100, 255, 256,
                                      1000, 4095, 4096, 4097, 12345, 65536, 300000 };
    static const uint32_t alignments[] = { 16, 32, 64, 256, 4096 };
    enum { COUNT = sizeof(sizes) / sizeof(sizes[0]) };
    uint8_t *blocks[COUNT];
    memory_heap_stats_t base, now;
    uint32_t misaligned = 0, overlapping = 0, damaged = 0;
    int local;

    memory_heap_stats(&base);
    expect(kmalloc(0) == 0, "kmalloc(0) returned memory");
    expect(kmalloc(0xffffffffU) == 0, "kmalloc(4 GiB - 1) returned memory");
    expect(kmalloc(0x40000001U) == 0, "kmalloc above the request limit returned memory");
    expect(kmalloc_aligned(64, 3) == 0, "non power-of-two alignment accepted");
    expect(kmalloc_aligned(64, 2U * 1024U * 1024U) == 0, "alignment above 1 MiB accepted");

    for (uint32_t index = 0; index < COUNT; index++) {
        uint32_t alignment = alignments[index % (sizeof(alignments) / sizeof(alignments[0]))];
        blocks[index] = kmalloc_aligned(sizes[index], alignment);
        expect(blocks[index] != 0, "mixed-size allocation failed");
        if (!blocks[index]) continue;
        if ((uint32_t)(uintptr_t)blocks[index] & (alignment - 1)) misaligned++;
        pattern_fill(blocks[index], sizes[index], index);
    }
    expect(misaligned == 0, "allocation not aligned as requested");
    for (uint32_t a = 0; a < COUNT; a++) {
        for (uint32_t b = a + 1; b < COUNT; b++) {
            if (blocks[a] && blocks[b] &&
                ranges_overlap((uint32_t)(uintptr_t)blocks[a], sizes[a],
                               (uint32_t)(uintptr_t)blocks[b], sizes[b])) overlapping++;
        }
    }
    expect(overlapping == 0, "live allocations overlap");
    for (uint32_t index = 0; index < COUNT; index++) {
        if (blocks[index] && !pattern_intact(blocks[index], sizes[index], index)) damaged++;
    }
    expect(damaged == 0, "allocation content damaged by a neighbour");
    expect(memory_heap_check() == 0, "heap inconsistent with mixed allocations live");
    for (uint32_t index = 1; index < COUNT; index += 2) kfree(blocks[index]);
    for (uint32_t index = 0; index < COUNT; index += 2) kfree(blocks[index]);
    memory_heap_stats(&now);
    expect(now.used_blocks == base.used_blocks && now.used_bytes == base.used_bytes,
           "mixed allocations leaked");
    expect(memory_heap_check() == 0, "heap inconsistent after freeing mixed allocations");

    /* Reuse: a hole between two live blocks is the first fit for its size. */
    {
        uint8_t *a = kmalloc(256), *b = kmalloc(256), *c = kmalloc(256), *d;
        kfree(b);
        d = kmalloc(256);
        expect(a && b && c && d == b, "freed block not reused");
        kfree(a);
        kfree(c);
        kfree(d);
    }

    /* Coalescing: freeing the middle of three adjacent free-to-be blocks
       leaves one free block that serves a request as large as all three. */
    {
        uint8_t *guard_low = kmalloc(64), *a = kmalloc(1000), *b = kmalloc(1000), *c = kmalloc(1000);
        uint8_t *guard_high = kmalloc(64), *merged;
        memory_heap_stats_t split, joined;
        uint32_t step = b && a ? (uint32_t)(b - a) : 0;
        if (a && b && c && (uint32_t)(c - b) == step) {
            kfree(a);
            kfree(c);
            memory_heap_stats(&split);
            kfree(b);
            memory_heap_stats(&joined);
            expect(joined.free_blocks + 1 == split.free_blocks, "neighbouring free blocks not merged");
            merged = kmalloc(3 * step - 64);
            expect(merged == a, "merged block not used for a larger request");
            kfree(merged);
        } else {
            vga_log_warn("memtest: blocks not adjacent, coalescing check skipped");
            kfree(a);
            kfree(b);
            kfree(c);
        }
        kfree(guard_low);
        kfree(guard_high);
    }

    vga_log_info("memtest: four refused kfree calls follow (expected)");
    {
        uint8_t *live = kmalloc(100), *gone = kmalloc(100);
        kfree(&local);                     /* not a heap address */
        kfree(live + 16);                  /* inside a live block */
        kfree(gone);
        kfree(gone);                       /* double free */
        kfree((uint8_t *)(uintptr_t)0x1000);
        expect(memory_heap_check() == 0, "refused kfree damaged the heap");
        kfree(live);
    }
    memory_heap_stats(&now);
    expect(now.used_blocks == base.used_blocks && now.used_bytes == base.used_bytes,
           "basic heap tests leaked");
}

static void test_heap_stress(void) {
    uint8_t *slots[STRESS_SLOTS];
    uint32_t sizes[STRESS_SLOTS], seeds[STRESS_SLOTS];
    uint32_t damaged = 0, misaligned = 0, failed = 0, operations = 0, inconsistent = 0;
    memory_heap_stats_t base, now;

    memory_heap_stats(&base);
    for (uint32_t slot = 0; slot < STRESS_SLOTS; slot++) slots[slot] = 0;
    for (uint32_t round = 0; round < STRESS_ROUNDS; round++) {
        uint32_t slot = random_next() % STRESS_SLOTS;
        if (slots[slot]) {
            if (!pattern_intact(slots[slot], sizes[slot], seeds[slot])) damaged++;
            kfree(slots[slot]);
            slots[slot] = 0;
        } else {
            uint32_t kind = random_next() % 100, alignment = 16, size;
            if (kind < 75) size = 1 + random_next() % 512;
            else if (kind < 95) size = 1 + random_next() % (16U * 1024U);
            else size = 1 + random_next() % (256U * 1024U);
            kind = random_next() % 10;
            if (kind == 8) alignment = 64;
            if (kind == 9) alignment = 4096;
            slots[slot] = kmalloc_aligned(size, alignment);
            if (!slots[slot]) {
                failed++;
                continue;
            }
            if ((uint32_t)(uintptr_t)slots[slot] & (alignment - 1)) misaligned++;
            sizes[slot] = size;
            seeds[slot] = round;
            pattern_fill(slots[slot], size, round);
        }
        operations++;
        if (round % 1000 == 999 && memory_heap_check() != 0) inconsistent++;
    }
    for (uint32_t slot = 0; slot < STRESS_SLOTS; slot++) {
        if (!slots[slot]) continue;
        if (!pattern_intact(slots[slot], sizes[slot], seeds[slot])) damaged++;
        kfree(slots[slot]);
    }
    expect(failed == 0, "stress allocation failed with memory available");
    expect(misaligned == 0, "stress allocation misaligned");
    expect(damaged == 0, "stress allocation content damaged");
    expect(inconsistent == 0, "heap inconsistent during stress");
    expect(memory_heap_check() == 0, "heap inconsistent after stress");
    memory_heap_stats(&now);
    expect(now.used_blocks == base.used_blocks && now.used_bytes == base.used_bytes, "stress leaked");
    vga_log_info("memtest: %u random kmalloc/kfree operations, heap %u KiB, %u free blocks",
                 operations, (now.top - now.base) / 1024U, now.free_blocks);
}

static void test_heap_exhaustion(void) {
    memory_pmm_stats_t frames_before, frames_after;
    memory_heap_stats_t heap;
    uint8_t *head = 0;
    uint32_t count = 0;

    memory_pmm_stats(&frames_before);
    for (;;) {
        uint8_t *chunk = kmalloc(CHUNK_SIZE);
        if (!chunk) break;
        *(uint8_t **)chunk = head;
        head = chunk;
        count++;
    }
    memory_heap_stats(&heap);
    vga_log_info("memtest: heap exhausted after %u x 1 MiB, heap top 0x%x", count, heap.top);
    expect(count > 0, "no 1 MiB allocation succeeded");
    expect(kmalloc(CHUNK_SIZE) == 0, "allocation succeeded after exhaustion");
    expect(memory_heap_check() == 0, "heap inconsistent when exhausted");
    {
        uint8_t *small = kmalloc(64);
        if (small) kfree(small);
    }
    while (head) {
        uint8_t *next = *(uint8_t **)head;
        kfree(head);
        head = next;
    }
    expect(memory_heap_check() == 0, "heap inconsistent after exhaustion");
    memory_pmm_stats(&frames_after);
    expect(frames_after.free_frames >= frames_before.free_frames, "heap did not return its frames");
    {
        uint8_t *again = kmalloc(CHUNK_SIZE);
        expect(again != 0, "allocation failed after recovering from exhaustion");
        kfree(again);
    }
}

int memory_selftest(void) {
    memory_heap_stats_t heap;
    checks = 0;
    failures = 0;
    vga_log_info("memtest: start");
    test_detection();
    test_frames();
    test_heap_basics();
    test_heap_stress();
    test_heap_exhaustion();
    memory_heap_stats(&heap);
    if (failures) vga_log_fail("memtest: %d of %d checks failed", failures, checks);
    else vga_log_ok("memtest: all %d checks passed (heap %u KiB, %u blocks in use)",
                    checks, (heap.top - heap.base) / 1024U, heap.used_blocks);
    return failures;
}
