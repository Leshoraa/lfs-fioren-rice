#!/usr/bin/env bash
# Installer for lfs-fioren-rice.
# Default installs natively inside a booted LFS system (writes to /).
# Automatically falls back to flake.nix (--via-nix) when BLFS Wayland libraries are absent.
set -euo pipefail

PROGRESSIVE_REPO="https://github.com/nszmak35/progressive.git"
PROGRESSIVE_REF="85ff702"
UNDERTERM_REPO="https://github.com/tarilka0gg/underterm.git"
UNDERTERM_REF="5e32030"

usage() {
    cat <<EOF
Usage:
  Inside LFS (default):
    doas $0 [flags]
    su -c '$0 --with-doas --with-apps --user <username>'

  From another host OS (mount + chroot):
    sudo $0 --host /dev/nvme0n1pX [flags]

Flags:
  --host <dev>         Mount LFS root partition <dev> and install via chroot
  --via-nix            Force flake.nix desktop stack (auto-enabled on pure LFS without BLFS)
  --native-only        Fail if BLFS dev libraries are missing instead of falling back to Nix
  --with-doas          Build and install OpenDoas v6.8.2 (shadow + timestamp, no PAM)
  --with-nix           Install Nix 2.36.1 single-user + /etc/nix/nix.conf
  --with-apps          Install Nix runtime tools & desktop apps for --user
  --skip-progressive   Skip building nszmak35/progressive (native mode)
  --skip-underterm     Skip building tarilka0gg/underterm (native mode)
  --skip-rec           Skip building fioren-rec (native mode)
  --user <name>        Target LFS username (default: DOAS_USER/SUDO_USER, else first UID 1000..65533)
EOF
}

HOST_MODE=0
DEV=""
VIA_NIX=0
NATIVE_ONLY=0
WITH_DOAS=0
WITH_NIX=0
WITH_APPS=0
SKIP_PG=0
SKIP_UT=0
SKIP_REC=0
TARGET_USER="${DOAS_USER:-${SUDO_USER:-}}"
[ "$TARGET_USER" = "root" ] && TARGET_USER=""

