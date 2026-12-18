# Display modes and `setdisplay`

This document describes how Piux selects and changes its video mode, the
`/etc/xdg/piux/display` configuration file and the `setdisplay` command.

## Analysis of the existing graphics stack

- **Boot framebuffer.** GRUB asks for `1024x768x32` through Multiboot1
  (`grub.cfg`). `video_init()` (`kernel/video/video.c`) turns the Multiboot
  framebuffer info into a surface. The kernel identity-maps the first 4 GiB
  (`kernel/core/memory.c`), so the linear framebuffer is reachable at any size
  the device supports.
- **Driver.** The only hardware driver is `bochs-bga` (PCI vendor `1234`,
  device `1111`, also `80EE:BEEF`). It programs the Bochs VBE "dispi" registers
  through ports `0x1CE`/`0x1CF`. `bga_set_mode()` writes the registers, reads
  them back and restores the previous mode on mismatch. Any other device uses
  the `generic-linear-fb` driver, which cannot change the mode.
- **Back buffer.** It is allocated in the kernel heap with the size of the mode.
  `video_set_mode()` allocates the new one before it touches the hardware: if
  there is no memory the mode is refused and the screen stays as it is. Before
  `video_backbuffer_init()`, which runs right after the memory manager, drawing
  goes straight to the screen.
- **Interrupts and timer.** A tick is 10 ms of the kernel clock
  (`docs/PROCESS.md`). System calls use an interrupt gate (`0xEE`), so interrupts
  are disabled inside the kernel side of a syscall: a syscall must never wait for
  a tick.
- **Filesystem.** `/etc/xdg/piux/display` lives on the ext2 root. `ext2_write_file()`
  refuses to shrink a file, so the record has a fixed size (see below).
- **Desktop.** PDE (`user/desktop/desktop.c`) and the Terminal read the
  framebuffer geometry from globals filled by `user_api_init()`. They re-read
  it when the kernel reports a new mode generation.

## Supported modes

| Resolution | Size requested | Notes |
|---|---|---|
| 480p | 854×480 | The Bochs DISPI hardware rounds XRES down to a multiple of 8, so the granted size is **848×480**. `setdisplay` reports both. |
| 720p | 1280×720 | |
| 1080p | 1920×1080 | Needs about 8 MiB of video memory. |

Refresh rates: **30 Hz** and **60 Hz**.

## Automatic detection

At first boot (no `/etc/xdg/piux/display`) the kernel picks the first mode the hardware
can drive, in this order: 720p, 1080p, 480p, at 60 Hz. "Can drive" is checked
without changing the mode: the driver reads `VBE_DISPI_INDEX_VIDEO_MEMORY_64K`
and compares the framebuffer size with the video memory size. The result
is cached at boot, since the video memory does not change at runtime.

The panel's preferred mode is **not** read from EDID: the driver uses the
fixed order above.

## Configuration file

`/etc/xdg/piux/display` is a fixed 128-byte record:

```
# Piux display configuration (managed by setdisplay)
resolution=720
refresh_rate=60
checksum=7e4b23e0
                         (padding, then a newline)
```

- `resolution` is one of `480`, `720`, `1080`.
- `refresh_rate` is one of `30`, `60`.
- `checksum` is a djb2 hash of the two `key=value` lines, regenerated from the
  parsed values. A record is accepted only if all three keys are present, both
  values are valid and the checksum matches.

The record has a fixed size because `ext2_write_file()` cannot shrink a file.

## Persistence and crash safety

`kernel/video/display.c` saves a configuration in two steps:

1. Write the full record to `/etc/xdg/piux/display.new`, read it back and compare it.
2. Do the same for `/etc/xdg/piux/display`.

An interruption during step 1 leaves `/etc/xdg/piux/display` untouched. An interruption
during step 2 leaves `/etc/xdg/piux/display.new` with the complete new record. At boot:

- valid `/etc/xdg/piux/display`: used;
- otherwise valid `/etc/xdg/piux/display.new`: used, and `/etc/xdg/piux/display` is repaired from it;
- otherwise: the mode is detected automatically, and both files are written.

If the stored mode is not available on the current hardware, the kernel
applies the detected fallback mode and **does not** overwrite the stored
record. `setdisplay` reports the active fallback as a note.

## Applying a change

`display_set()` validates the request, checks the mode against the hardware,
calls `video_set_mode()` and then saves the record. Changing the surface
increments the mode generation and clears the text console. Running programs
notice the new generation on their next loop:

- PDE re-reads the geometry, keeps every window and the pointer inside the new
  screen and redraws everything (`follow_display_mode()` in `desktop.c`).
- A program that caches its own size must re-read it itself (`user_api_init()`).

## Refresh rate

The Bochs DISPI interface has no control over the scan-out rate, so
`refresh_rate` is **not** a hardware setting. It is a present cadence: PDE draws
at most `refresh_rate` frames per second. Frames are paced against the
timer tick (100 Hz), and input is still read on every loop. Pacing lives in
the desktop rather than in the syscall, because a syscall that waits would
block input. The monitor or emulator decides the real refresh rate.

## Syscalls

| Number | Name | Purpose |
|---|---|---|
| 33 | `SYS_DISPLAY_QUERY` | Fills `syscall_display_info_t`: current size and refresh, configured values, mode table, supported-mode mask, mode generation, timer ticks and driver name. |
| 34 | `SYS_DISPLAY_SET` | Takes `syscall_display_request_t` (resolution, refresh, persist flag). Returns `DISPLAY_OK` or a negative code: `-1` invalid value, `-2` unsupported resolution, `-3` not available on this hardware, `-4` mode applied but `/etc/xdg/piux/display` not written. |

## Command: `setdisplay`

Installed as `/usr/bin/setdisplay` (source: `user/coreutils/setdisplay.c`).

```bash
setdisplay            # mode table and current configuration
setdisplay -r 480     # 480, 720 or 1080
setdisplay -fr 30     # 30 or 60
setdisplay -c         # current configuration only
```

Options can be combined (`setdisplay -r 720 -fr 60`). Every successful change is
saved to `/etc/xdg/piux/display`. Errors print a message and leave the display unchanged.

## Limitations

- Only the Bochs/QEMU `bochs-bga` device can change the mode. Other hardware
  reports the boot mode as the only one available.
- Refresh rates are software present pacing (see above).
- No EDID reading; the detection order is fixed.
- 480p is granted as 848×480 by the Bochs DISPI hardware.
- Programs that cache the old size must re-read it. PDE does; a program that
  does not handle a mode change may draw with stale geometry until it restarts.
- Real hardware is untested.

## Testing

Run in QEMU (`qemu-system-i386`, `-vga std` unless noted), against a scratch copy of the disk image:

- Boot with no `/etc/xdg/piux/display`: default written (720p, 60 Hz) and applied.
- `setdisplay` listing, `-c`, `-r 1080`, `-fr 30`: live change, desktop and terminal re-laid out, record saved.
- `-r 480`: the hardware grants 848x480 instead of 854x480; the sheared picture caused by a mismatched stride was fixed by writing the granted width to `VIRT_WIDTH`.
- Reboot: the saved record (1080p, 30 Hz) is applied.
- Corrupt `/etc/xdg/piux/display`: repaired from `/etc/xdg/piux/display.new`.
- Both files missing: detected default written again.
- Stored 1080p with `-vga none -device VGA,vgamem_mb=4`: fallback to 720p, file left untouched.
- Invalid input: `-r 1440`, `-r abc`, `-r` (no value), `-fr 45`, `-x`: clear messages, nothing changed.

Not tested: real hardware, and any device other than the QEMU Bochs VGA.
