#include <stdint.h>
#include "memory.h"
#include "memory_internal.h"
#include "system.h"
#include "vga_log.h"

/*
 * Physical memory manager (PMM) and paging.
 *
 * Address space layout. The kernel page tables identity-map the whole 32-bit
 * physical space, and the kernel reaches page directories, page tables and
 * user frames through their physical address. Every process directory starts
 * as a copy of the kernel one, with the window [USER_SPACE_BASE,
 * USER_SPACE_TOP) replaced by the process's own pages. Two rules follow:
 *
 *  - the PMM can manage any RAM below 4 GiB (no PAE: RAM above is ignored);
 *  - it must never hand out a frame inside the user window. While a process
 *    directory is active (always the case inside a syscall) the identity
 *    mapping of those physical addresses is gone, so the kernel could not
 *    reach such a frame. The window is reserved like firmware memory.
 *
 * Frame bitmaps. One bit per 4 KiB frame over the full 4 GiB, 128 KiB each:
 *
 *   frame_managed  1 = RAM the PMM owns: reported available by the firmware
 *                      and not reserved (kernel image, boot data, user window)
 *   frame_free     1 = managed and not allocated right now
 *
 * Keeping "managed" apart from "free" lets pmm_free_frame() refuse frames it
 * never handed out (kernel image, firmware areas, MMIO) and double frees,
 * instead of silently adding them to the pool.
 *
 * Allocation policy. Single frames are handed out top-down; the kernel heap
 * (heap.c) grows bottom-up from the end of the kernel image by claiming the
 * frames right above its top. The two meet only when RAM is exhausted.
 * free_cursor is the highest bitmap word that can still contain a free frame:
 * allocations lower it, frees above it raise it, so a search never rescans
 * the exhausted top of memory.
 */

extern char __kernel_end;

#define PAGE_ENTRIES 1024
#define IDENTITY_PAGE_COUNT (1024U * 1024U)
#define PAGE_PRESENT 0x001U
#define PAGE_WRITABLE 0x002U
#define PAGE_USER 0x004U
#define PAGE_ADDRESS 0xfffff000U

#define FRAME_TOTAL (1U << 20)                 /* 4 GiB / 4 KiB */
#define FRAME_WORDS (FRAME_TOTAL / 32U)
#define PHYSICAL_LIMIT 0x100000000ULL           /* no PAE: 4 GiB */
#define LOW_MEMORY_END 0x00100000U              /* BIOS, IVT, EBDA, VGA, option ROMs */
#define FALLBACK_MEMORY_END (32U * 1024U * 1024U) /* documented minimum RAM */
#define MEMORY_MAP_MAX 128

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002U
#define MULTIBOOT_INFO_MEMORY 0x00000001U
#define MULTIBOOT_INFO_CMDLINE 0x00000004U
#define MULTIBOOT_INFO_MODULES 0x00000008U
#define MULTIBOOT_INFO_MEMORY_MAP 0x00000040U
#define MULTIBOOT_INFO_FRAMEBUFFER 0x00001000U
#define MULTIBOOT_MEMORY_AVAILABLE 1U

/* Multiboot 1 information structure, up to the framebuffer fields. */
typedef struct {
    uint32_t flags;
    uint32_t memory_lower;
    uint32_t memory_upper;
    uint32_t boot_device;
    uint32_t command_line;
    uint32_t modules_count;
    uint32_t modules_address;
    uint32_t symbols[4];
    uint32_t memory_map_length;
    uint32_t memory_map_address;
    uint32_t drives_length;
    uint32_t drives_address;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_segment;
    uint16_t vbe_interface_offset;
    uint16_t vbe_interface_length;
    uint64_t framebuffer_address;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t framebuffer_bpp;
    uint8_t framebuffer_type;
    uint8_t color_info[6];
} __attribute__((packed)) multiboot_info_t;

/* One memory map entry; `size` does not count itself, entries are walked by
   size + 4 as the specification requires. */