while [ $# -gt 0 ]; do
    case "$1" in
        --host)
            shift
            DEV="${1:-}"
            [ -n "$DEV" ] && [ -b "$DEV" ] || { echo "ERROR: --host requires a valid block device (e.g. /dev/nvme0n1p2)" >&2; exit 1; }
            HOST_MODE=1
            ;;
        --via-nix)          VIA_NIX=1 ;;
        --native-only)      NATIVE_ONLY=1 ;;
        --with-doas)        WITH_DOAS=1 ;;
        --with-nix)         WITH_NIX=1 ;;
        --with-apps)        WITH_APPS=1 ;;
        --skip-progressive) SKIP_PG=1 ;;
        --skip-underterm)   SKIP_UT=1 ;;
        --skip-rec)         SKIP_REC=1 ;;
        --all-walls)        ;;
        --user)
            shift
            TARGET_USER="${1:-}"
            [ -n "$TARGET_USER" ] || { echo "ERROR: --user requires a username" >&2; exit 1; }
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        /dev/*)
            [ -b "$1" ] || { echo "ERROR: not a block device: $1" >&2; exit 1; }
            DEV="$1"
            HOST_MODE=1
            ;;
        *)
            echo "Unknown flag: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
    shift
done

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root (doas $0 ... or su -c '$0 ...' or sudo $0 --host /dev/sdXN ...)" >&2
    exit 1
fi

REPO="$(cd "$(dirname "$0")" && pwd)"
if [ "$HOST_MODE" -eq 1 ]; then
    TARGET="/mnt/lfs-install"
else
    TARGET=""
fi

PG_WORK="$TARGET/tmp/progressive-build"
UT_WORK="$TARGET/tmp/underterm-build"
BAR_WORK="$TARGET/tmp/fioren-bar-build"
FM_WORK="$TARGET/tmp/fioren-fm-build"
VIEW_WORK="$TARGET/tmp/fioren-view-build"
PORTAL_WORK="$TARGET/tmp/fioren-portal-build"
REC_WORK="$TARGET/tmp/fioren-rec-build"
DOAS_WORK="$TARGET/tmp/opendoas-build"
NIX_WORK="$TARGET/tmp/nix-install"
FLAKE_WORK="$TARGET/tmp/fioren-flake"
HWCTL_WORK="$TARGET/tmp/fioren-hwctl-build"
WIFICTL_WORK="$TARGET/tmp/fioren-wifictl-build"
LOCK_WORK="$TARGET/tmp/fioren-lock-build"
RES_BAK=""
DID_MOUNT=0

run_in_target() {
    if [ "$HOST_MODE" -eq 1 ]; then
        chroot "$TARGET" env PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin" "$@"
    else
        "$@"
    fi
}

ensure_target_dns() {
    if [ "$HOST_MODE" -eq 1 ] && [ -z "$RES_BAK" ]; then
        if [ -e "$TARGET/etc/resolv.conf" ] || [ -L "$TARGET/etc/resolv.conf" ]; then
            RES_BAK="$(mktemp)"
            cp -a "$TARGET/etc/resolv.conf" "$RES_BAK"
        fi
        rm -f "$TARGET/etc/resolv.conf"
        cp -L /etc/resolv.conf "$TARGET/etc/resolv.conf"
    fi
}

cleanup() {
    set +e
    if [ -n "$RES_BAK" ]; then
        rm -f "$TARGET/etc/resolv.conf"
        if [ -e "$RES_BAK" ] || [ -L "$RES_BAK" ]; then
            cp -a "$RES_BAK" "$TARGET/etc/resolv.conf"
        fi
        rm -f "$RES_BAK"
    fi
    rm -rf "$PG_WORK" "$UT_WORK" "$BAR_WORK" "$FM_WORK" "$VIEW_WORK" "$PORTAL_WORK" "$REC_WORK" "$DOAS_WORK" "$NIX_WORK" "$FLAKE_WORK" "$HWCTL_WORK" "$LOCK_WORK"
    if [ "$HOST_MODE" -eq 1 ]; then
        for d in dev/pts dev sys proc; do
            mountpoint -q "$TARGET/$d" && umount "$TARGET/$d"
        done
        if [ "$DID_MOUNT" -eq 1 ] && mountpoint -q "$TARGET"; then
            sync
            umount "$TARGET"
        fi
        rmdir "$TARGET" 2>/dev/null || true
    fi
}
trap cleanup EXIT

if [ "$HOST_MODE" -eq 1 ]; then
    if mountpoint -q "$TARGET"; then
        echo "ERROR: $TARGET is already mounted." >&2
        exit 1
    fi
    mkdir -p "$TARGET"
    mount "$DEV" "$TARGET"
    DID_MOUNT=1
    mount --bind /proc "$TARGET/proc"
    mount --bind /sys "$TARGET/sys"
    mount --bind /dev "$TARGET/dev"
    mount --bind /dev/pts "$TARGET/dev/pts"
    echo "[mode] Host chroot install -> $DEV ($TARGET)"
else
    echo "[mode] Live LFS install -> / (user: $TARGET_USER)"
fi

# Auto-detect target user when not passed via --user, DOAS_USER, or SUDO_USER.
if [ -z "$TARGET_USER" ] && [ -r "$TARGET/etc/passwd" ]; then
    TARGET_USER="$(awk -F: '$3 >= 1000 && $3 < 65534 && $7 !~ /(nologin|false)$/ { print $1; exit }' "$TARGET/etc/passwd" 2>/dev/null || true)"
fi
if [ -z "$TARGET_USER" ]; then
    echo "ERROR: could not detect target non-root user in ${TARGET:-/}/etc/passwd; pass --user <name>." >&2
    exit 1
fi

# Detect whether native BLFS build dependencies are present; fall back to flake.nix on pure LFS.
echo "[1/8] Checking target prerequisites"
MISSING_NATIVE="$(SKIP_PG="$SKIP_PG" SKIP_UT="$SKIP_UT" run_in_target /bin/sh -c '
missing=""
req_bins="cc make pkg-config wayland-scanner"
[ "${SKIP_PG:-0}" -eq 0 ] && req_bins="$req_bins python3"
[ "${SKIP_UT:-0}" -eq 0 ] && req_bins="$req_bins python3 tic"
for b in $req_bins; do
    command -v "$b" >/dev/null 2>&1 || missing="$missing bin:$b"
done
req_pkgs="wayland-client cairo pangocairo pango gobject-2.0 gio-2.0 alsa xkbcommon zlib libpng16"
[ "${SKIP_PG:-0}" -eq 0 ] && req_pkgs="$req_pkgs wlroots-0.20 scenefx-0.5 wayland-server libinput pixman-1 libdrm"
[ "${SKIP_UT:-0}" -eq 0 ] && req_pkgs="$req_pkgs wayland-cursor pixman-1 fontconfig freetype2 harfbuzz libpng zlib"
for p in $req_pkgs; do
    pkg-config --exists "$p" 2>/dev/null || missing="$missing pkg:$p"
done
echo "$missing"
' || true)"

if [ "$VIA_NIX" -eq 0 ] && [ -n "$MISSING_NATIVE" ]; then
    if [ "$NATIVE_ONLY" -eq 1 ]; then
        echo "ERROR: missing required BLFS packages:$MISSING_NATIVE" >&2
        echo "Install them inside LFS or drop --native-only to use the automatic flake.nix stack." >&2
        exit 1
    fi
    echo "Pure LFS / missing BLFS libraries detected ($MISSING_NATIVE)."
    echo "Switching to flake.nix desktop bundle (--via-nix)."
    VIA_NIX=1
fi

if [ "$VIA_NIX" -eq 1 ]; then
    TARGET_HOME="$(run_in_target getent passwd "$TARGET_USER" 2>/dev/null | cut -d: -f6 || true)"
    [ -n "$TARGET_HOME" ] || TARGET_HOME="/home/$TARGET_USER"
    if ! run_in_target /bin/sh -c "test -x '$TARGET_HOME/.nix-profile/bin/nix' || command -v nix >/dev/null 2>&1"; then
        WITH_NIX=1
    fi
else
    for hcmd in python3; do
        command -v "$hcmd" >/dev/null 2>&1 || { echo "ERROR: missing $hcmd" >&2; exit 1; }
    done
    if [ "$SKIP_PG" -eq 0 ] || [ "$SKIP_UT" -eq 0 ]; then
        command -v git >/dev/null 2>&1 || { echo "ERROR: missing git (needed to fetch progressive/underterm)" >&2; exit 1; }
    fi
    if [ "$SKIP_REC" -eq 0 ]; then
        if ! run_in_target /bin/sh -c 'for p in libavformat libavcodec libavutil libswscale libswresample libpipewire-0.3; do pkg-config --exists "$p" 2>/dev/null || exit 1; done'; then
            echo "WARN: ffmpeg/libpipewire dev packages missing; skipping native fioren-rec build"
            SKIP_REC=1
        fi
    fi
fi

if [ "$WITH_DOAS" -eq 1 ] || [ "$WITH_NIX" -eq 1 ]; then
    command -v curl >/dev/null 2>&1 || { echo "ERROR: missing curl (needed for --with-doas/--with-nix)" >&2; exit 1; }
fi

echo "[2/8] Installing /etc configs & /usr/local helpers"
install -d -m 755 "$TARGET/etc/nix" "$TARGET/etc/profile.d" "$TARGET/etc/local.d" "$TARGET/etc/modprobe.d" \
    "$TARGET/etc/udev/rules.d" "$TARGET/etc/fioren-bar" "$TARGET/etc/progressive" \
    "$TARGET/etc/underterm" "$TARGET/etc/fioren-fm" "$TARGET/etc/gtk-3.0" "$TARGET/etc/gtk-4.0" \
    "$TARGET/etc/fonts" "$TARGET/etc/fioren-templates" "$TARGET/etc/fioren-templates/fastfetch" "$TARGET/etc/sysctl.d" \
    "$TARGET/etc/wireplumber/wireplumber.conf.d" \
    "$TARGET/etc/pipewire/pipewire.conf.d" \
    "$TARGET/etc/pipewire/client.conf.d" \
    "$TARGET/usr/local/bin" "$TARGET/usr/local/sbin" "$TARGET/usr/local/libexec" \
    "$TARGET/usr/share/fonts/noto" "$TARGET/usr/share/wallpapers/Walls" \
    "$TARGET/usr/share/applications" "$TARGET/usr/src/fioren-bar" "$TARGET/usr/src/fioren-fm" "$TARGET/usr/src/fioren-view" "$TARGET/usr/src/fioren-rec" "$TARGET/usr/src/fioren-hwctl" "$TARGET/usr/src/fioren-wifictl" "$TARGET/usr/src/fioren-lock" "$TARGET/usr/src/fioren-portal" "$TARGET/etc/init.d"

install -m 644 "$REPO/etc/asound.conf"                  "$TARGET/etc/asound.conf"
install -m 644 "$REPO/etc/fonts/local.conf"             "$TARGET/etc/fonts/local.conf"
install -m 644 "$REPO/etc/fioren-bar/config.conf"       "$TARGET/etc/fioren-bar/config.conf"
install -m 644 "$REPO/etc/fioren-fm/config.conf"        "$TARGET/etc/fioren-fm/config.conf"
install -m 644 "$REPO/etc/gtk-3.0/settings.ini"         "$TARGET/etc/gtk-3.0/settings.ini"
install -m 644 "$REPO/etc/gtk-4.0/settings.ini"         "$TARGET/etc/gtk-4.0/settings.ini"
install -m 644 "$REPO/etc/underterm/config"             "$TARGET/etc/underterm/config"
install -m 644 "$REPO/etc/starship.toml"                "$TARGET/etc/starship.toml"
install -m 644 "$REPO/etc/profile.d/starship.sh"        "$TARGET/etc/profile.d/starship.sh"
install -m 644 "$REPO/etc/profile.d/wayland-apps.sh"      "$TARGET/etc/profile.d/wayland-apps.sh"
install -m 644 "$REPO/etc/profile.d/lowmem.sh"            "$TARGET/etc/profile.d/lowmem.sh"
install -m 644 "$REPO/etc/profile.d/nix.sh"               "$TARGET/etc/profile.d/nix.sh"
install -m 644 "$REPO/etc/profile.d/zz-auto-progressive.sh" "$TARGET/etc/profile.d/zz-auto-progressive.sh"
install -m 644 "$REPO/etc/wireplumber/wireplumber.conf.d/50-minimal.conf" "$TARGET/etc/wireplumber/wireplumber.conf.d/50-minimal.conf"
install -m 644 "$REPO/etc/pipewire/pipewire.conf.d/50-minimal.conf"       "$TARGET/etc/pipewire/pipewire.conf.d/50-minimal.conf"
install -m 644 "$REPO/etc/pipewire/client.conf.d/50-minimal.conf"         "$TARGET/etc/pipewire/client.conf.d/50-minimal.conf"
install -m 644 "$REPO/etc/fioren-templates/btop.conf"             "$TARGET/etc/fioren-templates/btop.conf"
install -m 644 "$REPO/etc/fioren-templates/fastfetch/config.jsonc" "$TARGET/etc/fioren-templates/fastfetch/config.jsonc"
install -m 644 "$REPO/etc/fioren-templates/zshrc"                 "$TARGET/etc/fioren-templates/zshrc"
install -m 644 "$REPO/etc/fioren-templates/vscodium-settings.json" "$TARGET/etc/fioren-templates/vscodium-settings.json"
install -m 644 "$REPO/etc/nix/nix.conf"                 "$TARGET/etc/nix/nix.conf"
install -m 755 "$REPO/etc/local.d/vivobook-sysfs.start" "$TARGET/etc/local.d/vivobook-sysfs.start"
install -m 644 "$REPO/etc/modprobe.d/asus-wmi.conf"     "$TARGET/etc/modprobe.d/asus-wmi.conf"
install -m 644 "$REPO/etc/udev/rules.d/50-amd-epp.rules"   "$TARGET/etc/udev/rules.d/50-amd-epp.rules"
install -m 644 "$REPO/etc/udev/rules.d/80-uinput.rules"    "$TARGET/etc/udev/rules.d/80-uinput.rules"
install -m 644 "$REPO/etc/udev/rules.d/90-backlight.rules" "$TARGET/etc/udev/rules.d/90-backlight.rules"
install -m 644 "$REPO/etc/udev/rules.d/91-kbd-backlight.rules" "$TARGET/etc/udev/rules.d/91-kbd-backlight.rules"
install -m 644 "$REPO/etc/udev/rules.d/92-bluetooth-rfkill.rules" "$TARGET/etc/udev/rules.d/92-bluetooth-rfkill.rules"
install -m 644 "$REPO/etc/udev/rules.d/99-battery-charge-threshold.rules" "$TARGET/etc/udev/rules.d/99-battery-charge-threshold.rules"
install -m 644 "$REPO/etc/udev/rules.d/99-fix-touchscreen-pm.rules" "$TARGET/etc/udev/rules.d/99-fix-touchscreen-pm.rules"
install -m 644 "$REPO/etc/udev/rules.d/98-usb-powersave.rules" "$TARGET/etc/udev/rules.d/98-usb-powersave.rules"
install -m 644 "$REPO/etc/sysctl.d/99-fioren-tuning.conf" "$TARGET/etc/sysctl.d/99-fioren-tuning.conf"
install -m 755 "$REPO/etc/init.d/fioren-numpad"           "$TARGET/etc/init.d/fioren-numpad"
install -m 755 "$REPO/etc/init.d/fioren-keeper"           "$TARGET/etc/init.d/fioren-keeper"
install -m 644 "$REPO/etc/fioren-keeper.conf"             "$TARGET/etc/fioren-keeper.conf"
install -d -m 755 "$TARGET/etc/default"
install -m 644 "$REPO/etc/default/earlyoom"               "$TARGET/etc/default/earlyoom"
install -m 644 "$REPO/progressive/config.py"            "$TARGET/etc/progressive/config.py"

if [ ! -e "$TARGET/etc/fioren-power-profile" ]; then
    echo "balanced" > "$TARGET/etc/fioren-power-profile"
fi
if [ ! -e "$TARGET/etc/fioren-wallpaper" ]; then
    echo "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg" > "$TARGET/etc/fioren-wallpaper"
fi
if [ ! -e "$TARGET/etc/fioren-charge-limit" ]; then
    echo "80" > "$TARGET/etc/fioren-charge-limit"
fi
for sf in /etc/fioren-power-profile /etc/fioren-wallpaper /etc/fioren-charge-limit /etc/fioren-audio /etc/fioren-brightness /etc/fioren-bluetooth /etc/fioren-kbd-backlight /etc/fioren-touchscreen; do
    [ -e "$TARGET$sf" ] || : > "$TARGET$sf"
    run_in_target chgrp video "$sf" 2>/dev/null || true
    chmod 664 "$TARGET$sf"
done

if run_in_target id "$TARGET_USER" >/dev/null 2>&1; then
    for grp in video audio input wheel; do
        run_in_target getent group "$grp" >/dev/null 2>&1 && \
            run_in_target usermod -aG "$grp" "$TARGET_USER" 2>/dev/null || true
    done
fi

if [ -e "$TARGET/etc/init.d/local" ] && [ -d "$TARGET/etc/runlevels/default" ]; then
    ln -sfn /etc/init.d/local "$TARGET/etc/runlevels/default/local"
fi
if [ -e "$TARGET/etc/init.d/fioren-numpad" ] && [ -d "$TARGET/etc/runlevels/default" ]; then
    ln -sfn /etc/init.d/fioren-numpad "$TARGET/etc/runlevels/default/fioren-numpad"
fi
if [ -e "$TARGET/etc/init.d/fioren-keeper" ] && [ -d "$TARGET/etc/runlevels/default" ]; then
    ln -sfn /etc/init.d/fioren-keeper "$TARGET/etc/runlevels/default/fioren-keeper"
fi
if [ -e "$TARGET/etc/init.d/earlyoom" ] && [ -d "$TARGET/etc/runlevels/default" ]; then
    ln -sfn /etc/init.d/earlyoom "$TARGET/etc/runlevels/default/earlyoom"
fi

install -m 755 "$REPO/bin/start-progressive" "$TARGET/usr/local/bin/start-progressive"
install -m 755 "$REPO/bin/fioren-keeper"     "$TARGET/usr/local/bin/fioren-keeper"
install -m 755 "$REPO/bin/fioren-shot"       "$TARGET/usr/local/bin/fioren-shot"
install -m 755 "$REPO/bin/brightness"        "$TARGET/usr/local/bin/brightness"
install -m 755 "$REPO/bin/volume"            "$TARGET/usr/local/bin/volume"
install -m 755 "$REPO/bin/wl-run"            "$TARGET/usr/local/bin/wl-run"
install -m 755 "$REPO/install-nix-apps.sh"   "$TARGET/usr/local/bin/fioren-nix-apps"
install -m 755 "$REPO/bin/wifi-tui"          "$TARGET/usr/local/sbin/wifi-tui"
install -m 755 "$REPO/bin/fioren-suspend"    "$TARGET/usr/local/sbin/fioren-suspend"
install -m 644 "$REPO/share/applications/wifi-tui.desktop" "$TARGET/usr/share/applications/wifi-tui.desktop"
install -m 644 "$REPO/share/applications/fioren-fm.desktop" "$TARGET/usr/share/applications/fioren-fm.desktop"
install -m 644 "$REPO/share/applications/fioren-view.desktop" "$TARGET/usr/share/applications/fioren-view.desktop"

echo "[2b/8] Building & installing fioren-hwctl, fioren-numpad, fioren-volume & fioren-brightness (pure C)"
cp -a "$REPO/fioren-hwctl"/{fioren-hwctl.c,fioren-numpad.c,fioren-volume.c,fioren-brightness.c,Makefile} "$TARGET/usr/src/fioren-hwctl/"
chown -R root:root "$TARGET/usr/src/fioren-hwctl"
if run_in_target /bin/sh -c 'command -v cc >/dev/null 2>&1 && command -v make >/dev/null 2>&1'; then
    rm -rf "$HWCTL_WORK"
    mkdir -p "$HWCTL_WORK"
    cp -a "$REPO/fioren-hwctl"/{fioren-hwctl.c,fioren-numpad.c,fioren-volume.c,fioren-brightness.c,Makefile} "$HWCTL_WORK/"
    run_in_target /bin/bash -c '
    set -euo pipefail
    cd /tmp/fioren-hwctl-build
    make clean && make
    make PREFIX=/usr/local install
    strip --strip-unneeded /usr/local/bin/fioren-hwctl /usr/local/sbin/fioren-numpad /usr/local/bin/volume /usr/local/bin/brightness 2>/dev/null || true
    ldd /usr/local/bin/fioren-hwctl /usr/local/sbin/fioren-numpad /usr/local/bin/volume /usr/local/bin/brightness | grep "not found" && exit 1 || echo "HWCTL_LDD_OK"
    '
else
    echo "WARN: cc/make missing in target; skipping fioren-hwctl/fioren-numpad build"
fi

echo "[2c/8] Building & installing fioren-wifictl (pure C)"
cp -a "$REPO/fioren-wifictl"/{fioren-wifictl.c,Makefile} "$TARGET/usr/src/fioren-wifictl/"
chown -R root:root "$TARGET/usr/src/fioren-wifictl"
if run_in_target /bin/sh -c 'command -v cc >/dev/null 2>&1 && command -v make >/dev/null 2>&1'; then
    rm -rf "$WIFICTL_WORK"
    mkdir -p "$WIFICTL_WORK"
    cp -a "$REPO/fioren-wifictl"/{fioren-wifictl.c,Makefile} "$WIFICTL_WORK/"
    run_in_target /bin/bash -c '
    set -euo pipefail
    cd /tmp/fioren-wifictl-build
    make clean && make
    make PREFIX=/usr/local install
    strip --strip-unneeded /usr/local/sbin/fioren-wifictl 2>/dev/null || true
    ldd /usr/local/sbin/fioren-wifictl | grep "not found" && exit 1 || echo "WIFICTL_LDD_OK"
    '
else
    echo "WARN: cc/make missing in target; skipping fioren-wifictl build"
fi

echo "[2c/8] Building & installing fioren-lock & fioren-lock-auth (pure C)"
cp -a "$REPO/fioren-lock"/{fioren-lock.c,fioren-lock-auth.c,Makefile} "$TARGET/usr/src/fioren-lock/"
chown -R root:root "$TARGET/usr/src/fioren-lock"
if run_in_target /bin/sh -c 'command -v cc >/dev/null 2>&1 && command -v make >/dev/null 2>&1 && command -v pkg-config >/dev/null 2>&1 && command -v wayland-scanner >/dev/null 2>&1 && for p in wayland-client wayland-protocols cairo pangocairo pango gobject-2.0 glib-2.0 xkbcommon libjpeg; do pkg-config --exists "$p" 2>/dev/null || exit 1; done'; then
    rm -rf "$LOCK_WORK"
    mkdir -p "$LOCK_WORK/fioren-lock" "$LOCK_WORK/fioren-bar"
    cp -a "$REPO/fioren-lock"/{fioren-lock.c,fioren-lock-auth.c,Makefile} "$LOCK_WORK/fioren-lock/"
    cp -a "$REPO/fioren-bar/stb_image.h" "$LOCK_WORK/fioren-bar/"
    run_in_target /bin/bash -c '
    set -euo pipefail
    cd /tmp/fioren-lock-build/fioren-lock
    make clean && make
    make PREFIX=/usr/local install
    chown root:root /usr/local/libexec/fioren-lock-auth
    chmod 4755 /usr/local/libexec/fioren-lock-auth
    strip --strip-unneeded /usr/local/bin/fioren-lock /usr/local/libexec/fioren-lock-auth 2>/dev/null || true
    ldd /usr/local/bin/fioren-lock /usr/local/libexec/fioren-lock-auth | grep "not found" && exit 1 || echo "LOCK_LDD_OK"
    '
else
    echo "WARN: Wayland/Cairo/XKB dev packages missing in target; skipping fioren-lock build"
fi

echo "[3/8] Installing font & wallpapers"
install -m 644 "$REPO/fonts/NotoSerif-SemiBoldItalic.ttf" "$TARGET/usr/share/fonts/noto/NotoSerif-SemiBoldItalic.ttf"
cp -a "$REPO/wallpapers"/. "$TARGET/usr/share/wallpapers/Walls/"
chown -R root:root "$TARGET/usr/share/wallpapers"
find "$TARGET/usr/share/wallpapers" -type d -exec chmod 755 {} +
find "$TARGET/usr/share/wallpapers" -type f -exec chmod 644 {} +

if [ "$WITH_DOAS" -eq 1 ]; then
    echo "[4/8] Building & installing OpenDoas v6.8.2"
    rm -rf "$DOAS_WORK"
    mkdir -p "$DOAS_WORK"
    curl -fL "https://github.com/Duncaen/OpenDoas/releases/download/v6.8.2/opendoas-6.8.2.tar.xz" -o "$DOAS_WORK/opendoas.tar.xz"
    tar -xJf "$DOAS_WORK/opendoas.tar.xz" -C "$DOAS_WORK"
    run_in_target /bin/bash -c '
    set -euo pipefail
    cd /tmp/opendoas-build/opendoas-6.8.2
    ./configure --prefix=/usr --sysconfdir=/etc --with-shadow --with-timestamp
    make -j"$(nproc)"
    make install
    chown root:root /usr/bin/doas
    chmod 4755 /usr/bin/doas
    '
    install -o root -g root -m 0400 "$REPO/etc/doas.conf" "$TARGET/etc/doas.conf"
    run_in_target /bin/sh -c 'doas -C /etc/doas.conf && echo "DOAS_OK"'
else
    echo "[4/8] Skipping OpenDoas (pass --with-doas to install)"
fi

if [ "$WITH_NIX" -eq 1 ]; then
    echo "[5/8] Installing Nix 2.36.1 (single-user for $TARGET_USER)"
    if ! run_in_target id "$TARGET_USER" >/dev/null 2>&1; then
        echo "ERROR: user '$TARGET_USER' does not exist (pass --user <name>)." >&2
        exit 1
    fi
    T_UID="$(run_in_target id -u "$TARGET_USER")"
    T_GID="$(run_in_target id -g "$TARGET_USER")"
    ensure_target_dns

    rm -rf "$NIX_WORK"
    mkdir -p "$NIX_WORK/unpack"
    URL="https://releases.nixos.org/nix/nix-2.36.1/nix-2.36.1-x86_64-linux.tar.xz"
    SHA="f2e2db957cdd61d1553e1080e984044413cf46c714ce06ba2e2cc9b84297e678"
    curl -fL "$URL" -o "$NIX_WORK/nix.tar.xz"
    echo "$SHA  $NIX_WORK/nix.tar.xz" | sha256sum -c -
    tar -xJf "$NIX_WORK/nix.tar.xz" -C "$NIX_WORK/unpack"
    chmod -R a+rX "$NIX_WORK"
    mkdir -p "$TARGET/nix"
    chown -R "$T_UID:$T_GID" "$TARGET/nix"

    TARGET_USER="$TARGET_USER" run_in_target su - "$TARGET_USER" -c '
    set -eu
    export SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
    export NIX_SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
    INST="$(echo /tmp/nix-install/unpack/*/install)"
    EXTRA=""
    if grep -q -- "--no-channel-add" "$INST"; then EXTRA="--no-channel-add"; fi
    sh "$INST" --no-daemon --no-modify-profile $EXTRA
    '
    install -m 644 "$REPO/etc/nix/nix.conf" "$TARGET/etc/nix/nix.conf"
