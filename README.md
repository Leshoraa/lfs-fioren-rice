# lfs-fioren-rice

System-wide Wayland desktop stack for **Linux From Scratch 13.0-openrc** (AMD Ryzen 5 5600H, 14 GiB RAM, ASUS Vivobook TN3402QA), running **Progressive** (no XWayland) and **underterm**. Zero dotfiles are created under `/home/fioren`; configuration lives under `/etc/`.

![fioren-bar showcase collage](assets/00-collage.png)

## Previews

All sheets below are rendered directly by `fioren-bar`'s own `draw_capsule()` code against `wallhaven-jedpzw.jpg` with sample runtime state.

### Top Bar (`fioren-bar`)
Solid opaque `#0B0B0C` capsule, `25 px` logical height (`30 px` device height at `1.2x` scale), `1.2 px` `#2E2E2F` border, subpixel vertical centering, hover drawers, and automatic speaker-to-media swap.

![fioren-bar states](assets/01-bar.png)

### C2 Morph Launcher (`launcher.h`)
Triggered via `Super+D` (`pkill -USR1 -x fioren-bar`). The bar surface expands downward (`230 ms` open / `180 ms` close symmetric `easeOutCubic`) while `exclusive_zone` stays fixed at `bar_height`.

![C2 Morph Launcher](assets/02-launcher.png)

### Wallpaper Selector (`wallpaper.h`)
Triggered via `Super+Alt+W` (`pkill -RTMIN+1 -x fioren-bar`) or the `Walls` chip inside the launcher. Horizontal filmstrip carousel with background-threaded `180x108` thumbnail decoding, `/tmp/fioren-wall-thumbs/` disk cache, touchpad/wheel scroll, and live `PIPC/1 rootimage` application persisted to `/etc/fioren-wallpaper`.

![Wallpaper Selector](assets/04-walls.png)

### Clipboard History (`clipboard.h`)
Triggered via `Super+V` (`pkill -RTMIN+2 -x fioren-bar`) or the `Clip` chip. Uses `ext-data-control-v1` over the existing Wayland connection (zero extra daemons), storing entries and thumbnails under `/tmp/fioren-clip/` (`0700`). Supports text/code/URL and PNG/JPEG/BMP images, `3x2` gallery cards (`210x126 px`), `Space` in-place full preview (aspect-fit checkerboard matte or scrollable text), pinning (`Ctrl+P` / `p` in preview), per-item removal (`Del` / `×`), and flat `Clear All` (`Shift+Clear` or `Ctrl+Shift+X` wipes pinned entries too).

![Clipboard History](assets/05-clipboard.png)

### Control Center & Notifications (`control.h`)
Triggered exclusively via `Super+N` (`pkill -RTMIN+3 -x fioren-bar`, no tab inside `Apps | Run | Walls | Clip`). Deep `#0B0B0C` outline-only layout (`620x318 px`): `2D`/`3D` mode pill, `Wi-Fi` / `Bluetooth` / `DND` (filled moon) / `Limit Charge` (portable `80%`/`100%` battery threshold with 2 h AC auto-reset) quick tiles, `Quiet | Balanced | Perf` profile bar, live `Hairline Diamond` sliders (click/drag/scroll for Volume, Microphone, Brightness), media controls, and per-app grouped notification stacks with click-to-expand, individual dismiss, app-group clear, and flat `Clear All`.

![Control Center](assets/06-control.png)

### Power Menu (`power.h`)
Triggered via `Alt+P` (`pkill -RTMIN+4 -x fioren-bar`). Bar-docked horizontal strip (`396x108 px` body) with live wallpaper-accent solid active fill (`g_pal.color12`), `/proc/uptime` + battery status, quick keys (`s` Suspend, `e` Logout, `r` Reboot, `p` Poweroff), and inline confirmation for `Logout`, `Reboot`, and `Poweroff`. Uses passwordless scoped `doas` rules (`/sbin/poweroff`, `/sbin/reboot`, `/usr/local/sbin/fioren-suspend` with empty `args`) and falls back to `underterm -e su -c`.

![Power Menu](assets/07-power.png)

### Bar-Docked OSD & Notifications (`notify.h`)
`dock_mode = true` renders volume/mute, brightness, and power profile sliders plus `org.freedesktop.Notifications` toasts inside the bar capsule with timeout drain bars and left-click dismissal. Setting `dock_mode = false` switches to detached overlay surfaces without rebuilding.

![Bar-Docked OSD and Notifications](assets/03-notify.png)