typedef struct {
    uint32_t size;
    uint64_t base;
    uint64_t length;
    uint32_t type;
} __attribute__((packed)) multiboot_memory_entry_t;

typedef struct {
    uint32_t start;
    uint32_t end;
    uint32_t name;
    uint32_t reserved;
} __attribute__((packed)) multiboot_module_t;

/* Private copy of the memory map: the boot data may live in RAM that becomes
   allocatable once it is no longer needed, the copy never goes away. */
typedef struct {
    uint64_t base;
    uint64_t length;
    uint32_t type;
} memory_region_t;

static uint32_t page_directory[PAGE_ENTRIES] __attribute__((aligned(PAGE_SIZE)));
static uint32_t page_tables[IDENTITY_PAGE_COUNT] __attribute__((aligned(PAGE_SIZE)));
static uint32_t frame_managed[FRAME_WORDS];
static uint32_t frame_free[FRAME_WORDS];
static uint32_t free_cursor;
static uint32_t free_frames;
static uint32_t managed_frames;
static uint32_t usable_kb;
static memory_region_t regions[MEMORY_MAP_MAX];
static uint32_t region_count;
static uint32_t kernel_directory_address;
static int paging_active;

static uint32_t align_up(uint32_t value) {
    return (value + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

static void enable_paging(uint32_t directory) {
    asm volatile ("mov %0, %%cr3\n\t"
                  "mov %%cr0, %%eax\n\t"
                  "or $0x80010000, %%eax\n\t"
                  "mov %%eax, %%cr0"
                  : : "r"(directory) : "eax", "memory");
}

static inline int bit_get(const uint32_t *map, uint32_t frame) {
    return (int)((map[frame >> 5] >> (frame & 31U)) & 1U);
}

static inline void bit_set(uint32_t *map, uint32_t frame) {
    map[frame >> 5] |= 1U << (frame & 31U);
}

static inline void bit_clear(uint32_t *map, uint32_t frame) {
    map[frame >> 5] &= ~(1U << (frame & 31U));
}

static inline uint32_t highest_bit(uint32_t value) {
    uint32_t index;
    asm ("bsr %1, %0" : "=r"(index) : "rm"(value) : "cc");
    return index;
}

/* The system_memory_* counters are exported to modules and read by
   /proc/meminfo, top and SYS_SYSTEM_INFO: keep them live. */
static void stats_publish(void) {
    uint32_t free_kb = free_frames * (PAGE_SIZE / 1024U);
    system_memory_total_kb = usable_kb;
    system_memory_free_kb = free_kb;
    system_memory_used_kb = usable_kb > free_kb ? usable_kb - free_kb : 0;
}

/* Adds the frames lying entirely inside [start, end) to the pool. */
static void range_add(uint64_t start, uint64_t end) {
    if (end > PHYSICAL_LIMIT) end = PHYSICAL_LIMIT;
    start = (start + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    end &= ~(uint64_t)(PAGE_SIZE - 1);
    if (start >= end) return;
    for (uint32_t frame = (uint32_t)(start >> 12); frame < (uint32_t)(end >> 12); frame++) {
        if (bit_get(frame_managed, frame)) continue;
        bit_set(frame_managed, frame);
        bit_set(frame_free, frame);
        managed_frames++;
        free_frames++;
    }
}

/* Removes every frame touching [start, end) from the pool. Boot time only:
   nothing has been allocated yet. */
static void range_reserve(uint64_t start, uint64_t end) {
    if (end > PHYSICAL_LIMIT) end = PHYSICAL_LIMIT;
    if (start >= end) return;
    start &= ~(uint64_t)(PAGE_SIZE - 1);
    end = (end + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    for (uint32_t frame = (uint32_t)(start >> 12); frame < (uint32_t)(end >> 12); frame++) {
        if (!bit_get(frame_managed, frame)) continue;
        bit_clear(frame_managed, frame);
        managed_frames--;
        if (bit_get(frame_free, frame)) {
            bit_clear(frame_free, frame);
            free_frames--;
        }
    }
}

static void region_append(uint64_t base, uint64_t length, uint32_t type) {
    if (region_count >= MEMORY_MAP_MAX || length == 0) return;
    regions[region_count].base = base;
    regions[region_count].length = length;
    regions[region_count].type = type;
    region_count++;
}

/* Copies the firmware memory map. Prefers the full map (flag bit 6), falls
   back to mem_lower/mem_upper (bit 0), then to the documented 32 MiB minimum. */
static const char *memory_map_load(uint32_t magic, uint32_t address) {
    const multiboot_info_t *info = (const multiboot_info_t *)(uintptr_t)address;
    region_count = 0;
    if (magic != MULTIBOOT_BOOTLOADER_MAGIC || address == 0) {
        region_append(LOW_MEMORY_END, FALLBACK_MEMORY_END - LOW_MEMORY_END, MULTIBOOT_MEMORY_AVAILABLE);
        return "fallback (no multiboot info)";
    }
    if ((info->flags & MULTIBOOT_INFO_MEMORY_MAP) && info->memory_map_length) {
        uint64_t cursor = info->memory_map_address;
        uint64_t end = cursor + info->memory_map_length;
        uint32_t dropped = 0;
        while (cursor + sizeof(uint32_t) <= end) {
            const multiboot_memory_entry_t *entry =
                (const multiboot_memory_entry_t *)(uintptr_t)(uint32_t)cursor;
            uint64_t next = cursor + sizeof(uint32_t) + entry->size;
            if (entry->size < sizeof(multiboot_memory_entry_t) - sizeof(uint32_t) || next > end) break;
            if (region_count < MEMORY_MAP_MAX) region_append(entry->base, entry->length, entry->type);
            else dropped++;
            cursor = next;
        }
        if (dropped) vga_log_warn("memory: %u memory map entries beyond %u ignored",
                                  dropped, MEMORY_MAP_MAX);
        if (region_count) return "multiboot memory map";
    }
    if (info->flags & MULTIBOOT_INFO_MEMORY) {
        region_append(0, (uint64_t)info->memory_lower * 1024U, MULTIBOOT_MEMORY_AVAILABLE);
        region_append(LOW_MEMORY_END, (uint64_t)info->memory_upper * 1024U, MULTIBOOT_MEMORY_AVAILABLE);
        return "multiboot mem_lower/mem_upper";
    }
    region_append(LOW_MEMORY_END, FALLBACK_MEMORY_END - LOW_MEMORY_END, MULTIBOOT_MEMORY_AVAILABLE);
    return "fallback (no memory information)";
}

static uint32_t bounded_string_length(uint32_t address, uint32_t limit) {
    const char *text = (const char *)(uintptr_t)address;
    uint32_t length = 0;
    while (length < limit && text[length]) length++;
    return length + 1;
}

/* The boot loader's own structures are not part of the kernel image but live
   in RAM it may report as available: keep them out of the pool. */
static void reserve_boot_data(uint32_t magic, uint32_t address) {
    const multiboot_info_t *info = (const multiboot_info_t *)(uintptr_t)address;
    if (magic != MULTIBOOT_BOOTLOADER_MAGIC || address == 0) return;
    range_reserve(address, (uint64_t)address + sizeof(*info));
    if (info->flags & MULTIBOOT_INFO_MEMORY_MAP) {
        range_reserve(info->memory_map_address,
                      (uint64_t)info->memory_map_address + info->memory_map_length);
    }
    if ((info->flags & MULTIBOOT_INFO_CMDLINE) && info->command_line) {
        range_reserve(info->command_line, (uint64_t)info->command_line +
                      bounded_string_length(info->command_line, PAGE_SIZE));
    }
    if ((info->flags & MULTIBOOT_INFO_MODULES) && info->modules_count && info->modules_address) {
        const multiboot_module_t *modules =
            (const multiboot_module_t *)(uintptr_t)info->modules_address;
        uint32_t count = info->modules_count > 256 ? 256 : info->modules_count;
        range_reserve(info->modules_address,
                      (uint64_t)info->modules_address + (uint64_t)count * sizeof(*modules));
        for (uint32_t index = 0; index < count; index++) {
            if (modules[index].end > modules[index].start)
                range_reserve(modules[index].start, modules[index].end);
        }
    }
    if ((info->flags & MULTIBOOT_INFO_FRAMEBUFFER) && info->framebuffer_address < PHYSICAL_LIMIT) {
        range_reserve(info->framebuffer_address, info->framebuffer_address +
                      (uint64_t)info->framebuffer_pitch * info->framebuffer_height);
    }
}

static void log_regions(const char *source) {
    vga_log_info("memory: %u regions from %s", region_count, source);
    for (uint32_t index = 0; index < region_count; index++) {
        const memory_region_t *region = &regions[index];
        uint64_t end = region->base + region->length;
        if (region->base >= PHYSICAL_LIMIT) {
            vga_log_info("memory:   above 4 GiB, type %u: ignored (no PAE)", region->type);
            continue;
        }
        if (end > PHYSICAL_LIMIT) end = PHYSICAL_LIMIT;
        vga_log_info("memory:   0x%x-0x%x %s", (uint32_t)region->base, (uint32_t)(end - 1),
                     region->type == MULTIBOOT_MEMORY_AVAILABLE ? "available" : "reserved");
    }
}

void memory_init(uint32_t multiboot_magic, uint32_t multiboot_address) {
    uint32_t kernel_end = align_up((uint32_t)(uintptr_t)&__kernel_end);
    const char *source;

    for (uint32_t index = 0; index < PAGE_ENTRIES; index++) page_directory[index] = 0;
    for (uint32_t page = 0; page < IDENTITY_PAGE_COUNT; page++) {
        page_tables[page] = page * PAGE_SIZE | PAGE_PRESENT | PAGE_WRITABLE;
    }
    for (uint32_t table = 0; table < IDENTITY_PAGE_COUNT / PAGE_ENTRIES; table++) {
        page_directory[table] = (uint32_t)&page_tables[table * PAGE_ENTRIES] |
                                PAGE_PRESENT | PAGE_WRITABLE;
    }

    for (uint32_t word = 0; word < FRAME_WORDS; word++) {
        frame_managed[word] = 0;
        frame_free[word] = 0;
    }
    managed_frames = 0;
    free_frames = 0;

    /* Available RAM first, then every other entry on top of it, so a range
       reported both ways stays reserved. */
    source = memory_map_load(multiboot_magic, multiboot_address);
    for (uint32_t index = 0; index < region_count; index++) {
        if (regions[index].type == MULTIBOOT_MEMORY_AVAILABLE)
            range_add(regions[index].base, regions[index].base + regions[index].length);
    }
    for (uint32_t index = 0; index < region_count; index++) {
        if (regions[index].type != MULTIBOOT_MEMORY_AVAILABLE)
            range_reserve(regions[index].base, regions[index].base + regions[index].length);
    }
    usable_kb = managed_frames * (PAGE_SIZE / 1024U);

    /* Frame 0 (so 0 can mean "no frame"), real-mode memory, the kernel image
       with its BSS, the user window and the boot loader's data. */
    range_reserve(0, kernel_end);
    range_reserve(USER_SPACE_BASE, USER_SPACE_TOP);
    reserve_boot_data(multiboot_magic, multiboot_address);
    free_cursor = FRAME_WORDS - 1;

    log_regions(source);
    vga_log_info("memory: %u KiB usable, %u KiB managed, kernel image ends at 0x%x",
                 usable_kb, managed_frames * (PAGE_SIZE / 1024U), kernel_end);

    kernel_directory_address = (uint32_t)(uintptr_t)page_directory;
    enable_paging((uint32_t)(uintptr_t)page_directory);
    paging_active = 1;

    heap_init(kernel_end);
    stats_publish();
}

uint32_t pmm_alloc_frame(void) {
    uint32_t flags = memory_lock();
    uint32_t word = free_cursor;
    for (;;) {
        uint32_t bits = frame_free[word];
        if (bits) {
            uint32_t bit = highest_bit(bits);
            frame_free[word] = bits & ~(1U << bit);
            free_frames--;
            free_cursor = word;
            stats_publish();
            memory_unlock(flags);
            return (word * 32U + bit) * PAGE_SIZE;
        }
        if (word == 0) break;
        word--;
    }
    free_cursor = 0;
    memory_unlock(flags);
    return 0;
}

/* Returns 0 when the frame went back to the pool, -1 when it was refused. */
static int frame_release(uint32_t frame) {
    if (!bit_get(frame_managed, frame) || bit_get(frame_free, frame)) return -1;
    bit_set(frame_free, frame);
    free_frames++;
    if ((frame >> 5) > free_cursor) free_cursor = frame >> 5;
    return 0;
}

void pmm_free_frame(uint32_t address) {
    uint32_t flags;
    uint32_t frame = address / PAGE_SIZE;
    int managed, result;
    if (address & (PAGE_SIZE - 1)) {
        vga_log_fail("pmm: free of unaligned address 0x%x ignored", address);
        return;
    }
    flags = memory_lock();
    managed = bit_get(frame_managed, frame);
    result = frame_release(frame);
    if (result == 0) stats_publish();
    memory_unlock(flags);
    if (result < 0) {
        vga_log_fail(managed ? "pmm: double free of frame 0x%x ignored"
                             : "pmm: free of unmanaged frame 0x%x ignored", address);
    }
}

int pmm_claim_range(uint32_t address, uint32_t count) {
    uint32_t flags, first = address / PAGE_SIZE;
    if ((address & (PAGE_SIZE - 1)) || count == 0 || count > FRAME_TOTAL - first) return -1;
    flags = memory_lock();
    for (uint32_t frame = first; frame < first + count; frame++) {
        if (!bit_get(frame_free, frame)) {
            memory_unlock(flags);
            return -1;
        }
    }
    for (uint32_t frame = first; frame < first + count; frame++) bit_clear(frame_free, frame);
    free_frames -= count;
    stats_publish();
    memory_unlock(flags);
    return 0;
}

void pmm_release_range(uint32_t address, uint32_t count) {
    uint32_t flags, first = address / PAGE_SIZE, refused = 0;
    if ((address & (PAGE_SIZE - 1)) || count > FRAME_TOTAL - first) return;
    flags = memory_lock();
    for (uint32_t frame = first; frame < first + count; frame++) {
        if (frame_release(frame) < 0) refused++;
    }
    stats_publish();
    memory_unlock(flags);
    if (refused) vga_log_fail("pmm: %u frames from 0x%x were not allocated", refused, address);
}

int pmm_frame_is_managed(uint32_t address) {
    return bit_get(frame_managed, address / PAGE_SIZE);
}

int pmm_frame_is_free(uint32_t address) {
    return bit_get(frame_free, address / PAGE_SIZE);
}

int memory_heap_frames_available(uint32_t frames) {
    return free_frames > MEMORY_KERNEL_RESERVE_FRAMES &&
           frames <= free_frames - MEMORY_KERNEL_RESERVE_FRAMES;
}

void memory_pmm_stats(memory_pmm_stats_t *stats) {
    uint32_t flags;
    if (!stats) return;
    flags = memory_lock();
    stats->usable_kb = usable_kb;
    stats->managed_frames = managed_frames;
    stats->free_frames = free_frames;
    stats->highest_frame = 0;
    for (uint32_t word = FRAME_WORDS; word > 0; word--) {
        if (frame_managed[word - 1]) {
            stats->highest_frame = ((word - 1) * 32U + highest_bit(frame_managed[word - 1])) * PAGE_SIZE;
            break;
        }
    }
    stats->region_count = region_count;
    memory_unlock(flags);
}

static uint32_t *active_directory(void) {
    uint32_t address;
    asm volatile ("mov %%cr3, %0" : "=r"(address));
    return (uint32_t *)(uintptr_t)address;
}

static uint32_t *table_for(uint32_t *directory, uint32_t address) {
    uint32_t entry = directory[address >> 22];
    if (!(entry & PAGE_PRESENT)) return 0;
    return (uint32_t *)(uintptr_t)(entry & PAGE_ADDRESS);
}

int memory_user_range_valid(const void *address, uint32_t size, int writable) {
    uint32_t start = (uint32_t)(uintptr_t)address;
    uint32_t end;
    if (start + size < start) return 0;
    end = start + size;
    uint32_t *directory = active_directory();
    if (start < USER_SPACE_BASE || end > USER_SPACE_TOP) return 0;
    if (size == 0) return 1;
    for (uint32_t page = start & ~(PAGE_SIZE - 1); page < end; page += PAGE_SIZE) {
        uint32_t directory_entry = directory[page >> 22];
        uint32_t *table = table_for(directory, page);
        uint32_t entry;
        if (!(directory_entry & PAGE_USER) || (writable && !(directory_entry & PAGE_WRITABLE)) || !table) return 0;
        entry = table[(page >> 12) & 0x3ff];
        if (!(entry & PAGE_PRESENT) || !(entry & PAGE_USER) ||
            (writable && !(entry & PAGE_WRITABLE))) return 0;
    }
    return 1;
}

int memory_range_valid(const void *address, uint32_t size, int user_space) {
    uint32_t start = (uint32_t)(uintptr_t)address;
    uint32_t end;
    if (user_space) return memory_user_range_valid(address, size, 0);
    if (start + size < start) return 0;
    end = start + size;
    return start >= 0x00100000U && end <= 0xfffff000U;
}

int memory_address_space_create(memory_address_space_t *address_space) {
    uint32_t frame;
    if (!address_space || !kernel_directory_address) return -1;
    frame = pmm_alloc_frame();
    if (!frame) return -1;
    address_space->directory = (uint32_t *)(uintptr_t)frame;
    for (uint32_t index = 0; index < PAGE_ENTRIES; index++) {
        address_space->directory[index] = page_directory[index];
    }
    for (uint32_t address = USER_SPACE_BASE; address < USER_SPACE_TOP; address += 0x400000U) {
        address_space->directory[address >> 22] = 0;
    }
    return 0;
}

void memory_address_space_activate(const memory_address_space_t *address_space) {
    uint32_t directory = address_space && address_space->directory ?
                         (uint32_t)(uintptr_t)address_space->directory : kernel_directory_address;
    enable_paging(directory);
}

void memory_address_space_destroy(memory_address_space_t *address_space) {
    if (!address_space || !address_space->directory ||
        (uint32_t)(uintptr_t)address_space->directory == kernel_directory_address) return;
    for (uint32_t address = USER_SPACE_BASE; address < USER_SPACE_TOP; address += 0x400000U) {
        uint32_t directory_index = address >> 22;
        uint32_t entry = address_space->directory[directory_index];
        uint32_t *table;
        if (!(entry & PAGE_PRESENT)) continue;
        table = (uint32_t *)(uintptr_t)(entry & PAGE_ADDRESS);
        for (uint32_t index = 0; index < PAGE_ENTRIES; index++) {
            if ((table[index] & (PAGE_PRESENT | PAGE_USER)) == (PAGE_PRESENT | PAGE_USER)) {
                pmm_free_frame(table[index] & PAGE_ADDRESS);
            }
        }
        pmm_free_frame(entry & PAGE_ADDRESS);
        address_space->directory[directory_index] = 0;
    }
    pmm_free_frame((uint32_t)(uintptr_t)address_space->directory);
    address_space->directory = 0;
}

static int user_map_into(uint32_t *directory, uint32_t address, uint32_t size, int writable) {
    uint32_t start, end;
    if (!size || address + size < address) return -1;
    end = address + size;
    if (address < USER_SPACE_BASE || end > USER_SPACE_TOP) return -1;
    start = address & ~(PAGE_SIZE - 1);
    end = align_up(end);
    for (uint32_t page = start; page < end; page += PAGE_SIZE) {
        uint32_t directory_index = page >> 22;
        uint32_t table_index = (page >> 12) & 0x3ff;
        uint32_t *table;
        uint32_t frame;
        if (!(directory[directory_index] & PAGE_PRESENT)) {
            frame = pmm_alloc_frame();
            if (!frame) return -1;
            table = (uint32_t *)(uintptr_t)frame;
            for (uint32_t index = 0; index < PAGE_ENTRIES; index++) table[index] = 0;
            directory[directory_index] = frame | PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER;
        } else {
            if (!(directory[directory_index] & PAGE_USER)) return -1;
            table = table_for(directory, page);
        }
        if (!(table[table_index] & PAGE_PRESENT)) {
            frame = pmm_alloc_frame();
            if (!frame) return -1;
            uint8_t *bytes = (uint8_t *)(uintptr_t)frame;
            for (uint32_t index = 0; index < PAGE_SIZE; index++) bytes[index] = 0;
            table[table_index] = frame | PAGE_PRESENT | PAGE_USER |
                                 (writable ? PAGE_WRITABLE : 0);
        } else if (writable) {
            table[table_index] |= PAGE_WRITABLE;
        }
    }
    return 0;
}

static int user_protect_into(uint32_t *directory, uint32_t address, uint32_t size, int writable) {
    uint32_t end;
    if (!size || address + size < address) return -1;
    end = address + size;
    if (address < USER_SPACE_BASE || end > USER_SPACE_TOP) return -1;
    for (uint32_t page = address & ~(PAGE_SIZE - 1); page < end; page += PAGE_SIZE) {
        if (!(directory[page >> 22] & PAGE_USER)) return -1;
        uint32_t *table = table_for(directory, page);
        uint32_t *entry;
        if (!table) return -1;
        entry = &table[(page >> 12) & 0x3ff];
        if ((*entry & (PAGE_PRESENT | PAGE_USER)) != (PAGE_PRESENT | PAGE_USER)) return -1;
        if (writable) *entry |= PAGE_WRITABLE;
        else *entry &= ~PAGE_WRITABLE;
    }
    return 0;
}

int memory_user_map_into(const memory_address_space_t *address_space, uint32_t address,
                         uint32_t size, int writable) {
    if (!address_space || !address_space->directory) return -1;
    return user_map_into(address_space->directory, address, size, writable);
}

int memory_user_protect_into(const memory_address_space_t *address_space, uint32_t address,
                             uint32_t size, int writable) {
    if (!address_space || !address_space->directory) return -1;
    return user_protect_into(address_space->directory, address, size, writable);
}

int memory_user_unmap_into(const memory_address_space_t *address_space, uint32_t address,
                           uint32_t size) {
    uint32_t end = address + size;
    if (!address_space || !address_space->directory) return -1;
    if (((address | size) & (PAGE_SIZE - 1)) || end < address ||
        address < USER_SPACE_BASE || end > USER_SPACE_TOP) return -1;
    for (uint32_t page = address; page < end; page += PAGE_SIZE) {
        uint32_t *table = table_for(address_space->directory, page);
        uint32_t *entry;
        uint32_t frame;
        if (!table) continue;
        entry = &table[(page >> 12) & 0x3ff];
        if ((*entry & (PAGE_PRESENT | PAGE_USER)) != (PAGE_PRESENT | PAGE_USER)) continue;
        frame = *entry & PAGE_ADDRESS;
        *entry = 0;
        /* Before the frame can have another owner: a stale TLB entry would let
           this process keep writing to it. */
        asm volatile ("invlpg (%0)" : : "r"(page) : "memory");
        pmm_free_frame(frame);
    }
    return 0;
}

int memory_user_copy_into(const memory_address_space_t *address_space, uint32_t user_address,
                          const void *kernel_buffer, uint32_t size) {
    if (!address_space || !address_space->directory || !kernel_buffer) return -1;
    if (user_address < USER_SPACE_BASE || user_address + size < user_address ||
        user_address + size > USER_SPACE_TOP) return -1;
    {
        const uint8_t *source = kernel_buffer;
        uint32_t offset = 0;
        while (offset < size) {
            uint32_t page = (user_address + offset) & ~(PAGE_SIZE - 1);
            uint32_t page_offset = (user_address + offset) - page;
            uint32_t chunk = PAGE_SIZE - page_offset;
            uint32_t *table;
            uint32_t entry;
            if (page + PAGE_SIZE > USER_SPACE_TOP) chunk = size - offset;
            if (chunk > size - offset) chunk = size - offset;
            if (!(address_space->directory[page >> 22] & PAGE_PRESENT)) return -1;
            table = table_for(address_space->directory, page);
            if (!table) return -1;
            entry = table[(page >> 12) & 0x3ff];
            if (!(entry & PAGE_PRESENT)) return -1;
            {
                uint8_t *destination = (uint8_t *)(uintptr_t)((entry & PAGE_ADDRESS) + page_offset);
                for (uint32_t index = 0; index < chunk; index++) destination[index] = source[offset + index];
            }
            offset += chunk;
        }
    }
    return 0;
}

int memory_user_map(uint32_t address, uint32_t size, int writable) {
    uint32_t start, end;
    uint32_t *directory = active_directory();
    if (!size || address + size < address) return -1;
    end = address + size;
    if (address < USER_SPACE_BASE || end > USER_SPACE_TOP) return -1;
    start = address & ~(PAGE_SIZE - 1);
    end = align_up(end);
    for (uint32_t page = start; page < end; page += PAGE_SIZE) {
        uint32_t directory_index = page >> 22;
        uint32_t table_index = (page >> 12) & 0x3ff;
        uint32_t *table;
        uint32_t frame;
        if (!(directory[directory_index] & PAGE_PRESENT)) {
            frame = pmm_alloc_frame();
            if (!frame) return -1;
            table = (uint32_t *)(uintptr_t)frame;
            for (uint32_t index = 0; index < PAGE_ENTRIES; index++) table[index] = 0;
            directory[directory_index] = frame | PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER;
        } else {
            if (!(directory[directory_index] & PAGE_USER)) return -1;
            table = table_for(directory, page);
        }
        if (!(table[table_index] & PAGE_PRESENT)) {
            frame = pmm_alloc_frame();
            if (!frame) return -1;
            uint8_t *bytes = (uint8_t *)(uintptr_t)frame;
            for (uint32_t index = 0; index < PAGE_SIZE; index++) bytes[index] = 0;
            table[table_index] = frame | PAGE_PRESENT | PAGE_USER |
                                 (writable ? PAGE_WRITABLE : 0);
        } else if (writable) {
            table[table_index] |= PAGE_WRITABLE;
        }
        asm volatile ("invlpg (%0)" : : "r"(page) : "memory");
    }
    return 0;
}

int memory_user_protect(uint32_t address, uint32_t size, int writable) {
    uint32_t end;
    uint32_t *directory = active_directory();
    if (!size || address + size < address) return -1;
    end = address + size;
    if (address < USER_SPACE_BASE || end > USER_SPACE_TOP) return -1;
    for (uint32_t page = address & ~(PAGE_SIZE - 1); page < end; page += PAGE_SIZE) {
        if (!(directory[page >> 22] & PAGE_USER)) return -1;
        uint32_t *table = table_for(directory, page);
        uint32_t *entry;
        if (!table) return -1;
        entry = &table[(page >> 12) & 0x3ff];
        if ((*entry & (PAGE_PRESENT | PAGE_USER)) != (PAGE_PRESENT | PAGE_USER)) return -1;
        if (writable) *entry |= PAGE_WRITABLE;
        else *entry &= ~PAGE_WRITABLE;
        asm volatile ("invlpg (%0)" : : "r"(page) : "memory");
    }
    return 0;
}

int paging_enabled(void) { return paging_active; }