else
    echo "[5/8] Skipping Nix installation"
fi

if [ "$VIA_NIX" -eq 1 ]; then
    echo "[6/8] Building & installing fioren-desktop via flake.nix (pure LFS / portable mode)"
    if ! run_in_target id "$TARGET_USER" >/dev/null 2>&1; then
        echo "ERROR: user '$TARGET_USER' does not exist (pass --user <name>)." >&2
        exit 1
    fi
    ensure_target_dns
    rm -rf "$FLAKE_WORK"
    mkdir -p "$FLAKE_WORK"
    cp -a "$REPO/flake.nix" "$FLAKE_WORK/"
    [ -f "$REPO/flake.lock" ] && cp -a "$REPO/flake.lock" "$FLAKE_WORK/"
    cp -a "$REPO/fioren-bar" "$REPO/fioren-fm" "$REPO/fioren-rec" "$REPO/progressive" "$FLAKE_WORK/"
    chmod -R a+rX "$FLAKE_WORK"

    run_in_target su - "$TARGET_USER" -c '
    set -eu
    export PATH="$HOME/.nix-profile/bin:/usr/local/bin:/usr/bin:/bin"
    export NIX_CONF_DIR=/etc/nix
    export SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
    export NIX_SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
    nix profile remove fioren-desktop 2>/dev/null || true
    nix profile add path:/tmp/fioren-flake#fioren-desktop
    '

    T_HOME="$(run_in_target sh -c "eval echo ~$TARGET_USER")"
    if [ -d "$TARGET$T_HOME/.nix-profile/share/fonts" ]; then
        ln -sfn "$T_HOME/.nix-profile/share/fonts" "$TARGET/usr/share/fonts/nix"
    fi
    if [ -x "$TARGET$T_HOME/.nix-profile/bin/seatd" ] && [ ! -x "$TARGET/usr/bin/seatd" ]; then
        ln -sfn "$T_HOME/.nix-profile/bin/seatd" "$TARGET/usr/local/bin/seatd"
    fi
    if [ -x "$TARGET/sbin/openrc-run" ] && [ ! -e "$TARGET/etc/init.d/seatd" ]; then
        SEATD_BIN="/usr/bin/seatd"
        [ -x "$TARGET$SEATD_BIN" ] || SEATD_BIN="/usr/local/bin/seatd"
        cat > "$TARGET/etc/init.d/seatd" <<EOF
