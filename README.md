# lfs-fioren-rice

System-wide Wayland desktop stack for **Linux From Scratch 13.0 (OpenRC)** running **Progressive** (no XWayland), **underterm**, **fioren-bar**, **PCManFM-Qt** (`qt6ct` + `Papirus-Fioren` + video thumbnails), **fioren-view**, **fioren-lock**, and **fioren-rec**. Works both natively on LFS+BLFS and out of the box on a fresh **pure LFS** (or any other x86_64 Linux device) via automatic `flake.nix` fallback.

![fioren-bar showcase collage](assets/00-collage.png)

## Components

| Component | Path | Summary |
|---|---|---|
| `progressive` | `progressive/` | Patched `nszmak35/progressive` (`85ff702`): no XWayland, live PIPC/1 palette updates, sharp corners (`scenefx_corner_radius = 0`), native `scale = 1.0`, smart camera focus (flies directly to newly opened windows from fullscreen / `Shift+F` fill / fit view instead of staying on the orbit center; keeps camera still when zoomed out, panned away, or in overview), signal-unmasked child spawns, lockscreen input/grab isolation, and layer-shell keyboard focus fixes |
| `underterm` | built via `install.sh` / `flake.nix` | Wayland-only `tarilka0gg/underterm` (`5e32030`) with live `$UNDERTERM_COLORS` `inotify` reload and 1.2× crisp sizing |
| `fioren-bar` | `fioren-bar/` | Pure C11 top bar + C2 morph launcher (`Super+D`), wallpaper carousel (`Super+Alt+W`), clipboard gallery (`Super+V`), Control Center (`Super+N`: single slider card, music player in notifications column, 2-line wrap + smooth expandable chevron, hidden scrollbar), power menu (`Alt+P`: `Poweroff` / `Reboot` / `Suspend` default / `Lock` / `Logout`), critically damped spring OSD/notifications (`notify.h`, seamless toast↔panel morph, 60 FPS drain bar, `SIGRTMIN+6` instant backlight wake), 60 FPS double-buffered SHM + SIMD panel cache, built-in OpenSSL TLS weather & album-art client (`fioren_http.h`, zero Python runtime), dynamic sysfs battery/backlight/CPU-temp/profile auto-detection (AMD/Intel), exact ALSA `Master`+`PCM` volume curve, live recording timer, dynamic palette extraction (`palette.h`) with live VSCodium sync, and automatic Wayland + sandbox handling for Electron/Chromium apps |
| `pcmanfm-qt` + `qt6ct` | installed via `install-nix-apps.sh` / `flake.nix` | Lightweight Qt6 file manager (Wayland-native, `1.2×` scale, `Adwaita Sans`) paired with `qt6ct` (`~/.config/qt6ct/colors/fioren.conf` + borderless flat `fioren-custom.qss` synced from wallpaper by `fioren-bar`), `Papirus-Fioren` (155 SVG templates recolored in C to the wallpaper primary color), and `fioren-videothumb` (fast `ffmpeg` video thumbnailer) |
| `fioren-view` | `fioren-view/` | Pure C Wayland image & video viewer (`libpng16`/`libjpeg`/`libwebp`/`stb_image` lossless decode + `ffmpeg`/`ffprobe` BT.709/BT.601 fixed-point YUV420P video pipe + PipeWire audio, diamond timeline/volume sliders, frame step, speed control, Properties/Media Info drawer) |
| `fioren-lock` | `fioren-lock/` | Pure C Wayland Horizon session lockscreen (`ext-session-lock-v1` + `zwlr_output_power_manager_v1` idle/suspend DPMS + `cairo`/`pangocairo` + fail-closed `flock`-serialized setuid-root `fioren-lock-auth`), pre-baked backdrop/text layer caches, Liberation Sans Bold clock, `fioren-bar`-matched pills (`y=4..33`, `color1 * 0.32` border), Wi-Fi SSID status pill, ink-centered icons, ketupat diamond bullets, damped shake error, and `Super+N` / hover top-capsule morphing music controller (with Pango ellipsis) |
| `fioren-portal` | `fioren-portal/` | Lightweight native C `org.freedesktop.portal.Desktop` (`OpenURI` v4 + `FileChooser` v3) paired with `/usr/local/bin/xdg-open`, `pcmanfm-qt` (directories), and `kdialog` (`zenity` fallback) so OAuth/Google logins and file pickers follow your Qt6 theme cleanly |
| `fioren-rec` | `fioren-rec/` | Native C Wayland screen recorder wrapper (`Super+R`): supports `gpu-screen-recorder` KMS/DRM direct scanout (`60.00 FPS` locked, GPU H.264), `wf-recorder` hardware VA-API (auto-detects AMD `radeonsi` / Intel `iHD`/`i965`), and `wlr-screencopy-v1` + `libx264` SHM |
| `fioren-hwctl` / `fioren-suspend` / `xdg-open` | `fioren-hwctl/` | Zero-dep pure-C11 hardware & desktop suite: universal laptop hardware CLI (`kbd`, `touch`, `numpad`), zero-fork `fioren-volume` (`alsa-lib`) and `fioren-brightness` (prefers `type=raw` backlight + `SIGRTMIN+6` bar wake), pure-C11 `fioren-suspend` (dynamic laptop & AMD s2idle wakeup guard, shared thermal lock, `--check` diagnostics), pure-C11 Wayland `xdg-open`, plus optional `fioren-numpad` daemon (auto-enabled only on compatible ASUS NumberPad 2.0 hardware) |
| `fioren-wifictl` / `wifi-tui` | `fioren-wifictl/` | On-demand pure-C11 Wi-Fi backend (`0 B` idle RAM) speaking directly to `/run/wpa_supplicant/<iface>` with `flock` serialization, caller-pipe cancellation, canonical public CA cert validation, RFC 1320 MD4 NT-hash for 802.1X/`eduroam` MSCHAPv2, bounded HTTP/1.0 no-redirect captive portal probe + Option 114, `dhcpcd` renew, `rfkill`, static IP/DNS, plus a zero-dependency pure-C11 ANSI/termios `wifi-tui` |
| `fioren-keeper` | `fioren-keeper/` | Pure-C OpenRC `supervise-daemon` maintainer for multi-month uptime & s2idle suspend/resume: `timerfd(CLOCK_BOOTTIME)` + `signalfd()` zero-fork polling loop, direct `/sys`+`/proc` CPU/GPU/NVMe/BAT thermal guard (AMD/Intel boost & `quiet`/`low-power` compat, shared `flock` with `fioren-suspend`), automatic AC↔Battery transition profile + AMD eDP `panel_power_savings` (ABM), built-in RFC 5905 SNTPv4 clock sync, FD/mmap-aware safe `/tmp` cleanup, atomic log rotation (`rename` + `SIGHUP` + `gzip`), lean `nice 19`/`IOPRIO_CLASS_IDLE` Nix GC & `fstrim`, tmpfs/disk/inode/zram/zombie/FD sentinel, and OpenRC service watchdog |
| `battop` | `fioren-battop/` | Zero-dependency pure-C battery & power TUI (opened in `underterm` by clicking the battery icon/percentage in `fioren-bar`): dynamically discovers system battery/AC/hwmon across any laptop, live Braille power-draw graph (W), voltage/current/EMA time estimate, health/wear/cycle count/charge cap, CPU/GPU/BAT/NVMe temps, power profile, and `s2idle` stats |
| System configs | `etc/`, `bin/`, `sync-to-system.sh` | Parallel OpenRC boot (`rc_parallel="YES"`, pruned no-op boot services, single-pass `udev-trigger`), PipeWire/WirePlumber low-RAM profiles, `/etc/asound.conf`, `modprobe.d/snd-hda-powersave.conf` (1s HDA codec D3 sleep), `lowmem.sh`, `wayland-apps.sh`, `doas.conf`, `nix.conf` (`sandbox = relaxed`), portable `/etc/local.d/fioren-sysfs.start` & `/etc/udev/rules.d/50-cpu-epp.rules`, optional per-hardware quirks (`modprobe.d/{asus-wmi,iwlwifi}.conf`, `98-usb-powersave.rules`, `99-fix-touchscreen-pm.rules` — safe no-ops on other hardware), OpenRC `supervise-daemon` services (`fioren-keeper`, `earlyoom`, optional `fioren-numpad`), `etc/kernel/long-uptime-fragment.config`, `sync-to-system.sh` live deploy script, `start-progressive`, `fioren-shot`, `fioren-gamemode` (rootless temporary performance boost + RADV GPL / mailbox Vulkan wrapper) |