## Components

### `fioren-bar` (`fioren-bar/`)
Pure C client over `wlr-layer-shell`, `viewporter`, `fractional-scale-v1`, Cairo, Pango, ALSA, `gio-2.0` GDBus, and `xkbcommon`.

| Subsystem | Mechanism | Latency / Behavior |
|---|---|---|
| Config | `/etc/fioren-bar/config.conf` (optional `~/.config/fioren-bar/config.conf` override) | 105 keys; `stat()` mtime hot-reload every 500 ms or immediate on `SIGUSR2` |
| Dynamic Palette | Built-in `palette.h` (salience dark extraction via `stb_image.h`) | Watches active wallpaper (cached 180x108 thumb); updates bar, sends PIPC/1 `colors` to Progressive (orbit rings, window outlines, void fade), and atomically exports `/tmp/fioren-theme/colors` (`$UNDERTERM_COLORS` live `inotify` reload for open `underterm` windows and ANSI `fastfetch`) |
| Workspaces | Progressive PIPC/1 `watch tag` socket | Event-driven, alphabetical `A..E+`, click/scroll to switch |
| Audio | Persistent `snd_mixer_t` via `snd_mixer_poll_descriptors()` | `< 1 ms`; `Master` + `Capture` hover drawer (`vol` / `mic`), click to mute, scroll ±5%, skips `acp`/HDMI |
| Backlight & Profile | Cached `max_brightness` + `/sys/firmware/acpi/platform_profile` | 80 ms sysfs poll; profile persisted in `/etc/fioren-power-profile` |
| Network, Battery, Temp, Weather | `/proc/net/{wireless,dev}`, `/sys/class/power_supply`, `hwmon`, async Open-Meteo | 2 s poll (30 min weather cache) |
| Media & Visualizer | `playerctl -F` pipe; on-demand `cava` child | `cava` runs only while `Playing`, killed on pause/stop |
| OSD, Notifications & Control Center | Worker-thread `org.freedesktop.Notifications` GDBus + `control.h` (`Super+N`) | Zero extra daemons; DND silences popups while logging history; per-app grouped stacks expand inline |
| Launcher, Walls & Clip | Built-in `Apps` (`.desktop` + Nix), `Run` (`$PATH`), `Walls` (`wall_dir`), and `Clip` (`ext-data-control-v1`) | Background threads, `/tmp/fioren-wall-thumbs/` & `/tmp/fioren-clip/` caches, surfaces freed on close |

### Progressive Patcher (`progressive/patch-progressive.py`)
Idempotent patcher targeting upstream Progressive (`85ff702`).

- `config.mk`: sets `PREFIX = /usr` and disables `XWAYLAND` / `xcb-icccm` so native `make` builds cleanly inside LFS.
- Live theme IPC: adds `PIPC/1 colors` to update orbit rings, window outline borders, shockwave, star glow, and smooth `rootcolor` void fade in-place (`< 0.1 ms`, zero config rewrite).
- Physics & camera: keeps upstream `pan_inertia` / fling coasting (`drag_lock = False`, `pan_friction = 2.0`, `drag = 1.2`, `240 ms` release window), enforces held modifiers during drag/pan (`grab_check_mods`), and adds `Camera.lock_target` so zooming or clicking inside an already-followed orbiting window never tugs it along its orbit.
- Scale: `monrules` defaults to `1.2x`.

| Binding | Action |
|---|---|
| `Super+T` | Spawn `underterm` |
| `Super+D` | Toggle C2 launcher (`pkill -USR1 -x fioren-bar`) |
| `Super+Alt+W` | Toggle `Walls` filmstrip selector (`pkill -RTMIN+1 -x fioren-bar`) |
| `Super+V` | Toggle `Clip` clipboard history gallery (`pkill -RTMIN+2 -x fioren-bar`) |
| `Super+N` | Toggle Control Center & grouped notifications (`pkill -RTMIN+3 -x fioren-bar`) |
| `Alt+P` | Toggle Power Menu (`pkill -RTMIN+4 -x fioren-bar`) |
| `Super+Return` | Fit camera to selected window (`world_fly_to_window`) |
| `Super+Arrows` | Focus neighbor window by screen direction |
| `Super+Shift+Arrows` | Resize focused window (`±50 px`) |
| `Super+Ctrl+Left/Right` | Cycle workspaces |
| `Super+Alt+M` | Toggle 2D / 3D mode (replaces upstream `Super+Shift+S`) |
| `Super+Alt+D` | Detach / re-attach orbit (`toggleattach`) |
| `Super+Alt+Return` | Promote selected window to orbit center (`makecenter`) |
| `Super+Shift+S` / `Print` | Area screenshot (`fioren-shot area`) |
| `Super+Ctrl+S` | 5s delayed fullscreen screenshot (`fioren-shot timer5`; removes upstream `flydown`) |
| `Super+Left-Drag` | Move window (orbit-attach on contact) |
| `Super+Alt+Left-Drag` | Pan canvas |
| `Super+Alt+2fg Scroll` | Zoom in / out |

