#ifndef MEMORY_H
#define MEMORY_H

#include <stdint.h>

#define PAGE_SIZE 4096
#define USER_SPACE_BASE 0x80000000U
#define USER_SPACE_SIZE (64U * 1024U * 1024U)
#define USER_SPACE_TOP (USER_SPACE_BASE + USER_SPACE_SIZE)
#define USER_STACK_SIZE (64U * 1024U)

typedef struct {
	uint32_t *directory;
} memory_address_space_t;

/* Snapshot of the physical memory manager, see memory_pmm_stats(). */
typedef struct {
    uint32_t usable_kb;        /* RAM below 4 GiB the firmware reports as available */
    uint32_t managed_frames;   /* frames the PMM may hand out (usable minus reserved) */
    uint32_t free_frames;      /* managed frames not allocated right now */
    uint32_t highest_frame;    /* address of the highest managed frame */
    uint32_t region_count;     /* entries found in the Multiboot memory map */
} memory_pmm_stats_t;

/* Snapshot of the kernel heap, see memory_heap_stats(). */
typedef struct {
    uint32_t base;             /* first byte of the heap */
    uint32_t top;              /* first byte past the heap */
    uint32_t used_bytes;       /* bytes held by live blocks, headers included */
    uint32_t free_bytes;       /* bytes held by free blocks, headers included */
    uint32_t used_blocks;
    uint32_t free_blocks;
} memory_heap_stats_t;

/* Boot: parses the Multiboot memory map, builds the frame bitmap, turns paging
   on and opens the kernel heap. Takes the raw values handed over by the boot
   stub (EAX magic and EBX info pointer). */
void memory_init(uint32_t multiboot_magic, uint32_t multiboot_address);

/* Kernel heap. kmalloc() returns 16-byte aligned memory or 0; the content is
   not cleared. kmalloc_aligned() accepts any power-of-two alignment up to
   1 MiB. kfree(0) is a no-op; freeing an unknown pointer or the same pointer
   twice is reported and ignored, a damaged heap stops the kernel. */
void *kmalloc(uint32_t size);
void *kmalloc_aligned(uint32_t size, uint32_t alignment);
void kfree(void *address);
void memory_heap_stats(memory_heap_stats_t *stats);
int memory_heap_check(void);

/* Physical frames (4 KiB). pmm_alloc_frame() returns a frame address, or 0
   when memory is exhausted: frame 0 is never managed, so 0 is unambiguous. */
uint32_t pmm_alloc_frame(void);
void pmm_free_frame(uint32_t address);
int pmm_frame_is_managed(uint32_t address);
int pmm_frame_is_free(uint32_t address);
void memory_pmm_stats(memory_pmm_stats_t *stats);

/* Frames the heap of a process may not take (SYS_BRK): without them a program
   that allocates without end would leave the kernel unable to create processes
   or to load modules. Starting a program is not restricted, as its size is
   fixed and the desktop needs nearly all of a 64 MiB machine. */
#define MEMORY_KERNEL_RESERVE_FRAMES 256U

/* True when a process heap can take `frames` more and leave the reserve. */
int memory_heap_frames_available(uint32_t frames);

int memory_range_valid(const void *address, uint32_t size, int user_space);
int memory_user_range_valid(const void *address, uint32_t size, int writable);
int memory_address_space_create(memory_address_space_t *address_space);
void memory_address_space_activate(const memory_address_space_t *address_space);
void memory_address_space_destroy(memory_address_space_t *address_space);
int memory_user_map(uint32_t address, uint32_t size, int writable);
int memory_user_map_into(const memory_address_space_t *address_space, uint32_t address,
                         uint32_t size, int writable);
int memory_user_protect_into(const memory_address_space_t *address_space, uint32_t address,
                             uint32_t size, int writable);
/* Gives the frames of the range back to the PMM; pages that are not mapped are
   skipped. Address and size must be page aligned. The page tables stay until
   the address space is destroyed. */
int memory_user_unmap_into(const memory_address_space_t *address_space, uint32_t address,
                           uint32_t size);
int memory_user_copy_into(const memory_address_space_t *address_space, uint32_t user_address,
                          const void *kernel_buffer, uint32_t size);
int memory_user_protect(uint32_t address, uint32_t size, int writable);
int paging_enabled(void);

/* Built with `make MEMTEST=1`: exercises the PMM and the heap at boot and
   reports on the console and on the serial port. Returns the failure count. */
int memory_selftest(void);

#endif