## Installation

### 1. Fresh Pure LFS (no BLFS installed yet, e.g. new internal SSD / PC from Windows)

Minimal requirements on pure LFS before running the installer:
- Bootable LFS with working internet connection, `curl`, `tar`, `xz`, and `/etc/ssl/certs/ca-certificates.crt`.
- Kernel drivers enabled for your hardware: DRM/KMS GPU (`amdgpu` / `i915` / `nouveau`), network/Wi-Fi, sound (`snd_hda_intel`), input (`evdev`/`hid`), `CONFIG_INPUT_UINPUT=y/m` (plus optional `CONFIG_I2C_CHARDEV=y/m` fallback) for `fioren-numpad`, and `CONFIG_USER_NS=y` (recommended so Electron/Chromium apps run sandboxed without `--no-sandbox`).
- A non-root user (e.g. `fioren`).

Log in on TTY inside LFS, clone or copy this repo, and run:

```bash
su -c './install.sh --with-doas --with-apps --user fioren'
```

What happens automatically:
1. Detects that BLFS Wayland/graphics libraries are not installed in `/usr`.
2. Installs `/etc` configs, `/etc/asound.conf`, `/etc/fonts/local.conf`, helpers, fonts, and wallpapers.
3. Builds & installs OpenDoas (`--with-doas`) and single-user Nix 2.36.1.
4. Installs the complete `flake.nix` desktop bundle (`progressive` wrapped with Nix Mesa DRI/GBM/EGL + XKB keymaps, `underterm`, `fioren-bar`, `pcmanfm-qt`, `qt6ct`, `papirus-icon-theme`, `kdialog`, `fioren-rec`, `seatd`, `dbus`, `pipewire`, `wireplumber`, `playerctl`, `cava`, `libnotify`, `grim`, `slurp`, `wl-clipboard`, `starship`, JetBrainsMono Nerd Font, Noto Fonts).
5. Creates & enables the OpenRC `seatd` and `local` services and adds your user to `video`, `audio`, `input`, and `wheel`.
6. Installs desktop apps (`falkon`, `vscodium`, `antigravity-ide`, `btop`, `git`, `gh`) and default app configs (`--with-apps`).

