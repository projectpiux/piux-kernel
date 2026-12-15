# Memory management

Piux manages memory in three layers, all in `kernel/core/`:

| Layer | File | Role |
|---|---|---|
| Physical memory manager (PMM) | `memory.c` | Which 4 KiB frames of RAM exist, which are free |
| Kernel heap | `heap.c` | `kmalloc()` / `kfree()` for kernel objects of any size |
| Paging | `memory.c` | Kernel identity map, per-process address spaces |

`memory_test.c` holds a boot-time self-test (see [Testing](#testing)).

## Address space

The kernel page tables identity-map the whole 32-bit physical space, so the
kernel reaches any frame through its physical address. Each process gets a
page directory that copies the kernel one and replaces the user window
`[0x80000000, 0x84000000)` (`USER_SPACE_BASE`..`USER_SPACE_TOP`) with the
process's own pages.

Two rules follow from this design:

- **Only RAM below 4 GiB is used.** There is no PAE; memory map entries above
  4 GiB are logged and ignored.
- **The user window is never handed out as physical memory.** While a process
  directory is active (always, inside a syscall) the identity mapping of those
  physical addresses is replaced, so the kernel could not reach such a frame.
  On machines with more than 2 GiB of RAM these 64 MiB are reserved like
  firmware memory and show up as used.

## Memory detection

`memory_init(magic, multiboot_info)` reads, in order of preference:

1. the Multiboot memory map (flag bit 6), walked by `entry->size + 4`;
2. `mem_lower` / `mem_upper` (flag bit 0);
3. a fallback of 1–32 MiB (the documented minimum), with a warning.

The map is copied into a private array before anything is allocated. Type 1
("available") ranges are added to the pool first, rounded inwards to whole
frames; every other type is then removed, rounded outwards, so a range
reported both ways stays reserved. Finally the PMM removes:

- everything below the end of the kernel image (`__kernel_end`): frame 0,
  real-mode memory, the kernel and its BSS;
- the user window;
- the boot loader's data: the Multiboot info structure, the memory map, the
  command line, the module list and modules, the framebuffer.

The regions and the totals are logged at boot (console and serial port).

## Physical memory manager

Two bitmaps with one bit per frame over the full 4 GiB (128 KiB each):

- `frame_managed`: the frame is RAM the PMM owns.
- `frame_free`: the frame is managed and not allocated.

Keeping both lets `pmm_free_frame()` refuse frames it never handed out
(kernel image, firmware areas, MMIO) and double frees. Both are logged and
ignored.

```c
uint32_t pmm_alloc_frame(void);      /* frame address, 0 when exhausted */
void pmm_free_frame(uint32_t address);
```

Frames are handed out top-down. `free_cursor` remembers the highest bitmap
word that can still hold a free frame, so a search skips the exhausted top of
memory and costs O(1) amortised. Page directories, page tables and user pages
(ELF segments, stacks) all come from here, and `memory_address_space_destroy()`
returns them when a process is reaped.

The exported counters `system_memory_total_kb`, `_free_kb` and `_used_kb`
are refreshed on every allocation and free. `/proc/meminfo` (`MemTotal`,
`MemFree`, `MemUsed`), `top` and `SYS_SYSTEM_INFO` therefore show live values.
"Used" counts everything that is not free: kernel image, heap, page tables,
processes and reserved holes such as the user window.

## Kernel heap

The heap is one contiguous range that starts at the first page after the
kernel image and grows upwards. It claims the frames right above its top from
the PMM, while single frames are taken from the top of RAM. The two meet only
when memory is exhausted.

```c
void *kmalloc(uint32_t size);                          /* 16-byte aligned */
void *kmalloc_aligned(uint32_t size, uint32_t align);  /* power of two, <= 1 MiB */
void kfree(void *address);
```

- **Blocks.** The heap is tiled by blocks, each starting with a 32-byte
  header: magic, size, size of the previous block, requested size, free-list
  links and a check word. A permanent end-marker header closes the heap.
- **Boundary tags.** Both neighbours of a block are found in O(1), so a freed
  block merges with free neighbours immediately. Two free blocks are never
  adjacent.
- **Free list.** A doubly linked LIFO list, searched first-fit. A block
  larger than needed is split and the remainder goes back on the list.
- **Alignment.** A leading gap is left in front of an aligned payload only if
  it is large enough to remain a free block of its own.
- **Growth and shrinking.** When nothing fits, the heap grows by at least
  64 KiB. When the last block becomes free, pages beyond 64 KiB above the
  heap base go back to the PMM, if at least 128 KiB can be released.
- **Failures.** `kmalloc(0)`, requests above 1 GiB, invalid alignments and
  exhausted memory return 0.

### Corruption checks

- The check word covers every header field and the header's own address. It
  is verified each time the allocator reads a header.
- A 4-byte canary after the requested bytes catches writes past the end of a
  block when the block is freed.
- The first 64 KiB of a freed payload are filled with `0xdd`, so a use after
  free reads garbage instead of plausible data. The cap keeps `kfree()` short,
  since it runs with interrupts masked.
- A damaged header or canary means the heap can no longer be trusted. The
  kernel stops with a panic that names the problem.
- A pointer that `kmalloc()` never returned, or a double free, is a caller
  bug that leaves the heap intact. It is logged and ignored.
- `memory_heap_check()` walks the whole heap and reports inconsistencies
  instead of panicking. It is meant for tests and diagnostics.

All allocator entry points run with interrupts masked. The kernel is
uniprocessor, so this keeps the timer and the scheduler out of the critical
sections.

### Users

Today the only `kmalloc()` caller in the core is the module loader: a 4 MiB
page-aligned arena allocated once by `module_init()`. `kmalloc` and `kfree`
are also exported to modules through the kernel symbol table.

## Testing

```sh
make BUILD_DIR=build/memtest MEMTEST=1   # kernel that runs memory_selftest() at boot
```

Use a separate `BUILD_DIR` (or `make clean` before and after): make does not
rebuild objects when only the flags change.

The self-test runs after the modules are loaded and before init starts. It
logs on the console and on COM1 (`-serial file:memtest.log` in QEMU) and ends
with `memtest: all N checks passed` or the list of failed checks. It covers:

- memory detection, and that the kernel image, low memory and the user window
  are never allocatable;
- frame reuse, refused double frees and frees of unmanaged frames;
- PMM exhaustion and recovery;
- mixed sizes and alignments, overlap and content checks, reuse of freed
  blocks, coalescing and invalid frees;
- 20,000 random allocations and frees with periodic consistency checks;
- heap exhaustion and recovery.

The refused frees log `[ FAILED ]` lines on purpose; the test announces them
first.

## Limits

- 32-bit physical addresses only (no PAE): RAM above 4 GiB is ignored.
- The kernel BSS is about 16.6 MiB (4 MiB of identity page tables, 8 MiB of
  video back buffer, 2 MiB RAM filesystem) and sits in RAM permanently.
- The heap must be physically contiguous above the kernel. Once single-frame
  allocations reach it from the top, it can no longer grow.
  It also stops below the user window, so it can never exceed about 2 GiB.
- The user window is fixed at 64 MiB per process. User pages are mapped
  eagerly (no demand paging or copy-on-write), so a program's whole BSS is
  allocated and cleared at load time.
- Unloaded module images stay in the module arena (see `docs/MODULES.md`).
