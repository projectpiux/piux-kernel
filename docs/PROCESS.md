# Process management

How Piux creates, runs, suspends and ends programs. Everything here is i386,
one CPU, ring 3 programs over `int 0x80`. The code is in `kernel/core/`:

| File | Role |
|---|---|
| `process.c`, `process.h` | Process structure, list, spawn, wait, exit, scheduler, sleep, heap break |
| `switch.asm`, `context.h` | Kernel context save and restore, first entry in ring 3 |
| `fpu.c`, `fpu.h` | x87, MMX and SSE registers |
| `timer.c`, `timer.h` | Clock, end of sleeps, preemption of ring 3 |
| `elf.c` | Loads a program into a new address space |
| `files.c`, `handles.c` | Open files of each process |
| `panic_entry.asm`, `panic.c` | Processor exceptions: end of the program, or kernel panic |
| `job.c` | Output of background programs |

`user/process_test.c` tests all of it (see [Testing](#testing)).

## The process structure

A process is a `process_t` allocated with `kmalloc` when it is created and
freed when its exit status is collected. Four more blocks have the same life:
the kernel stack (8 KiB), the arguments and the environment (each exactly as
long as needed), and the address space.

All processes are in one circular doubly linked list. Its anchor is the
kernel's own thread, pid 0, which is static: it booted the machine, waits for
init, and runs when nobody else can.

Rules that keep the list safe:

- A process is built completely (memory, program, FPU state) and only then
  inserted. If anything fails, what was allocated is freed and the caller gets
  -1; the rest of the system never sees the process.
- The list changes only with interrupts masked, because the timer walks it.
- A process leaves the list before its memory is freed.
- The kernel stack of a process that ends is still in use until the scheduler
  has switched away, so the structure and the stack are freed by whoever
  collects the exit status, never by the process itself.

The last words of every kernel stack hold a canary, checked each time the
process leaves the CPU. A damaged canary stops the kernel with a panic, because
the memory below the stack belongs to somebody else.

Modules must not read `process_t`. They call `process_info(pid, &info)`, which
copies the public fields; the structure can then change without breaking a
module already on disk. A `vfs.mod` built before this function existed still
works, but shows a wrong entry point and wrong arguments in `/proc/<pid>`: run
`make install-user-programs` after updating the kernel.

## States

```text
 spawn ──> READY <──────────> RUNNING ──> ZOMBIE ──> freed
             ^                 │   │        (exit)   (parent's SYS_WAIT,
             │   event         │   │                  or its own exit)
             ├──── BLOCKED <───┘   │
             │   deadline          │
             └──── SLEEPING <──────┘
```

- **BLOCKED** waits for an event: a message, the exit of a child, room in the
  buffer of a job. Whoever causes the event makes the process ready, and the
  process checks its condition again when it runs.
- **SLEEPING** waits for a time. Only the timer ends it.
- **ZOMBIE** has ended. Its program memory, heap, page tables, files and jobs
  are already released; the structure and the kernel stack wait for the parent.
  Children that are still alive pass to init, children already dead are freed.

## Scheduler

Round robin: the ready process that has waited longest for its turn. Its time
slice is 2 ticks (20 ms). Two rules are added to the round:

- A process whose sleep has just ended runs first, so its delay does not grow
  with the number of busy processes.
- The process it interrupted runs next and finishes its slice.

A process gets this precedence once, then some other kind of choice must come
before it can have it again: programs that sleep often cannot starve the others.

Kernel code is never preempted, and system calls run with interrupts masked. The
CPU changes hands when the timer interrupts ring 3, when a process blocks, and at
`process_preempt_point()`: the end of every system call and, in a long
`SYS_READ`, after each 32 KiB. There the process holds nothing of the kernel.

`process_schedule()` is the only place that picks a process and
`switch_process()` the only one that changes it. A switch saves and loads, in
order: FPU registers, kernel context (the callee-saved registers, stack and
flags), the stack for the next entry from ring 3 (`TSS.esp0`), and the address
space (CR3). The general registers of the program are already on its kernel
stack, saved by the interrupt or system call entry.

A new program starts with all general registers at zero, clean flags and a clean
FPU state. The entries from ring 3 execute `cld`, since the C code of the kernel
needs the direction flag clear and a program may have set it.

When nothing is ready the kernel thread executes `sti; hlt` and looks again
after each interrupt, so an idle machine uses no CPU.

## FPU and SSE

`fpu_init()` reads CPUID at boot (and falls back to a probe on CPUs without it)
and chooses:

| CPU | Instructions | Covers |
|---|---|---|
| FXSR (Pentium II and later) | `FXSAVE` / `FXRSTOR` | x87, MMX and, if present, SSE and MXCSR |
| x87 only | `FNSAVE` / `FRSTOR` | x87 and MMX |
| no FPU | none | `CR0.EM` is set: FPU instructions raise #NM |

It logs the choice: `fpu: x87 state switched with FXSAVE, SSE enabled`.

- The switch is **eager**: every process switch saves and loads the registers.
  The lazy scheme needs an #NM handler that resumes the program, and leaves the
  registers of one process in the CPU while another runs. The eager one has
  neither problem and costs a few hundred cycles per switch.
- The state is 512 bytes inside `process_t`, aligned to 16 bytes as FXSAVE
  requires; `kmalloc` guarantees that alignment.
- New processes get a fixed initial image: x87 control word `0x037F`, MXCSR
  `0x1F80`, all registers empty or zero. Nothing of the previous program leaks.
- The kernel and the modules are compiled with `-mgeneral-regs-only`, so
  kernel code cannot damage the registers of the program that called it.
- AVX is not enabled (`CR4.OSXSAVE` stays clear), so AVX instructions fault.

## Heap of a process: `SYS_BRK`

```text
0x80000000  program (code, data, BSS)
            heap_start = end of the program, page aligned
            heap ───> grows up to the break
            ...
0x83FE0000  heap_limit: 64 KiB never mapped
0x83FF0000  stack (64 KiB)
0x84000000  end of user space
```

`SYS_BRK` takes the new break and returns the break in force afterwards. That is
the requested address if the call worked and the old one if it did not, so
asking for 0 reads it. There is no separate error code. Addresses in user space
have the top bit set: compare them as unsigned, or only for equality.

- Pages are mapped, zeroed, when the break enters them, and returned to the PMM
  when it leaves them. Mapping is immediate, so memory that was granted can
  always be used.
- The request is refused below `heap_start`, above `heap_limit`, or if memory
  is short. A request that fails half way is undone.
- Heaps may not take the last 1 MiB of free memory
  (`MEMORY_KERNEL_RESERVE_FRAMES`): a program that allocates without end is
  refused, while the kernel can still start programs.
- Each process has its own heap. It is freed when the process ends.

Libraries on top of it:

| Where | Functions |
|---|---|
| `user/lib/api.h` (gcc programs) | `user_brk`, `user_sbrk` (`USER_SBRK_FAILED` on error) |
| `piux.h` (`cc` programs) | `alloc`: takes 64 KiB at a time from the break, never freed |
| `unistd.h` (`cc` programs) | `brk`, `sbrk` |
| `stdlib.h` (`cc` programs) | `malloc`, `free`, `calloc`, `realloc` |
| `user/lib/heap.h` (gcc programs) | `user_malloc`, `user_free`, `user_realloc`: memory freed at the end of the heap goes back to the kernel |

`docs/CC.md` describes those for `cc`.

## The clock

`timer_now_us()` and `timer_ticks()` read the time stamp counter of the CPU
(TSC). A tick is a unit of time, 10 ms, and not a count of interrupts. The kernel
used to add one for each timer interrupt: system calls run with interrupts
masked and an 8259 remembers a single pending interrupt, so a call of 700 ms
counted as one tick and the clock lost the rest.

- **Calibration.** At boot the TSC is compared with the PIT for 40 ms, three
  times, and the middle result is used if another one agrees within 1%. The log
  shows it: `timer: time stamp counter at 2099809 kHz`. It takes 0.15 s.
- **Timer interrupt.** The PIT works in one-shot mode. At each interrupt the
  kernel asks for the next one: the end of the tick, or the end of the first
  sleep if that is sooner. `timer_request()` brings it forward when a process
  goes to sleep.
- **Long operations.** The disk driver calls `timer_let_interrupts_in()` after
  each sector. The handlers of the timer, the mouse and the keyboard run there,
  but the process does not change.
- **Without a TSC** (486), or if the calibration fails, the PIT is periodic and
  the clock counts its interrupts. The interruptions of the disk driver keep it
  right there too; any other system call longer than 10 ms would delay it.

## Sleep: `SYS_SLEEP`

`SYS_SLEEP` takes milliseconds and blocks the caller. It returns 0, or the
milliseconds left if the sleep ended early. Nothing can end one early yet; the
value is there for signals.

- The process stores the moment at which it must wake, in microseconds, and
  becomes SLEEPING. It is not scheduled until then. There is no separate queue,
  so a process that goes away leaves nothing behind.
- The kernel keeps the earliest deadline. The list is walked only when it has
  passed.
- A sleep is never shorter than requested. On an idle machine it is about 0.1 ms
  longer. While another process is inside a system call the sleeper waits for its
  next preemption point: 12 ms at most were measured with a process that reads a
  large file again and again.
- Without a TSC the precision is that of the ticks: up to 20 ms longer.
- 0 gives up the CPU and returns at once.
- A message sent to a sleeping process waits in its mailbox. A child that ends
  waits as a zombie. Neither shortens the sleep.

Wrappers: `user_sleep_ms`, `user_sleep`, `user_usleep` in `user/lib/api.h`, and
`sleep`, `usleep` in `unistd.h`.

A short sleep is really short now: a loop around `user_sleep_ms(1)` runs about a
thousand times per second. The desktop, after half a second without input, looks
for events every 10 ms.

## Open files

Each process has its own table of 32 descriptors (`file_table_t`, inside
`process_t`). The same number in two processes means two different files.

- 0, 1 and 2 are the console, shared by everybody. They cannot be closed.
- `SYS_OPEN` gives the lowest free number from 3 on. A process that has used them
  all gets -1; the others are not affected.
- An entry points to an `open_file_t`, which counts its references and closes the
  file when the last one goes. Today every open file has one reference. `dup`,
  `dup2` and `fork` will add others to the same object, which holds the position
  in the file, as POSIX requires.
- A new process gets only 0, 1 and 2: nothing is inherited from the parent.
- The table is closed when the process ends, in whatever way.

Below there is the VFS, which knows nothing about processes: it returns numbers
of its own from a table (`handles.c`) that grows with use.

## Errors of a program

A processor exception raised by ring 3 ends the program and nothing else
(`process_handle_user_exception`):

- the kernel log, on the console and on COM1, gets the name, pid, exception,
  address and registers;
- the Terminal that started the program shows one line, such as
  `/usr/bin/process-test: Page Fault at 0x80001428, read of 0x00100000 (not allowed)`;
- the exit status is 128 + the number of the exception: 142 for a page fault, 141
  for a general protection fault, 134 for an invalid instruction, 128 for a
  division by zero;
- memory, files, jobs and an open frame of the screen are released as for a
  normal end, and the parent collects the status.

An exception raised by the kernel is still a kernel panic, with its report on the
screen and on COM1, also when the kernel was working for a program. So are a double fault, a machine check and an NMI,
whatever the CPU was doing. Programs can execute only `int 0x80`, `int3` and
`into`: any other `int n` is a general protection fault of the program.

If the program is init, or init has nothing left to run, the recovery shell
starts. Init restarts the desktop when it ends, but gives up after five times in
a row within 10 seconds of the start (`docs/INIT.md`).

## System calls added or changed

Arguments are in EBX, ECX, EDX and the result in EAX, as for all the others.
No existing number changed.

| Number | Call | Result |
|---|---|---|
| 38 | `SYS_BRK(address)` | the break in force after the call |
| 39 | `SYS_SLEEP(milliseconds)` | 0, or the milliseconds left |
| 27 | `SYS_GETARGS(buffer, size)` | 0; copies at most `size` bytes with the final NUL |

`SYS_GETARGS` used to ignore ECX and fill 128 bytes. Programs that pass 0 there
still get at most 128 bytes. With buffer and size both 0 it returns the length
of the arguments.

A blocking `SYS_IPC` receive can now return -4 (`PROCESS_IPC_CHILD_EXITED`): a
child ended while the caller was waiting for messages and can be collected. The caller
does so with `SYS_WAIT` and waits again. Each exit is reported once.

## Limits

| What | Limit | Reason |
|---|---|---|
| Processes | RAM / 256 KiB, at least 32 | a minimal process takes about 120 KiB, so a small program that starts copies of itself without end stops before it has taken all the memory |
| Arguments | 4095 bytes | one page: the longest string the system calls accept |
| Environment | 4096 bytes in all | one page per process |
| Program path | 255 bytes | the VFS keeps no more |
| Program file | 256 KiB | static buffer of the ELF loader |
| Heap | the space between the program and the stack, below 64 MiB | size of the user window |
| Open files | 32 per process, console included | size of the table in `process_t`; no limit for the whole system but memory |

The boot log shows the first one: `process: up to 958 processes` with 256 MiB.
The lines typed in the shell are still limited to 255 bytes; longer arguments are
for programs that start other programs.

## Known problems

- **A system call keeps the CPU until it ends**, or until its next preemption
  point. The clock stays right, but a sleeper waits: writing a large file, for
  instance, is one operation. Preempting the kernel requires its paths to be
  reentrant, or locks.
- **`SYS_WRITE` on a file works only from position 0**, with the whole content:
  it is a limit of the ext2 driver.
- **Devices have no permissions**: any program can open `/dev/hda` and write to it.
- **The clock trusts the TSC.** On processors of about 2000-2007 that change
  frequency to save power, its speed may change with them.
- **No way to end another process**, hence no way to interrupt a sleep or a wait.
- **No demand paging.** A heap or a BSS takes its memory at once: large buffers
  belong in the heap, allocated when they are needed.
- **No priorities**, and the next process is found by walking the list, which
  with thousands of blocked processes takes time.

## Testing

`make install-user-programs` installs `/usr/bin/process-test`:

```text
process-test                  # every group except fpu87, limit and output
process-test sleep stress     # only these groups
```

| Group | Checks |
|---|---|
| `spawn` | creation, exit status, many children, errors, receives ended by a child |
| `regs` | general registers and flags of busy processes across preemption |
| `fpu`, `fpu87` | clean initial state; x87, MXCSR and XMM isolation (`fpu87`: x87 only) |
| `brk` | growth, shrinking, zeroed memory, refused addresses, separate heaps |
| `oom` | several processes that allocate until refused, then recovery |
| `sleep` | duration, order, overlap, no CPU used, messages, orphans |
| `timer` | delay of each sleep, alone, during long system calls and with busy processes; the clock during 3 s of long system calls (needs a TSC) |
| `args` | arguments and environment up to their limits |
| `fd` | separate tables, the same file in several processes, closing, invalid numbers, exhaustion, leaks |
| `files` | descriptors left open by programs that end |
| `fault` | 20 kinds of processor exception, with files, heap, children or a frame open, while other processes run |
| `stress` | 100 processes at once, 160 short ones, memory accounted to the KiB |
| `limit` | processes until the kernel refuses (slow with much memory) |
| `output` | six processes writing at once; run it from the Terminal |

It prints one line per check and saves them in `/tmp/process-test.log`. The exit
status is the number of failed checks. It also runs from the Terminal with 64 MiB
and every application open. On QEMU without KVM two checks are skipped or relaxed,
since it does not raise SSE exceptions and does not check null selectors.

The `timer` group compares the clock with the TSC, from which the clock comes: to
check the calibration, compare `/proc/uptime` with the clock of the host.

`/proc/<pid>/status` shows state, heap, CPU ticks and number of switches;
`/proc/meminfo` the kernel heap (`KernelHeap`, `KernelHeapFree`, `KernelBlocks`).
A number of blocks that keeps growing is a leak.