Reboot (or start `seatd` and log in on `tty1`) — `zz-auto-progressive.sh` launches the desktop automatically.

### 2. LFS with BLFS Already Installed (Native `/usr` Compile)

Run the exact same command inside LFS:

```bash
doas ./install.sh --with-doas --with-nix --with-apps
```

When BLFS dev libraries (`wlroots-0.20`, `scenefx-0.5`, `cairo`, `pango`, `alsa-lib`, `libdrm`, `libinput`, `xkbcommon`, etc.) are present in `/usr`, `install.sh` automatically compiles `progressive`, `underterm`, `fioren-bar`, and `fioren-rec` natively into `/usr/bin/`.

### 3. Installing from Another Host OS (`--host`)

To install onto an unmounted internal SSD LFS partition from a live USB or another Linux distro:

```bash
sudo ./install.sh --host /dev/nvme0n1pX --with-doas --with-nix --with-apps --user fioren
```

### Flags Reference

| Flag | Description |
|---|---|
| *(default)* | Install directly to `/` inside the running LFS system |
| `--host <dev>` | Mount `<dev>` at `/mnt/lfs-install`, bind virtual filesystems, and install via `chroot` |
| `--via-nix` | Force the `flake.nix` desktop bundle even if BLFS libraries exist |
| `--native-only` | Abort instead of falling back to `flake.nix` when BLFS libraries are missing |
| `--with-doas` | Build and install OpenDoas v6.8.2 (`/etc/doas.conf`) |
| `--with-nix` | Install single-user Nix 2.36.1 and `/etc/nix/nix.conf` |
| `--with-apps` | Run `fioren-nix-apps` as `--user` to install desktop apps and default configs (`btop`, `VSCodium`, `Antigravity IDE`) |
| `--user <name>` | Target non-root username (defaults to `DOAS_USER` / `SUDO_USER` / `fioren`) |
| `--skip-progressive` | Skip building `progressive` (native mode) |
| `--skip-underterm` | Skip building `underterm` (native mode) |
| `--skip-rec` | Skip building `fioren-rec` (native mode; auto-skipped if `ffmpeg`/`libpipewire-0.3` are absent) |

You can also install or update Nix desktop apps separately anytime as your normal user:

```bash
fioren-nix-apps             # runtime tools + Falkon, VSCodium, Antigravity IDE + app configs
fioren-nix-apps --core-only # runtime tools only (pipewire, grim, slurp, wl-clipboard, git, gh, btop)
```

## Configuration Files

After a fresh install, system-wide configs live under `/etc/` (most support an optional per-user override under `~/.config/` and hot-reload automatically):

