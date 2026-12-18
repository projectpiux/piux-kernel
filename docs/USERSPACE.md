# User and Kernel Space

## Current boundary

The kernel keeps its identity mapping supervisor-only. Every user process gets
its own page directory over `0x80000000`-`0x84000000`, an 8 KiB kernel stack,
its own FPU/SSE registers and a heap that `SYS_BRK` moves. A round-robin
scheduler preempts ring-3 code from the timer (see "Background jobs" below).
`docs/PROCESS.md` describes processes in detail: structure, states, FPU, heap,
sleep and limits. `process_spawn_user` loads an ELF asynchronously; `SYS_WAIT` blocks a
parent until a child exits, zombies keep the exit status until reaped, and
orphans are re-parented to PID 1. `SYS_IPC` provides a small generic mailbox
(see `docs/INIT.md` for the versioned PIUX-IPC/1 protocol built on top).
PID 1 is `/sbin/init.elf`; if it is missing or dies the kernel falls back to
the recovery shell. ELF `PT_LOAD` segments get user permissions, non-writable
segments are made read-only, and segments cannot overlap the 64 KiB user stack
at the top of the range. Syscall buffers are checked against the active page
tables; output buffers must also be writable. A CPU exception in user mode ends
the program, with exit status 128 + exception number, and leaves the rest of the
system running; `docs/PROCESS.md` has the details.

PDE and its registered applications are built as `build/<arch>/user/desktop.elf`, not
linked into `kernel.elf`. The desktop uses `int 0x80` services for batched
video drawing, keyboard and mouse input, system and account snapshots, and
captured shell-command output. Startup and the `pde` command load
`/bin/desktop.elf` with `process_exec`.

Build user programs with `make user-programs`. `make install-user-programs`
installs the desktop ELF, `/sbin/init.elf`, `/usr/bin/initctl` and the
coreutils on `build/ext2.img`; `make run` and `fast-all.sh` perform this
automatically.

## Background jobs, scheduling and blocking

The timer (IRQ0) preempts ring-3 code when its time slice of 20 ms is over or a
sleeping process has to wake up, and the next ready process runs in round-robin
order. The kernel itself is never preempted,
because its paths (spawn buffers, shell capture, ext2 block buffer) are not
reentrant; the timer handler sends its EOI before any switch.

The desktop therefore keeps running while a program executes. The shell does
not wait for the programs it starts:

- `SYS_SHELL_EXEC` runs a built-in synchronously, as before. A program found on
  `PATH`, `run <path>` and `initctl <args>` become a **background job**: the
  call returns at once with `SYSCALL_SHELL_JOB_FLAG | token`.
- The job's stdout and stderr go to a kernel buffer of 4 KiB, not to the
  console. The owner collects them with `SYS_JOB_POLL(token, &poll)`, which never
  blocks: it copies available bytes, reports `running` or `exited` with the exit
  status, and frees the job once it has exited and been drained.
- A writer that finds the buffer full blocks until the owner drains it, so no
  output is lost. Children inherit the job of their parent, so a grandchild's
  output lands in the same place.
- The Terminal polls its job once per desktop loop iteration through the
  optional `tick` hook of `app_definition_t`, and only while a job runs. The
  prompt comes back when the job exits; `run` also prints the exit status.
- When the owner process exits, its jobs are discarded: later output from the
  children is dropped instead of being drawn over the desktop.

`SYS_WAIT` still blocks the caller until a child exits (init relies on it), and
the built-ins `pde`/`desktop` still start the desktop with `process_exec`.

## Environment variables and PATH

Every process has an environment block (as long as needed, at most 4096 bytes):
a list of `NAME=VALUE` strings. A child receives a copy of its parent's environment
when it is spawned. The idle context, used by the kernel shell and by init's
spawn, starts with `PATH=/usr/bin`.

System calls:

| Call | Purpose |
|---|---|
| `SYS_GETENV(name, buf, cap)` | copy the value into `buf`; returns its length or -1 |
| `SYS_SETENV(name, value)` | set a variable (`value` NULL removes it) |

`user/lib/api.h` wraps them as `user_getenv` and `user_setenv`.

The kernel shell:

- expands `$NAME` and `${NAME}` before parsing the line; unset variables expand
  to nothing; single quotes keep text literal, double quotes do not change
  expansion;
- accepts `NAME=value` (one matching pair of quotes around the value is
  removed) and `export NAME=value`, which set the variable in the environment of
  the shell's process; `export` alone lists the variables;
- searches commands in the directories of `PATH`, from left to right.

Command resolution, in order:

1. `mod` and `sudo` are handled as before.
2. Assignments and `export`.
3. Shell built-ins (`help`, `cd`, `clear`, `nano`, `net`, `pix`, ...) run first.
4. A name that contains `/` runs as given, with no search.
5. Otherwise each `PATH` directory is tried in order; an empty entry means the
   current directory. The first regular file with that name runs; if it is not
   an ELF file the shell reports `cannot execute <path>` and stops.
6. Nothing found: `<name>: command not found (searched PATH: ...)`.

Limits:

- Every terminal shares the environment of the desktop process, and the working
  directory is still kernel-global (`cd` changes it for everyone).