#!/sbin/openrc-run

description="Seat management daemon"

command=$SEATD_BIN
command_args="-g video"
command_background=yes
pidfile="/run/\${RC_SVCNAME}.pid"

depend() {
  after udev-trigger
  provide seatd
}
EOF
        chmod 755 "$TARGET/etc/init.d/seatd"
        if [ -d "$TARGET/etc/runlevels/default" ]; then
            ln -sfn /etc/init.d/seatd "$TARGET/etc/runlevels/default/seatd"
        fi
        if [ "$HOST_MODE" -eq 0 ] && command -v rc-service >/dev/null 2>&1; then
            rc-service seatd start 2>/dev/null || true
        fi
    fi
else
    if [ "$SKIP_PG" -eq 0 ]; then
        echo "[6a/8] Fetching, patching & building Progressive ($PROGRESSIVE_REF)"
        rm -rf "$PG_WORK" "$TARGET/usr/src/progressive"
        git clone "$PROGRESSIVE_REPO" "$PG_WORK"
        git -C "$PG_WORK" checkout --detach "$PROGRESSIVE_REF"
        rm -rf "$PG_WORK/.git"
        python3 "$REPO/progressive/patch-progressive.py" "$PG_WORK"
        cp -a "$PG_WORK" "$TARGET/usr/src/progressive"
        chown -R root:root "$TARGET/usr/src/progressive"
        run_in_target /bin/bash -c '
        set -euo pipefail
        cd /tmp/progressive-build
        make clean && make PREFIX=/usr SYSCONFDIR=/etc XWAYLAND= XLIBS=
        make PREFIX=/usr SYSCONFDIR=/etc XWAYLAND= XLIBS= install
        ldd /usr/bin/progressive | grep "not found" || echo "PG_LDD_OK"
        '
        install -m 644 "$REPO/progressive/config.py" "$TARGET/etc/progressive/config.py"
    else
        echo "[6a/8] Skipping Progressive build (--skip-progressive)"
    fi

    if [ "$SKIP_UT" -eq 0 ]; then
        echo "[6b/8] Fetching & building underterm ($UNDERTERM_REF, Wayland)"
        rm -rf "$UT_WORK" "$TARGET/usr/src/underterm"
        git clone "$UNDERTERM_REPO" "$UT_WORK"
        git -C "$UT_WORK" checkout --detach "$UNDERTERM_REF"
        rm -rf "$UT_WORK/.git"
        cp -a "$UT_WORK" "$TARGET/usr/src/underterm"
        chown -R root:root "$TARGET/usr/src/underterm"
        run_in_target /bin/bash -c '
        set -euo pipefail
        cd /tmp/underterm-build
        make clean && make PREFIX=/usr wayland
        make PREFIX=/usr install
        ldd /usr/bin/underterm | grep "not found" || echo "UT_LDD_OK"
        '
    else
        echo "[6b/8] Skipping underterm build (--skip-underterm)"
    fi

    echo "[6c/8] Building & installing fioren-bar"
    rm -rf "$BAR_WORK"
    mkdir -p "$BAR_WORK"
    cp -a "$REPO/fioren-bar"/{fioren-bar.c,config.h,launcher.h,notify.h,control.h,power.h,palette.h,wallpaper.h,clipboard.h,stb_image.h,Makefile,proto.h,wlr-layer-shell-unstable-v1.xml,ext-data-control-v1.xml} "$BAR_WORK/"
    cp -a "$REPO/fioren-bar"/{fioren-bar.c,config.h,launcher.h,notify.h,control.h,power.h,palette.h,wallpaper.h,clipboard.h,stb_image.h,Makefile,proto.h,wlr-layer-shell-unstable-v1.xml,ext-data-control-v1.xml} "$TARGET/usr/src/fioren-bar/"
    run_in_target /bin/bash -c '
    set -euo pipefail
    cd /tmp/fioren-bar-build
    make clean && make
    install -m 755 fioren-bar /usr/bin/fioren-bar
    strip --strip-unneeded /usr/bin/fioren-bar 2>/dev/null || true
    ldd /usr/bin/fioren-bar | grep "not found" || echo "BAR_LDD_OK"
    '

    echo "[6d/8] Building & installing fioren-fm"
    rm -rf "$FM_WORK"
    mkdir -p "$FM_WORK"
    cp -a "$REPO/fioren-fm"/{fioren-fm.c,config.h,fs_ops.h,zip_ops.h,img_ops.h,render.h,stb_image.h,Makefile} "$FM_WORK/"
    cp -a "$REPO/fioren-fm"/{fioren-fm.c,config.h,fs_ops.h,zip_ops.h,img_ops.h,render.h,stb_image.h,Makefile} "$TARGET/usr/src/fioren-fm/"
    run_in_target /bin/bash -c '
    set -euo pipefail
    cd /tmp/fioren-fm-build
    make clean && make
    install -m 755 fioren-fm /usr/bin/fioren-fm
    strip --strip-unneeded /usr/bin/fioren-fm 2>/dev/null || true
    ldd /usr/bin/fioren-fm | grep "not found" || echo "FM_LDD_OK"
    '

    if [ "$SKIP_REC" -eq 0 ]; then
        echo "[6e/8] Building & installing fioren-rec"
        rm -rf "$REC_WORK"
        mkdir -p "$REC_WORK"
        cp -a "$REPO/fioren-rec"/{fioren-rec.c,Makefile,wlr-screencopy-unstable-v1.xml} "$REC_WORK/"
        cp -a "$REPO/fioren-rec"/{fioren-rec.c,Makefile,wlr-screencopy-unstable-v1.xml} "$TARGET/usr/src/fioren-rec/"
        run_in_target /bin/bash -c '
        set -euo pipefail
        cd /tmp/fioren-rec-build
        make clean && make
        install -m 755 fioren-rec /usr/bin/fioren-rec
        strip --strip-unneeded /usr/bin/fioren-rec 2>/dev/null || true
        ldd /usr/bin/fioren-rec | grep "not found" || echo "REC_LDD_OK"
        '
    else
        echo "[6e/8] Skipping fioren-rec build"
    fi

    echo "[6f/8] Building & installing fioren-view"
    if run_in_target /bin/sh -c 'for p in wayland-client pangocairo cairo gobject-2.0 xkbcommon libpng16 libjpeg libwebp libpipewire-0.3; do pkg-config --exists "$p" 2>/dev/null || exit 1; done'; then
        rm -rf "$VIEW_WORK"
        mkdir -p "$VIEW_WORK/fioren-view" "$VIEW_WORK/fioren-bar"
        cp -a "$REPO/fioren-view"/{fioren-view.c,view_render.h,Makefile} "$VIEW_WORK/fioren-view/"
        cp -a "$REPO/fioren-bar/stb_image.h" "$VIEW_WORK/fioren-bar/"
        cp -a "$REPO/fioren-view"/{fioren-view.c,view_render.h,Makefile} "$TARGET/usr/src/fioren-view/"
        run_in_target /bin/bash -c '
        set -euo pipefail
        cd /tmp/fioren-view-build/fioren-view
        make clean && make
        install -m 755 fioren-view /usr/bin/fioren-view
        strip --strip-unneeded /usr/bin/fioren-view 2>/dev/null || true
        ldd /usr/bin/fioren-view | grep "not found" || echo "VIEW_LDD_OK"
        '
    else
        echo "WARN: libwebp/libpipewire/Wayland dev packages missing; skipping fioren-view build"
    fi

    echo "[6g/8] Building & installing fioren-portal (on-demand FileChooser)"
    rm -rf "$PORTAL_WORK"
    mkdir -p "$PORTAL_WORK"
    cp -a "$REPO/fioren-portal"/{fioren-portal.c,Makefile,org.freedesktop.portal.Desktop.service} "$PORTAL_WORK/"
    cp -a "$REPO/fioren-portal"/{fioren-portal.c,Makefile,org.freedesktop.portal.Desktop.service} "$TARGET/usr/src/fioren-portal/"
    run_in_target /bin/bash -c '
    set -euo pipefail
    cd /tmp/fioren-portal-build
    make clean && make
    make PREFIX=/usr install
    strip --strip-unneeded /usr/bin/fioren-portal 2>/dev/null || true
    ldd /usr/bin/fioren-portal | grep "not found" || echo "PORTAL_LDD_OK"
    '