| Area | Primary Config | User Override / Notes |
|---|---|---|
| Bar, launcher, OSD, notifications, palette (`fioren-bar`) | `/etc/fioren-bar/config.conf` | `~/.config/fioren-bar/config.conf` — hot-reloads every 500 ms (or `pkill -USR2 -x fioren-bar`) |
| Compositor, animations, blur, borders, keybinds (`progressive`) | `/etc/progressive/config.py` | `~/.config/progressive/config.py` — hot-reloads live via `inotify` |
| Screen recorder (`fioren-rec`) | `Super+R` binding in `/etc/progressive/config.py` | CLI flags: `fioren-rec toggle [--fps 60] [--crf 18] [--no-audio] [-o file.mp4]`; saves to `~/Videos/Recordings/` |
| Screenshots (`fioren-shot`) | `/usr/local/bin/fioren-shot` | Bindings in `/etc/progressive/config.py`; saves to `~/Pictures/Screenshots/` |
| File manager & Qt6 theme (`pcmanfm-qt`, `qt6ct`) | `~/.config/pcmanfm-qt/default/settings.conf`, `~/.config/qt6ct/qt6ct.conf` | Templates in `/etc/fioren-templates/{pcmanfm-qt,qt6ct}/`; palette + `Papirus-Fioren` icons sync from wallpaper via `fioren-bar`, flat QSS at `~/.config/qt6ct/qss/fioren-custom.qss`, video thumbnailer at `~/.local/share/thumbnailers/fioren-video.thumbnailer` (`fioren-videothumb`) |
| Browser (`falkon`) | `~/.config/falkon/profiles/default/settings.ini`, `~/.config/falkon/themes/fioren/` | Templates in `/etc/fioren-templates/falkon/`; flat borderless Fioren theme tracks `qt6ct` + `Papirus-Fioren` live, `fioren-bar` updates dark Google `start.html` on wallpaper change, built-in AdBlock (`EasyList`, `EasyPrivacy`, `Fanboy's Annoyance`, `Peter Lowe`, `ABPindo`, `NoCoin`) + low-RAM QtWebEngine flags, auto-hide tab/URL header on top hover (`falkon-autohide/`; disable via `FIOREN_FALKON_AUTOHIDE=0`) |
| Terminal (`underterm`) | `/etc/underterm/config` | Live palette exported to `/tmp/fioren-theme/colors` (`$UNDERTERM_COLORS`) |
| Shell prompt (`starship`) | `/etc/starship.toml` | Loaded via `/etc/profile.d/starship.sh` |
| GTK3/GTK4 & GSettings (dark theme, file dialogs, DPI/cursor for GUI apps) | `/etc/gtk-{3,4}.0/settings.ini` | `~/.config/gtk-{3,4}.0/settings.ini`, `~/.config/glib-2.0/settings/keyfile` (read by Electron/VSCodium and other GTK apps; native desktop components do not use GTK; zero daemon) |
| Audio (`PipeWire` / `WirePlumber` / `ALSA`) | `/etc/asound.conf`, `/etc/pipewire/*.conf.d/50-minimal.conf`, `/etc/wireplumber/wireplumber.conf.d/50-minimal.conf` | Low-RAM profile; full audio quality preserved |
| Hardware state & boot hooks | `/etc/local.d/fioren-sysfs.start`, `/etc/udev/rules.d/*.rules`, `/etc/init.d/fioren-numpad` | Persisted states in `/etc/fioren-{wallpaper,power-profile,charge-limit,brightness,audio,bluetooth,kbd-backlight,touchscreen}`; `fioren-numpad` is auto-enabled only on compatible ASUS NumberPad hardware |
| Session env & TTY1 auto-start | `/etc/profile.d/{wayland-apps,lowmem,nix,zz-auto-progressive}.sh` | Session wrapper at `/usr/local/bin/start-progressive` |
| Privileges & Nix | `/etc/doas.conf`, `/etc/nix/nix.conf` | Templates for user apps in `/etc/fioren-templates/` |
| Desktop apps (`--with-apps`) | `~/.config/VSCodium/User/settings.json`, `~/.config/btop/btop.conf`, `~/.config/Antigravity IDE/User/settings.json` | VSCodium colors auto-sync live whenever wallpaper changes |

## Keybindings