### System Helpers (`bin/`, `etc/`)
- `bin/start-progressive`: `dbus-run-session` + `seatd` wrapper; starts `pipewire`, `wireplumber`, and `pipewire-pulse` if present and cleans them up on exit.
- `bin/fioren-shot`: Wayland screenshot helper (`area`, `timer5`, `full`) over `grim`, `slurp`, optional `wl-copy`, and `notify-send`; saves to `${XDG_PICTURES_DIR:-$HOME/Pictures}/Screenshots/`.
- `bin/wifi-tui`: `curses` front-end over `iw`, `wpa_supplicant`, and `dhcpcd`.
- `bin/wl-run`: launches Electron/Chromium apps with `--ozone-platform=wayland --no-sandbox` (kernel lacks `CONFIG_USER_NS`).
- `bin/fioren-suspend`: root-owned `sync && echo mem > /sys/power/state` helper invoked via passwordless `doas` (`args` locked empty).
- `etc/doas.conf`: `OpenDoas v6.8.2` (`--with-shadow --with-timestamp`, no PAM, `permit persist :wheel` plus `nopass` strictly for `/sbin/poweroff`, `/sbin/reboot`, and `/usr/local/sbin/fioren-suspend`).
- `etc/nix/nix.conf` + `etc/profile.d/nix.sh`: single-user Nix (`build-users-group =`, `sandbox = false`, `filter-syscalls = true`, `max-jobs = 4`, `cores = 3`, `download-buffer-size = 134217728`, `auto-optimise-store = true`, `nix-command flakes`).
- `etc/profile.d/wayland-apps.sh`: global native Wayland environment variables.
- `etc/profile.d/zz-auto-progressive.sh`: auto-starts `start-progressive` on interactive non-root `tty1` login (sourced after `nix.sh` and `wayland-apps.sh`); drops back to shell if launch fails, logs out on clean exit, and leaves `tty2` as a plain shell.
- `etc/local.d/vivobook-sysfs.start` + `etc/udev/rules.d/`: grants `video` group write access to backlight, `platform_profile`, AMD EPP, Bluetooth rfkill `soft`, and `charge_control_end_threshold` (portable across laptops); persists and restores `/etc/fioren-{power-profile,wallpaper,charge-limit,bluetooth,brightness,audio}` (Wi-Fi stays auto-on).

## Layout

```text
assets/
  00-collage.png                   Layered overview collage (2040x1140)
  01-bar.png                       fioren-bar states
  02-launcher.png                  C2 morph launcher states
  03-notify.png                    Bar-docked OSD and toast states
  04-walls.png                     Walls filmstrip and dynamic palette states
  05-clipboard.png                 Clipboard gallery (3x2) and full preview states
  06-control.png                   Control Center and grouped notification stacks
  07-power.png                     Alt+P power menu and inline confirm states
bin/
  fioren-shot                      grim/slurp screenshot helper
  fioren-suspend                   Root-only suspend helper for doas
  start-progressive                Wayland + PipeWire session wrapper
  wifi-tui                         curses WiFi manager
  wl-run                           Wayland --no-sandbox launcher helper
etc/
  doas.conf
  fioren-bar/config.conf           Runtime config (105 keys, hot-reloaded)
  local.d/vivobook-sysfs.start     Boot sysfs permissions, profile and wallpaper state
  nix/nix.conf
  profile.d/{nix,wayland-apps,zz-auto-progressive}.sh
  udev/rules.d/{50-amd-epp,90-backlight,92-bluetooth-rfkill,99-battery-charge-threshold}.rules
fioren-bar/                        C source (config.h, launcher.h, notify.h, control.h, power.h, palette.h, wallpaper.h, clipboard.h, Makefile)
fonts/NotoSerif-SemiBoldItalic.ttf
progressive/
  config.py                        Exact patched Progressive configuration
  patch-config.py                  Idempotent /etc/progressive/config.py patcher
  patch-progressive.py             Upstream Progressive (85ff702) source patcher
wallpapers/                        11 bundled wallpapers (44 MB)
install.sh                         Self-contained chroot installer
snapshot-from-ssd.sh               Read-only pull of live configs from SSD
```

