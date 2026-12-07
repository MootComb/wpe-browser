# wpe-browser

Minimal WPE WebKit launcher with configurable hotkeys, a built-in HTML
context menu, fullscreen support, and optional text selection blocking.

Built on top of `wpe-webkit-2.0` and `wpe-platform-2.0`, intended for kiosk
and embedded deployments.

## Features

- Configurable keyboard hotkeys (quit, reload, inspector, back, forward,
  fullscreen, escape)
- Built-in HTML context menu driven by injected JavaScript
- Text selection blocking via a user stylesheet
- Fullscreen and immersive mode support
- Per-modifier and per-combo key event blocking
- WebKitSettings toggles exposed on the command line (devtools, WebGL,
  JavaScript, WebAudio, MediaStream)

## Requirements

- GCC or Clang
- `pkg-config`
- WPE WebKit 2.54 or newer
- WPE Platform 2.0

### Arch Linux

```sh
sudo pacman -S --needed base-devel pkgconf wpewebkit
```

Verify the pkg-config modules are visible:

```sh
pkg-config --modversion wpe-webkit-2.0
pkg-config --modversion wpe-platform-2.0
```

## Build

### With make (recommended)

```sh
make
```

Produces `./wpe-browser`.

Debug build with `DEBUG=1` and `-O0 -g`:

```sh
make debug
```

### With gcc directly

```sh
gcc -std=gnu11 -O3 -pthread -Wall -Wextra \
    -o wpe-browser main.c \
    $(pkg-config --cflags --libs wpe-webkit-2.0 wpe-platform-2.0)
```

## Install

```sh
sudo make install
```

Installs to `/usr/local/bin/wpe-browser` by default. Override the prefix:

```sh
sudo make install PREFIX=/usr
```

Remove:

```sh
sudo make uninstall
```

## Autostart (systemd)

The repository ships `wpe-browser.service` for kiosk deployments. It runs the
browser under `cage` as a dedicated `wpe` user.

```sh
sudo make enable
```

This installs the unit to `/etc/systemd/system/wpe-browser.service`, reloads
systemd, and runs `systemctl enable --now wpe-browser.service`.

Check status and logs:

```sh
systemctl status wpe-browser.service
journalctl -u wpe-browser.service -f
```

Disable and remove:

```sh
sudo make disable
```

### Service user

The `setup.sh` script creates the `wpe` system user and group on demand.
To create it manually:

```sh
sudo groupadd --system wpe
sudo useradd --system --gid wpe --create-home \
    --home-dir /home/wpe --shell /usr/sbin/nologin \
    --comment "WPE browser kiosk user" wpe
```

## Interactive installer

`setup.sh` provides a menu:

```sh
chmod +x setup.sh
./setup.sh
```

Options:

1. Build only
2. Build and install to `/usr/local/bin`
3. Build, install, and enable systemd autostart

Non-interactive use:

```sh
./setup.sh 1        # build only
sudo ./setup.sh 2   # build + install
sudo ./setup.sh 3   # build + install + autostart
```

## Usage

```sh
wpe-browser [OPTIONS] [URL]
```

Without `URL`, the built-in default page is loaded.

### General options

| Option | Description |
| --- | --- |
| `-f`, `--fullscreen` | Start in fullscreen mode |
| `-s`, `--size=WxH` | Window size, for example `--size=1280x720` |
| `--no-contextmenu` | Disable the built-in HTML context menu |
| `--no-text-selection` | Disable mouse text selection on all pages |

### WebKit settings

Each feature is enabled by default. Use the `no-` variant to disable it.

| Enable | Disable | Default |
| --- | --- | --- |
| `--enable-devtools` | `--no-devtools` | enabled |
| `--enable-webgl` | `--no-webgl` | enabled |
| `--enable-javascript` | `--no-javascript` | enabled |
| `--enable-webaudio` | `--no-webaudio` | enabled |
| `--enable-mediastream` | `--no-mediastream` | enabled |

### Hotkeys

Default hotkeys:

| Action | Default combo |
| --- | --- |
| Quit | `Ctrl+Q` |
| Reload | `Ctrl+R` |
| Toggle inspector | `Ctrl+Shift+I` |
| Navigate back | `Alt+Left` |
| Navigate forward | `Alt+Right` |
| Toggle fullscreen | `F11` |
| Leave immersive mode | `Escape` |

Override a specific hotkey:

```sh
wpe-browser --hotkey-quit=Ctrl+Shift+Q \
            --hotkey-reload=F5 \
            --hotkey-fullscreen=Ctrl+F
```

Disable individual hotkeys by name:

```sh
wpe-browser --no-hotkey=quit,fullscreen
```

Disable all built-in hotkeys:

```sh
wpe-browser --no-hotkeys
```

Keep only the listed hotkeys:

```sh
wpe-browser --only-hotkeys=reload,back,forward
```

Valid hotkey names: `quit`, `reload`, `inspector`, `back`, `forward`,
`fullscreen`, `escape`.

### Blocking key events

`--block-modifiers` swallows key events before WebKit sees them. Items can be:

- bare modifiers: `ctrl`, `shift`, `alt`, `super` (also `meta`)
- full combos: `Alt+F4`, `Ctrl+Shift+G`, `F1`

Comma-separated:

```sh
wpe-browser --block-modifiers=shift,alt
wpe-browser --block-modifiers=Alt+F4,Ctrl+Shift+G,F1
wpe-browser --block-modifiers=shift,Alt+F4
```

Bare modifiers block any event carrying that modifier. Full combos block exact
matches only.

### Hotkey syntax

Hotkey strings are `Modifier+Modifier+Key`, case-insensitive. Modifiers:
`Ctrl` (or `Control`), `Shift`, `Alt`, `Super` (or `Meta`). Keys: single
letters (`Q`), `F1` to `F12`, and named keys:

`Escape` / `Esc`, `Space`, `Left`, `Right`, `Up`, `Down`, `Tab`,
`Enter` / `Return`, `BackSpace`, `Delete`, `Home`, `End`,
`PageUp`, `PageDown`.

## Examples

Kiosk mode, no devtools, no context menu, no text selection:

```sh
wpe-browser --no-hotkeys --no-devtools --no-contextmenu --no-text-selection \
    --fullscreen --block-modifiers=shift,alt \
    https://mootcomb.github.io/dashboard
```

## Make targets

| Target | Description |
| --- | --- |
| `make` | Release build |
| `make debug` | Debug build with `DEBUG=1` |
| `make install` | Install binary to `$(PREFIX)/bin` |
| `make uninstall` | Remove installed binary |
| `make enable` | Install systemd unit and enable autostart |
| `make disable` | Disable autostart and remove unit |
| `make clean` | Remove build artifacts |
| `make distclean` | Clean plus remove backups |
| `make help` | Show make help |

## Troubleshooting

Missing pkg-config modules:

```sh
pkg-config --exists wpe-webkit-2.0 || echo "install wpewebkit"
pkg-config --exists wpe-platform-2.0 || echo "install wpe platform"
```

## License

See [LICENSE](LICENSE).