| Binding | Action |
|---|---|
| `Super+T` | Open `underterm` |
| `Super+E` | Open `pcmanfm-qt` |
| `Super+B` | Open default browser (`falkon`) |
| `Super+C` | Open VSCodium (`codium`, auto Wayland + sandbox fallback) |
| `Super+D` | Toggle C2 launcher (`Apps` / `Run` / `Walls` / `Clip`) |
| `Super+Alt+W` | Toggle `Walls` wallpaper selector (live palette sync to bar, compositor, terminal, VSCodium) |
| `Super+V` | Toggle `Clip` clipboard history |
| `Super+N` | Toggle Control Center & notifications |
| `Alt+P` | Toggle Power Menu (`Poweroff` `p` / `Reboot` `r` / `Suspend` `s` / `Lock` `l` / `Logout` `e`; auto-locks on `Suspend`) |
| `Super+R` | Toggle native screen recording (`fioren-rec`, saves to `~/Videos/Recordings/`) |
| `Super+Shift+T` | Toggle touchscreen soft-enable in Progressive (`toggletouch`, disabled by default on every boot) |
| `XF86TouchpadToggle` / `On` / `Off` | Toggle or set touchpad via libinput in Progressive (`toggletouchpad`, also handles Precision Touchpad `Super+Ctrl+F24` & `fioren-hwctl touchpad`) |
| `Super+Alt+N` | Toggle ASUS NumberPad (`fioren-hwctl numpad toggle`, or tap top-right corner of touchpad) |
| `XF86KbdBrightnessUp/Down` / `LightOnOff` | Adjust or cycle keyboard backlight (`fioren-hwctl kbd up/down/cycle`) |
| `Print` | Fullscreen screenshot (`fioren-shot full`) |
| `Super+Shift+S` | Area screenshot (`fioren-shot area`) |
| `Super+Ctrl+S` | 5s delayed fullscreen screenshot (`fioren-shot timer5`) |
| `Super+Shift+F` | Toggle fill window |
| `Super+Alt+M` | Toggle 2D / 3D orbital mode |
| `Super+Return` | Center camera on focused window |
| `Super+Arrows` | Focus neighbor window by direction |
| `Super+Shift+Arrows` | Resize focused window |
| `Super+Ctrl+Left/Right` | Cycle workspaces |
| `Super+Alt+D` | Detach / re-attach orbit |
| `Super+Alt+Return` | Promote window to orbit center |
| `Super+Left-Drag` | Move window |
| `Super+Alt+Left-Drag` | Pan canvas |
| `Super+Alt+Scroll` | Zoom in / out |

## Previews

![fioren-bar states](assets/01-bar.png)
![C2 Morph Launcher](assets/02-launcher.png)
![Bar-Docked OSD and Notifications](assets/03-notify.png)
![Wallpaper Selector](assets/04-walls.png)
![Clipboard History](assets/05-clipboard.png)
![Control Center](assets/06-control.png)
![Power Menu](assets/07-power.png)
![fioren-lock Session Lockscreen](assets/08-lock.png)
![fioren-view Image & Video Viewer](assets/09-view.png)

## Notes & Troubleshooting

- **Single-user Nix**: always run `nix` and `fioren-nix-apps` as your normal user, never via `doas` or `root`.
- **Hardware portability**: all runtime binaries (`fioren-bar`, `fioren-lock`, `fioren-keeper`, `fioren-suspend`, `fioren-hwctl`, `fioren-brightness`, `fioren-rec`, `battop`, `wifi-tui`) auto-detect GPU vendor (AMD/Intel/NVIDIA), battery/AC sysfs, backlight (`raw` > `platform` > `firmware`), CPU/GPU hwmon, `cpufreq/boost` vs `intel_pstate/no_turbo`, and `quiet` vs `low-power` ACPI profiles at runtime. `etc/kernel/config-7.3.11-lfs-13.0-openrc` is provided only as a reference snapshot (use `etc/kernel/long-uptime-fragment.config` on your own kernel `.config` for other hardware).
- **Electron / Chromium apps**: `fioren-bar` automatically sets `NIXOS_OZONE_WL=1`, passes `--ozone-platform-hint=auto`, and adds `--no-sandbox` only if `/proc/self/ns/user` is missing (`CONFIG_USER_NS` disabled). Once `CONFIG_USER_NS=y` is enabled in your kernel, `--no-sandbox` is no longer added.
- **VSCodium icon theme**: install Material icons with `codium --install-extension pkief.material-icon-theme`.
- **Live config hot-reload**: `/etc/fioren-bar/config.conf` (500 ms poll or `SIGUSR2`) and `/etc/progressive/config.py` (`inotify`).

## Credits

- **Fioren (`Leshoraa`)** — `lfs-fioren-rice`, `fioren-bar`, `fioren-view`, `fioren-lock`, `fioren-portal`, `fioren-rec`, `progressive` patcher, and LFS installer.
- **nszmak35** — [`progressive`](https://github.com/nszmak35/progressive) (`85ff702`).
- **tarilka0gg** — [`underterm`](https://github.com/tarilka0gg/underterm) (`5e32030`).
- **Drew DeVault / wayland-protocols** — Wayland protocol XML specs.
- **Sean Barrett** — `stb_image.h` (public domain).
- **Google Noto Project** — `NotoSerif-SemiBoldItalic.ttf` (OFL-1.1).
