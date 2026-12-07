# XDG layout in Piux

Piux follows the [XDG Base Directory Specification](https://specifications.freedesktop.org/basedir-spec/)
for every file that the specification covers. Files that it does not cover
(accounts, installation markers) go to the FHS locations `/var/lib/piux`.

All paths are defined once, in `kernel/core/paths.h`, and used by the kernel,
the loadable modules, init, the installer and the userspace tools.

## Locations

| Kind | Location | Files |
|------|----------|-------|
| System-wide configuration (`$XDG_CONFIG_DIRS`, default `/etc/xdg`) | `/etc/xdg/piux/` | `keyboard.conf`, `system.conf`, `disk.conf`, `sudoers`, `init.conf`, `display`, `display.new` |
| System state and accounts | `/var/lib/piux/` | `passwd`, `users`, `sudo-user`, `installed`, `first-boot` |
| Per-user configuration (`$XDG_CONFIG_HOME`, default `~/.config`) | `~/.config/piux/` | `keyboard.conf` (overrides the system layout after login), `wallpaper.conf` (path of the desktop background, or `none`) |
| Per-user cache (`$XDG_CACHE_HOME`, default `~/.cache`) | `~/.cache/piux/` | `http_fetch.txt` (temporary body of `net fetch` and `net search`) |
| Per-user data and state (`$XDG_DATA_HOME`, `$XDG_STATE_HOME`) | `~/.local/share`, `~/.local/state` | created by the installer, reserved for programs |
| Per-user runtime (`$XDG_RUNTIME_DIR`) | `/run/user/<uid>` | created at login |
| Desktop entries of the system (`$XDG_DATA_DIRS/applications`, default `/usr/share/applications`) | `/usr/share/applications/` | `*.desktop` (see [DESKTOP.md](DESKTOP.md)) |
| Desktop entries of the user (`$XDG_DATA_HOME/applications`) | `~/.local/share/applications/` | `*.desktop`, override the system ones |
| Installed add-on packages (FHS 3.0, `/opt`) | `/opt/<pkg>/` | `bin/<pkg>` (program), `info` (description) |

`/etc/fstab` stays where the FHS puts it. `/tmp` keeps its usual role.

## Environment

After a successful login the kernel publishes these variables into the
environment that every new process inherits:

- `HOME`: `/home/<user>`, or `/root` for root and for a boot without accounts.
- `USER`
- `XDG_CONFIG_HOME`, `XDG_CACHE_HOME`, `XDG_DATA_HOME`, `XDG_STATE_HOME`
- `XDG_RUNTIME_DIR`: `/run/user/<uid>`, created at login.

Without any account (a fresh boot before installation) the same variables are
published for root, with `HOME=/root`. Components that run at boot, before the
login, read the system-wide files directly.

When a variable is unset, empty or not an absolute path, the specification
default under `$HOME` is used. Kernel code resolves these through
`xdg_resolve()` in `kernel/core/xdg.c`.

## Lookup order

Per-user files override system files:

1. `$XDG_CONFIG_HOME/piux/keyboard.conf`, read after login;
2. `/etc/xdg/piux/keyboard.conf`, read at boot.

## Upgrading an existing disk

On boot, right after the root filesystem is mounted, the kernel moves each
legacy file to its new location. A file is moved only when the target does not
exist yet. The old file is deleted after the copy is written. The legacy
locations were:

- `/.config/*` (keyboard, system, disk, sudoers, passwd, users, sudo-user, installed)
- `/.piux-first-boot`
- `/etc/piux/init.conf`
- `/etc/display`, `/etc/display.new`
- `/pkgs/<pkg>/<pkg>` and `/pkgs/<pkg>/info`, which become `/opt/<pkg>/bin/<pkg>`
  and `/opt/<pkg>/info`. Files are renamed, not copied, so their size does not
  matter. An emptied `/pkgs/<pkg>` directory is removed. `/pkgs` itself is
  removed once it is empty. Anything left behind (for example a reserved name
  such as `bin`, which FHS forbids as a package name) keeps `/pkgs` in place and
  is reported on the VGA console.

This runs before the display is configured and before the login prompt, so an
upgraded disk keeps its account, keyboard and display settings.

## Not done yet

- `$XDG_RUNTIME_DIR` is not cleared at logout or reboot: ext2 has no recursive
  delete, and nothing writes there yet.
- The empty `/.config` directory from older disks is not removed.
- `/tmp` is kept as is, because it is not an XDG location.
- Every non-root user gets uid 1000 from `auth_current_uid()`, the existing uid
  model, so all of them share `/run/user/1000`.
- `/run/user/<uid>` is created with the default mode: the ext2 driver does not
  set owner or permissions, so it is not 0700 yet.
