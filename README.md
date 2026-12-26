# lfs-fioren-rice

Reproducible, system-wide rice & configuration bundle for **Linux From Scratch 13.0-openrc** (AMD Ryzen 5 5600H, 14 GiB RAM, ASUS Vivobook TN3402QA) running **Progressive** (pure Wayland, no XWayland) + **underterm** — designed with **low RAM footprint** and **zero dotfiles in `/home/fioren`**.

---

## Previews

### `fioren-bar` (Top Bar + Media + Hover Drawers)
Pixel-matched to Arch's `Fioren V2` layout — `26px` capsule, `JetBrainsMono Nerd Font`, `Noto Serif SemiBold Italic` artist name, Cairo-drawn 9-bar visualizer, and automatic speaker ↔ music-note icon swap.

![fioren-bar preview](assets/fioren-bar-preview.png)

### C2 Full-Bar Morph Launcher (Built into `fioren-bar`)
Triggered via `Super+D` (`pkill -USR1 -x fioren-bar`). One unified layer-shell surface smoothly morphs (`150 ms easeOutCubic`) from the compact top bar into a `524×228 px` Split Editorial launcher with blinking `|` cursor and sliding highlight pill — **0 MB extra daemon RAM**.

![C2 Full-Bar Morph Launcher preview](assets/fioren-launcher-c2.png)

### Built-in OSD Sliders & Toast Notifications (`notify.h`)
Solid opaque `#0B0B0C` top-center click-through OSD sliders (volume/mute, brightness, power profile) and top-right `org.freedesktop.Notifications` toast stack (click to dismiss, urgency accent bar) powered by `gio-2.0` GDBus inside `fioren-bar` — **zero extra daemons**.

![OSD and Toast Notifications preview](assets/fioren-notify-preview.png)

*(Preview images use mock data to illustrate layout; runtime binaries read live data with zero dummy placeholders.)*

---

## Features

### `fioren-bar` (Pure C + Wayland `wlr-layer-shell` + Cairo/Pango)
- **Single-capsule top bar (`25px` tall, exact `30.0` device px @ `1.2x` scale)**, solid opaque monochrome `Fioren V2` palette (`#0B0B0C` @ `100%`, `1.2px` `#2E2E2F` border, `#DBDCDE` fg, `#959798` active pill), subpixel vertical centering.
- **Native live-editable config (`/etc/fioren-bar/config.conf`)** — 94 options (colors, alphas, geometry, spacing, fonts, clock format, `cava_fps`, animations, launcher dimensions/wallpaper, OSD/toast sizes & timeouts, polling rates) with **automatic `~0.5 s` hot-reload** (`stat()` mtime, or `pkill -USR2 -x fioren-bar`). Optional per-user override at `~/.config/fioren-bar/config.conf`.
- **Clock** (`12h` default, click to toggle `%a | %H:%M | %e %b`), **alphabetical workspaces `A..E+`** (Progressive PIPC/1 `watch tag`, click/scroll to switch, snappy `easeOutCubic` transitions).
- **Zero-delay persistent ALSA mixer (`snd_mixer_poll_descriptors`)** — `< 1 ms` sync in `poll()` for both bar and external/Fn-key changes, click to mute (unmutes `Speaker`/`Headphone`), scroll ±5% volume.
- **Fast `80 ms` sysfs polling** for LCD backlight (`amdgpu_bl1`, cached `max_brightness`) and persistent power profile (`platform_profile` + AMD EPP saved in `/etc/fioren-power-profile`).
- **Live WiFi / Ethernet module** — signal-tier icon + hover speed drawer (` up  down` from `/proc/net/dev`, no `%`), click opens `underterm -e doas wifi-tui`.
- **Battery hover drawer (`9.2px`)** — capacity + charging/AC glyph, LCD backlight (scroll ±5%), CPU temp (`k10temp`), Open-Meteo weather cache (async 30-min refresh), and dual `platform_profile` + AMD EPP cycler (`quiet` → `balanced` → `performance`).
- **Built-in OSD & `org.freedesktop.Notifications` server (`notify.h`)** — click-through top-center slider pills (volume/mute, brightness, profile) + top-right stacked message toasts (click to dismiss, critical urgency indicator, `gio-2.0` GDBus worker thread + self-pipe).
- **Now-playing media segment** — driven by async `playerctl -F` pipe:
  - Idle / player-paused: shows speaker icon (`` / `󰖁`), hides media & 3rd separator.
  - Playing / manual-paused (`/tmp/waybar_manual_pause`): hides speaker, shows `󰎇` / `󰎊` + `Noto Serif SemiBold Italic` artist + `-` + 14-char truncated title (italic when paused) + 9-bar Cairo visualizer + 3rd separator.
  - On-demand `cava` child process spawned **only while `Playing`** and killed immediately on pause/stop (`0 MB & 0% CPU` when idle).

