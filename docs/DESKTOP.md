# Start menu entries (desktop files)

The start menu of PDE (`user/desktop/launcher.c`) lists the programs described
by XDG desktop files, as in the
[Desktop Entry Specification](https://specifications.freedesktop.org/desktop-entry-spec/).
Nothing in the menu is hardcoded.

## Where the files are read

Searched in this order; a file with the same name in an earlier directory hides
the later one, so a user copy overrides a system entry:

1. `$XDG_DATA_HOME/applications/` (default `~/.local/share/applications`)
2. each directory of `$XDG_DATA_DIRS/applications/` (default `/usr/local/share/applications` and `/usr/share/applications`)

The system entries of the built-in windows are installed in `/usr/share/applications/`.

## Format

```ini
[Desktop Entry]
Type=Application
Version=1.0
Name=Example
Comment=An example program
Exec=/usr/bin/example --flag
Terminal=false
```

| Key | Use |
|-----|-----|
| `Type` | Must be `Application`. Other types are ignored. |
| `Name` | Required. The menu label. |
| `Comment` | Optional. Shown under the label in the menu. |
| `Exec` | Command line: an absolute path, or a bare name looked up in `PATH`, plus arguments. Field codes (`%f`, `%U`, ...) are removed. Required unless `X-Piux-Builtin` is set. |
| `Terminal` | `true`: the command is typed into a terminal window and runs there. `false` (default): the program starts detached, without a window. |
| `Hidden`, `NoDisplay` | `true` hides the entry. |
| `Icon` | Read but not drawn yet: icons are planned for later. |
| `X-Piux-Builtin` | Piux extension: opens a built-in window instead of running a program. Known values: `terminal`, `systeminfo`, `about`, `filemanager`, `notepad`, `wallpaper`, `imageviewer`. A built-in window that has an open-path hook can also receive a file from the File Manager. |

Localized keys (`Name[it]`) and `Desktop Action` groups are not read yet.
Only the `[Desktop Entry]` group is used.

## Limits

- At most 32 entries are loaded. The menu does not scroll yet: with many
  entries, the lower ones are drawn off-screen.
- `Exec` is limited to 127 characters and `Name` to 47.
- The file is read up to 1536 bytes.
- The entries are loaded when the desktop starts. Restart the desktop to see new files.