fi

if [ "$WITH_APPS" -eq 1 ]; then
    echo "[7/8] Installing Nix runtime tools & desktop apps for $TARGET_USER"
    if ! run_in_target id "$TARGET_USER" >/dev/null 2>&1; then
        echo "ERROR: user '$TARGET_USER' does not exist (pass --user <name>)." >&2
        exit 1
    fi
    ensure_target_dns
    run_in_target su - "$TARGET_USER" -c '/usr/local/bin/fioren-nix-apps'
    T_HOME_APPS="$(run_in_target sh -c "eval echo ~$TARGET_USER")"
    if [ -f "$TARGET$T_HOME_APPS/.nix-profile/bin/gsr-kms-server" ]; then
        install -o root -g root -m 0755 "$TARGET$T_HOME_APPS/.nix-profile/bin/gsr-kms-server" "$TARGET/usr/local/bin/gsr-kms-server"
        run_in_target /bin/sh -c '
            SETCAP="$(command -v setcap 2>/dev/null || true)"
            [ -n "$SETCAP" ] || [ ! -x /sbin/setcap ] || SETCAP=/sbin/setcap
            if [ -n "$SETCAP" ]; then
                "$SETCAP" cap_sys_admin+ep /usr/local/bin/gsr-kms-server && echo "GSR_KMS_SETCAP_OK"
            else
                echo "WARN: setcap not found; run: doas setcap cap_sys_admin+ep /usr/local/bin/gsr-kms-server"
            fi
        '
    fi
else
    echo "[7/8] Skipping extra Nix apps (pass --with-apps or run fioren-nix-apps later)"
fi

echo "[8/8] Refreshing font & library caches"
run_in_target /bin/sh -c 'command -v fc-cache >/dev/null && fc-cache -f || true'
run_in_target /bin/sh -c 'command -v ldconfig >/dev/null && ldconfig || true'

if [ "$HOST_MODE" -eq 1 ]; then
    echo "DONE: installed to $DEV (mode: $([ "$VIA_NIX" -eq 1 ] && echo flake.nix || echo native))"
else
    echo "DONE: installed to / (mode: $([ "$VIA_NIX" -eq 1 ] && echo flake.nix || echo native)) — reboot or run start-progressive"
fi