### Integrated C2 Launcher (`launcher.h` + `stb_image.h`)
- Smooth **`150 ms` open / `100 ms` close `easeOutCubic` morph** directly inside `fioren-bar`; `exclusive_zone` stays fixed at `bar_height` so windows do not jump.
- **`Apps` mode** scans `.desktop` entries across XDG paths (including Nix `~/.nix-profile/share/applications`), skips `NoDisplay=true`, and registers `wifi-tui` (`doas wifi-tui`).
- **`Run` mode** scans `$PATH` (and runs raw commands directly on `Enter` when there are no matches).
- Full keyboard support (`wl_keyboard` + `xkbcommon`): UTF-8 typing, blinking `|` cursor (`0.53s`), smooth sliding highlight pill (`0.11s easeOutCubic`), key repeat, `↑`/`↓`/`Ctrl+P`/`N`, `PgUp`/`PgDn`, `Ctrl+U`, `Tab` (`Apps` ↔ `Run`), `Esc`/`Ctrl+C`, plus mouse hover/click/scroll.
- Left panel decodes `ln_wallpaper` (or `rootimage` from `/etc/progressive/config.py`) via `stb_image.h` into a compact cropped surface, freed automatically on close.

### Progressive Patcher (`progressive/patch-progressive.py`)
- Reproducible patcher on top of upstream Progressive (`85ff702`):
  - `1.2x` monitor scale (`monrules`), natural pan/drag coasting (`drag_lock = False`, `pan_inertia = True`, `pan_friction = 2.0`, `drag = 1.2`), strict hold-modifier check (`grab_check_mods`).
  - `Super+Alt+M` (`togglemode`), `Super+Alt+D` (`toggleattach`), `Super+Alt+Return` (`makecenter`), `Super+Return` (`cameracenter` → `world_fly_to_window`), `Super+Arrows` (`focus*`), `Super+Shift+Arrows` (`resize*`), `Super+Ctrl+Left/Right` (`cycletag`), `Super+T` (`underterm`), `Super+D` (`fioren-bar` C2 launcher).
  - **Orbiting-window stability fix**: `focusfly` only re-targets when switching focus or leaving overview, and `Camera.lock_target` pins `cur.target = follow->pos` during zoom/angle tweens on an already-followed satellite so orbiting windows stop tugging while you click or zoom inside them.

