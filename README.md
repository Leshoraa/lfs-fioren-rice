# lfs-fioren-rice

Reproducible, system-wide rice & configuration bundle for **Linux From Scratch 13.0-openrc** (AMD Ryzen 5 5600H, 14 GiB RAM, ASUS Vivobook TN3402QA) running **Progressive** (pure Wayland, no XWayland) + **underterm** — designed with **low RAM footprint** and **zero dotfiles in `/home/fioren`**.

---

## Previews

### `fioren-bar` (Top Bar + Media + Hover Drawers)
Pixel-matched to Arch's `Fioren V2` layout — `26px` capsule, `JetBrainsMono Nerd Font`, `Noto Serif SemiBold Italic` artist name, Cairo-drawn 9-bar visualizer, and automatic speaker ↔ music-note icon swap.

![fioren-bar preview](assets/fioren-bar-preview.png)

### C2 Full-Bar Morph Launcher (Built into `fioren-bar`)
Triggered via `Super+D` (`pkill -USR1 -x fioren-bar`). One unified layer-shell surface smoothly morphs (`160 ms easeOutCubic`) from the compact top bar into a `524×256 px` Split Editorial launcher — **0 MB extra daemon RAM**.

![C2 Full-Bar Morph Launcher preview](assets/fioren-launcher-c2.png)

*(Preview images use mock song/app entries to illustrate layout; runtime binaries read live data with zero dummy placeholders.)*

---

## Features

### `fioren-bar` (Pure C + Wayland `wlr-layer-shell` + Cairo/Pango)
- **Single-capsule top bar (`26px` tall)**, monochrome `Fioren V2` palette (`#0B0B0C` @ `85%`, `1.36px` `#2E2E2F` border, `#DBDCDE` fg, `#959798` active pill).
- **Clock** (`12h` default, click to toggle `%a | %H:%M | %e %b`), **alphabetical workspaces `A..E+`** (Progressive PIPC/1 `watch tag`, click/scroll to switch).
- **Real ALSA mixer (`snd_mixer_*`)** — click to mute, scroll ±5% volume (zero daemon, zero fork).
- **Live WiFi / Ethernet module** — signal-tier icon + hover speed drawer (` up  down` from `/proc/net/dev`, no `%`), click opens `underterm -e doas wifi-tui`.
- **Battery hover drawer (`7.8px`)** — capacity + charging/AC glyph, LCD backlight (`amdgpu_bl1`, scroll ±5%), CPU temp (`k10temp`), Open-Meteo weather cache (async 30-min refresh), and dual `platform_profile` + AMD EPP power-profile cycler (click to cycle `quiet` → `balanced` → `performance`).
- **Now-playing media segment** — driven by async `playerctl -F` pipe:
  - Idle / player-paused: shows speaker icon (`` / `󰖁`), hides media & 3rd separator.
  - Playing / manual-paused (`/tmp/waybar_manual_pause`): hides speaker, shows `󰎇` / `󰎊` + `Noto Serif SemiBold Italic` artist + `-` + 14-char truncated title (italic when paused) + 9-bar Cairo visualizer + 3rd separator.
  - On-demand `cava` child process spawned **only while `Playing`** and killed immediately on pause/stop (`0 MB & 0% CPU` when idle).

### Integrated C2 Launcher (`launcher.h` + `stb_image.h`)
- Smooth **`160 ms easeOutCubic` morph** directly inside `fioren-bar`; `exclusive_zone` stays fixed at `26px` so windows do not jump.
- **`Apps` mode** scans `.desktop` entries across XDG paths (including Nix `~/.nix-profile/share/applications`), skips `NoDisplay=true`, and registers `wifi-tui` (`doas wifi-tui`).
- **`Run` mode** scans `$PATH` (and runs raw commands directly on `Enter` when there are no matches).
- Full keyboard support (`wl_keyboard` + `xkbcommon`): UTF-8 typing, key repeat, `↑`/`↓`/`Ctrl+P`/`N`, `PgUp`/`PgDn`, `Ctrl+U`, `Tab` (`Apps` ↔ `Run`), `Esc`/`Ctrl+C`, plus mouse hover/click/scroll.
- Left panel decodes `rootimage` from `/etc/progressive/config.py` (JPEG/PNG via `stb_image.h`) into a compact cropped surface, freed automatically on close.

### System & Hardware Helpers (Zero Dotfiles in `/home/fioren`)
- **`bin/wifi-tui`** — Python `curses` WiFi manager over `iw` + `wpa_supplicant` + `dhcpcd` (~4–6 MB RAM, replaces NetworkManager).
- **`bin/start-progressive`** — minimal `dbus-run-session` + `seatd` Wayland session wrapper.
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
│   ├── local.d/vivobook-sysfs.start
│   ├── nix/nix.conf
│   ├── profile.d/{nix,wayland-apps}.sh
│   └── udev/rules.d/{50-amd-epp,90-backlight}.rules
├── fioren-bar/                      # Pure C bar + media + C2 morph launcher
├── fonts/NotoSerif-SemiBoldItalic.ttf
├── progressive/patch-config.py      # Idempotent /etc/progressive/config.py patcher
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
- Always run **`nix` as `fioren` (never with `doas`/`root`)** in single-user mode.
- Never install `sudo`/`doas` via Nix (`/nix/store` does not preserve setuid bits); use `--with-doas` to build `OpenDoas` natively.
- Live `cava` & MPRIS track info are optional: if `playerctl` / `cava` / PipeWire are not installed, `fioren-bar` keeps running cleanly with zero empty gaps or dummy bars.