## Prerequisites (LFS 13.0-openrc)

`install.sh` verifies these inside the target LFS root before building anything:

- **Host**: `git`, `python3` (plus `curl` when using `--with-doas` / `--with-nix`).
- **LFS build/dev**: `cc`, `make`, `pkg-config`, `wayland-scanner`, `python3`, `tic` (`ncurses`), `wlroots-0.20`, `scenefx-0.5`, `wayland-server`, `wayland-client`, `wayland-cursor`, `xkbcommon`, `libinput`, `pixman-1`, `libdrm`, `cairo`, `pangocairo`, `pango`, `gobject-2.0`, `gio-2.0`, `alsa`, `fontconfig`, `freetype2`, `harfbuzz`, `libpng`, `zlib`.
- **Runtime**: `seatd`, `dbus-run-session` (`dbus`), and JetBrainsMono Nerd Font (for crisp icons).
- **Optional runtime**: `playerctl`, `cava`, `pipewire`, `wireplumber`, `pipewire-pulse`, `notify-send`, `grim`, `slurp`, `wl-clipboard` (`wl-copy`), `iw`, `wpa_supplicant`, `dhcpcd`.

## Usage

Snapshot live `/etc/progressive/config.py` and `/etc/fioren-bar/config.conf` from an existing LFS partition:

```bash
sudo ./snapshot-from-ssd.sh /dev/sda3
```

Full end-to-end install onto a prepared LFS `13.0-openrc` root (automatically fetches, patches, builds, and installs pinned `progressive` `85ff702`, Wayland-only `underterm` `5e32030`, `fioren-bar`, fonts, wallpapers, and configs):

```bash
sudo ./install.sh /dev/nvme0n1pX --with-doas --with-nix
```

Useful flags:
- `--user <name>`: target LFS username for Nix ownership (default `fioren`).
- `--skip-progressive`: reuse an already-installed `/usr/bin/progressive`.
- `--skip-underterm`: reuse an already-installed `/usr/bin/underterm`.

### Native Editing Inside LFS
- Bar, OSD, notifications, launcher: edit `/etc/fioren-bar/config.conf` (auto-reloads within 500 ms).
- Orbital physics, animations, input, bindings: edit `/etc/progressive/config.py` (auto-reloads via inotify).
- C source rebuilds (when `/usr/src/` copies are present):
  - `cd /usr/src/fioren-bar && doas make && doas make install` (preserves `/etc/fioren-bar/config.conf`)
  - `cd /usr/src/progressive && doas make && doas install -m 755 progressive /usr/bin/progressive` (preserves `/etc/progressive/config.py`)

## Notes
- Run `nix` as `fioren`, never via `doas`/`root`, in single-user mode.
- Build `doas` natively (`--with-doas`); `/nix/store` strips setuid bits.
- `playerctl`, `cava`, and PipeWire are optional; `fioren-bar` runs cleanly without them.

## Credits
- **Fioren (`Leshoraa`)** — `lfs-fioren-rice` stack, `fioren-bar` (bar, launcher, OSD/notifications, dynamic palette, wallpaper selector), patcher, and LFS integration (`https://github.com/Leshoraa/lfs-fioren-rice`).
- **nszmak35** — [`progressive`](https://github.com/nszmak35/progressive) (`85ff702`) wlroots Wayland orbital compositor and [`progressive-dotfiles`](https://github.com/nszmak35/progressive-dotfiles) (`a8fa22e`) reference configuration.
- **tarilka0gg** — [`underterm`](https://github.com/tarilka0gg/underterm) (`5e32030`) Wayland terminal emulator with live `$UNDERTERM_COLORS` `inotify` reload.
- **Drew DeVault** — bundled `wlr-layer-shell-unstable-v1.xml` protocol specification.
- **wayland-protocols** — bundled `ext-data-control-v1.xml` staging protocol specification.
- **Sean Barrett** — bundled `stb_image.h` v2.30 single-header image decoder (public domain, `http://nothings.org/stb`).
- **Google Noto Project** — bundled `NotoSerif-SemiBoldItalic.ttf` (SIL Open Font License 1.1).
- Palette extraction in `fioren-bar/palette.h` is a standalone C implementation inspired by `wallust` dark salience mode.