### System & Hardware Helpers (Zero Dotfiles in `/home/fioren`)
- **`bin/wifi-tui`** — Python `curses` WiFi manager over `iw` + `wpa_supplicant` + `dhcpcd` (~4–6 MB RAM, replaces NetworkManager).
- **`bin/start-progressive`** — `dbus-run-session` + `seatd` Wayland session wrapper that also starts `pipewire`, `wireplumber`, and `pipewire-pulse` (with `trap kill` cleanup) if installed.
- **`bin/wl-run`** — short helper for Electron/Chromium apps needing `--ozone-platform=wayland --no-sandbox` on kernels without `CONFIG_USER_NS`.
- **`etc/doas.conf`** — minimal privilege escalation via `OpenDoas v6.8.2` (`--with-shadow --with-timestamp`, no PAM, `permit persist :wheel`).
- **`etc/nix/nix.conf` & `etc/profile.d/nix.sh`** — tuned single-user Nix (`build-users-group =`, `0 MB` daemon RAM, `sandbox = false` for `# CONFIG_USER_NS is not set`, `filter-syscalls = true`, `max-jobs = 4`, `cores = 3`, `download-buffer-size = 134217728`, `auto-optimise-store = true`, `experimental-features = nix-command flakes`).
- **`etc/profile.d/wayland-apps.sh`** — global Wayland env vars (`NIXOS_OZONE_WL`, `ELECTRON_OZONE_PLATFORM_HINT`, `MOZ_ENABLE_WAYLAND`, `GDK_BACKEND`, `QT_QPA_PLATFORM`, `SDL_VIDEODRIVER`).
- **`etc/local.d/vivobook-sysfs.start` & `etc/udev/rules.d/`** — `video`-group write permissions for backlight, `platform_profile`, AMD EPP, and CPU boost.

---

## Repository Layout
```text
.
├── assets/                          # Rendered preview screenshots
├── bin/
│   ├── start-progressive            # Wayland session launcher
│   ├── wifi-tui                     # Lightweight curses WiFi manager
│   └── wl-run                       # Wayland + --no-sandbox helper
├── etc/
│   ├── doas.conf
│   ├── fioren-bar/config.conf       # Native hot-reloaded fioren-bar config (94 keys)
│   ├── local.d/vivobook-sysfs.start # Restores /etc/fioren-power-profile & video perms
│   ├── nix/nix.conf
│   ├── profile.d/{nix,wayland-apps}.sh
│   └── udev/rules.d/{50-amd-epp,90-backlight}.rules
├── fioren-bar/                      # Pure C bar + config.h + notify.h + C2 launcher
├── fonts/NotoSerif-SemiBoldItalic.ttf
├── progressive/
│   ├── patch-config.py              # Idempotent /etc/progressive/config.py patcher
│   └── patch-progressive.py         # Upstream Progressive (85ff702) C patcher
├── wallpapers/wallhaven-jedpzw.jpg
├── install.sh                       # Chroot installer for USB or internal SSD
└── snapshot-from-ssd.sh             # Pull live /etc/progressive/config.py (ro)
```

---

## Usage

### 1. Snapshot live Progressive config (optional, once from USB SSD)
Saves your exact `/etc/progressive/config.py` (including custom `move2`, `resize*`, `toggleattach`, `makecenter`, and `MODKEY+ALT` pan/zoom bindings) into `progressive/config.py`:
```bash
sudo ./snapshot-from-ssd.sh /dev/sda3
```

### 2. Install onto LFS root (USB SSD or internal NVMe SSD)
Requires base LFS `13.0-openrc` + kernel `6.18.10` + `seatd` + `underterm` + `progressive` already installed on the target partition (with matching UUIDs in `/etc/fstab` and `/boot/grub/grub.cfg`):
```bash
sudo ./install.sh /dev/nvme0n1pX --with-doas --with-nix --all-walls
```

### Notes
- Native live editing without rebuilding: `/etc/fioren-bar/config.conf` (auto-reloads in `~0.5 s`) and `/etc/progressive/config.py` (auto-reloads via inotify).
- Always run **`nix` as `fioren` (never with `doas`/`root`)** in single-user mode.
- Never install `sudo`/`doas` via Nix (`/nix/store` does not preserve setuid bits); use `--with-doas` to build `OpenDoas` natively.
- Live `cava` & MPRIS track info are optional: if `playerctl` / `cava` / PipeWire are not installed, `fioren-bar` keeps running cleanly with zero empty gaps or dummy bars.
- `install.sh` copies clean `fioren-bar` source to `/usr/src/fioren-bar/` for native edits inside LFS.