- Variables are not saved: after a reboot `PATH` is `/usr/bin` again.
- No `$?`, no `unset`, no per-command `NAME=value cmd` form.
- External programs need the process scheduler. In the recovery shell (when
  `/sbin/init.elf` is missing) they report that they are unavailable; built-ins,
  `export` and expansion still work.
- Job output is buffered in 4 KiB per job and at most 8 jobs run at once.

## File manager

`user/apps/filemanager/` is a built-in window (`X-Piux-Builtin=filemanager`).
It browses the folder in `$HOME` (or `/`), shows folders and files as icons,
and creates folders and files, renames, deletes (folders recursively, up to
six levels deep) and opens files with the default program of their type, read
from `mimeapps.list` (`text/plain` names `texteditor.desktop`, the Notepad).
Files of a type with no default are printed in the Terminal with `cat`. Every
path it uses is absolute. `/proc` and `/dev` are read-only.

## Wallpaper

`user/apps/wallpaper/` is a built-in window (`X-Piux-Builtin=wallpaper`, in
`share/applications/wallpaper.desktop`). It lists the backgrounds in
`/usr/share/backgrounds/piux/`; Up/Down select, Enter or a click sets one.
The choice is saved in `$XDG_CONFIG_HOME/piux/wallpaper.conf` and loaded when
the desktop starts.

PNG decoding is built into the desktop with `stb_image` (single-header, PNG
only, freestanding); `user/lib/image.h` reads a file and `user/lib/heap.h` gives
the memory, only for as long as it is needed. PNG files from
`user/desktop/images/` are installed directly in `/usr/share/backgrounds/piux/`
and listed by the Wallpaper window. The image is scaled to cover the screen
(the longer side is cropped), and it must fit in 1920×1080. It is kept in memory
at the size of the screen and read again if the resolution changes. Without a
background, or without the memory for it, the desktop draws its gradient.

## Image Viewer

`user/apps/imageviewer/` is a built-in window (`X-Piux-Builtin=imageviewer`, in
`share/applications/imageviewer.desktop`). `mimeapps.list` names it for
`image/png`, so double-clicking a PNG in the File Manager opens it. The image
is decoded with the same PNG decoder as the wallpaper (up to 1920×1080, file
up to 2 MB) and scaled to fit the window. Left/Right (or a click on the left or
right half) show the previous/next PNG in the same folder. The memory of the
image is given back when the window is closed.

## Notepad

`user/apps/notepad/` is a built-in window (`X-Piux-Builtin=notepad`, in
`share/applications/texteditor.desktop`). It edits one text file at a time:
Ctrl+O opens a file by its absolute path, Ctrl+S saves it (and asks for a path
when the text has none). Opening a file replaces the text on screen only when
there are no unsaved changes; otherwise the window refuses until they are saved.
Files larger than 8 KiB or with NUL bytes are refused. Saving writes
`<file>.piux-tmp` first and then replaces the file, because ext2 cannot shrink
a file in place.

The kernel calls it relies on are `SYS_UNLINK` (35), `SYS_RMDIR` (36) and
`SYS_RENAME` (37), wrapped as `user_unlink`, `user_rmdir` and `user_rename`.
Folders can be renamed only inside their own folder. The icons are generated from `user/images/filemanager/*.png` as 32×32 PNG32
(RGBA) files and installed in `/usr/share/icons/filemanager/`. Without them
the app draws plain shapes instead.

## Coreutils

The coreutils `ls`, `cat`, `echo`, `touch`, `mkdir` and `setdisplay` are ordinary user-space
ELF programs. Their sources live in `user/coreutils/` and they are installed
as `/usr/bin/<name>`. Each one is started as a separate process with its
arguments as a single string (`SYS_GETARGS`):

- `ls` asks the kernel for the formatted listing with `SYS_LISTDIR`, which
  covers ext2 directories, `/proc`, `/dev` and ramfs (at most 4 KiB per listing).
- `mkdir` uses `SYS_MKDIR`; `cat`, `echo` and `touch` only use the existing
  `SYS_OPEN`/`SYS_READ`/`SYS_WRITE`/`SYS_CLOSE` calls.
- `setdisplay` only parses its arguments and calls `SYS_DISPLAY_QUERY` and
  `SYS_DISPLAY_SET`. The mode table, detection and `/etc/xdg/piux/display` live in the
  kernel (`kernel/video/display.c`), see `docs/DISPLAY.md`.

`build/<arch>/user/isolation_test.elf` attempts to read kernel memory: installed and
launched with `run /isolation_test`, it must stop with a page fault and exit
status 142, while the desktop goes on.

## Remaining Work

The scheduler has no priorities and a fixed time slice, there is no
copy-on-write fork, and the
ELF loader still stages whole files in a 256 KiB static buffer. ELF images are
mapped and copied into a target address space through the new
`memory_user_map_into`/`memory_user_protect_into`/`memory_user_copy_into`
primitives, so spawning never switches page directories; user pointers passed
to `SYS_SPAWN` are copied into kernel memory before use. The kernel VGA log and
user graphics share one framebuffer, so kernel messages can appear over a
running graphical session until the next redraw. `docs/PROCESS.md` lists the
known problems of process management. The current 32-bit non-PAE setup has no NX bit, so the
CPU cannot enforce non-executable user data pages.