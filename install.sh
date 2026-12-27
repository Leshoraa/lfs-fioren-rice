#!/usr/bin/env bash
# End-to-end installer for lfs-fioren-rice (zero dotfiles under /home/<user>).
# Usage:
#   sudo ./install.sh /dev/sdXN [flags]
# Flags:
#   --with-doas          Build and install OpenDoas v6.8.2 (shadow + timestamp, no PAM)
#   --with-nix           Install Nix 2.36.1 single-user + tuned /etc/nix/nix.conf
#   --skip-progressive   Skip cloning/patching/building nszmak35/progressive
#   --skip-underterm     Skip cloning/building tarilka0gg/underterm
#   --user <name>        Target LFS username for Nix ownership (default: fioren)
#   --all-walls          Accepted as no-op (all bundled wallpapers always install)
set -euo pipefail

PROGRESSIVE_REPO="https://github.com/nszmak35/progressive.git"
PROGRESSIVE_REF="85ff702"
UNDERTERM_REPO="https://github.com/tarilka0gg/underterm.git"
UNDERTERM_REF="5e32030"

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root: sudo $0 <dev-root-lfs> [flags]" >&2
    exit 1
fi

DEV="${1:-}"
if [ -z "$DEV" ] || [ ! -b "$DEV" ]; then
    echo "Usage: sudo $0 /dev/sdXN [--with-doas] [--with-nix] [--skip-progressive] [--skip-underterm] [--user <name>]" >&2
    exit 1
fi
shift

WITH_DOAS=0
WITH_NIX=0
SKIP_PG=0
SKIP_UT=0
TARGET_USER="fioren"
while [ $# -gt 0 ]; do
    case "$1" in
        --with-doas)        WITH_DOAS=1 ;;
        --with-nix)         WITH_NIX=1 ;;
        --skip-progressive) SKIP_PG=1 ;;
        --skip-underterm)   SKIP_UT=1 ;;
        --all-walls)        ;;
        --user)
            shift
            TARGET_USER="${1:-}"
            [ -n "$TARGET_USER" ] || { echo "ERROR: --user requires a username" >&2; exit 1; }
            ;;
        *) echo "Unknown flag: $1" >&2; exit 1 ;;
    esac
    shift
done

REPO="$(cd "$(dirname "$0")" && pwd)"
TARGET="/mnt/lfs-install"
PG_WORK="$TARGET/tmp/progressive-build"
UT_WORK="$TARGET/tmp/underterm-build"
BAR_WORK="$TARGET/tmp/fioren-bar-build"
FM_WORK="$TARGET/tmp/fioren-fm-build"
REC_WORK="$TARGET/tmp/fioren-rec-build"
DOAS_WORK="$TARGET/tmp/opendoas-build"
NIX_WORK="$TARGET/tmp/nix-install"
RES_BAK=""
DID_MOUNT=0

cleanup() {
    set +e
    if [ -n "$RES_BAK" ]; then
        rm -f "$TARGET/etc/resolv.conf"
        if [ -e "$RES_BAK" ] || [ -L "$RES_BAK" ]; then
            cp -a "$RES_BAK" "$TARGET/etc/resolv.conf"
        fi
        rm -f "$RES_BAK"
    fi
    rm -rf "$PG_WORK" "$UT_WORK" "$BAR_WORK" "$FM_WORK" "$REC_WORK" "$DOAS_WORK" "$NIX_WORK"
    for d in dev/pts dev sys proc; do
        mountpoint -q "$TARGET/$d" && umount "$TARGET/$d"
    done
    if [ "$DID_MOUNT" -eq 1 ] && mountpoint -q "$TARGET"; then
        sync
        umount "$TARGET"
    fi
    rmdir "$TARGET" 2>/dev/null || true
}
trap cleanup EXIT

if mountpoint -q "$TARGET"; then
    echo "ERROR: $TARGET is already mounted." >&2
    exit 1
fi

for hcmd in python3; do
    command -v "$hcmd" >/dev/null 2>&1 || { echo "ERROR: host missing $hcmd" >&2; exit 1; }
done
if [ "$SKIP_PG" -eq 0 ] || [ "$SKIP_UT" -eq 0 ]; then
    command -v git >/dev/null 2>&1 || { echo "ERROR: host missing git (needed to fetch progressive/underterm)" >&2; exit 1; }
fi
if [ "$WITH_DOAS" -eq 1 ] || [ "$WITH_NIX" -eq 1 ]; then
    command -v curl >/dev/null 2>&1 || { echo "ERROR: host missing curl (needed for --with-doas/--with-nix)" >&2; exit 1; }
fi

mkdir -p "$TARGET"
mount "$DEV" "$TARGET"
DID_MOUNT=1

mount --bind /proc "$TARGET/proc"
mount --bind /sys "$TARGET/sys"
mount --bind /dev "$TARGET/dev"
mount --bind /dev/pts "$TARGET/dev/pts"

# 1. Pre-flight check inside LFS chroot
echo "=== [1/8] Checking LFS prerequisites ==="
SKIP_PG="$SKIP_PG" SKIP_UT="$SKIP_UT" chroot "$TARGET" /bin/sh -eu -c '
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

if [ -n "$missing" ]; then
    echo "ERROR: missing required LFS packages:$missing" >&2
    echo "Install them inside LFS (or see README.md Prerequisites) and re-run." >&2
    exit 1
fi

opt_miss=""
for o in seatd dbus-run-session playerctl cava pipewire wireplumber pipewire-pulse notify-send grim slurp wl-copy iw wpa_supplicant dhcpcd; do
    command -v "$o" >/dev/null 2>&1 || opt_miss="$opt_miss $o"
done
[ -n "$opt_miss" ] && echo "WARN: optional runtime tools not found:$opt_miss"
echo "PREREQ_OK"
'

# 2. System-wide /etc & /usr/local (zero dotfiles under /home/<user>)
echo "=== [2/8] Installing /etc configs & /usr/local helpers ==="
install -d -m 755 "$TARGET/etc/nix" "$TARGET/etc/profile.d" "$TARGET/etc/local.d" \
    "$TARGET/etc/udev/rules.d" "$TARGET/etc/fioren-bar" "$TARGET/etc/progressive" \
    "$TARGET/etc/underterm" "$TARGET/etc/fioren-fm" "$TARGET/etc/gtk-3.0" \
    "$TARGET/etc/wireplumber/wireplumber.conf.d" \
    "$TARGET/etc/pipewire/pipewire.conf.d" \
    "$TARGET/etc/pipewire/client.conf.d" \
    "$TARGET/usr/local/bin" "$TARGET/usr/local/sbin" \
    "$TARGET/usr/share/fonts/noto" "$TARGET/usr/share/wallpapers/Walls" \
    "$TARGET/usr/share/applications" "$TARGET/usr/src/fioren-bar" "$TARGET/usr/src/fioren-fm" "$TARGET/usr/src/fioren-rec"

install -m 644 "$REPO/etc/fioren-bar/config.conf"       "$TARGET/etc/fioren-bar/config.conf"
install -m 644 "$REPO/etc/fioren-fm/config.conf"        "$TARGET/etc/fioren-fm/config.conf"
install -m 644 "$REPO/etc/gtk-3.0/settings.ini"         "$TARGET/etc/gtk-3.0/settings.ini"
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
install -m 644 "$REPO/etc/nix/nix.conf"                 "$TARGET/etc/nix/nix.conf"
install -m 755 "$REPO/etc/local.d/vivobook-sysfs.start" "$TARGET/etc/local.d/vivobook-sysfs.start"
install -m 644 "$REPO/etc/udev/rules.d/50-amd-epp.rules"   "$TARGET/etc/udev/rules.d/50-amd-epp.rules"
install -m 644 "$REPO/etc/udev/rules.d/90-backlight.rules" "$TARGET/etc/udev/rules.d/90-backlight.rules"
install -m 644 "$REPO/etc/udev/rules.d/92-bluetooth-rfkill.rules" "$TARGET/etc/udev/rules.d/92-bluetooth-rfkill.rules"
install -m 644 "$REPO/etc/udev/rules.d/99-battery-charge-threshold.rules" "$TARGET/etc/udev/rules.d/99-battery-charge-threshold.rules"

if [ ! -e "$TARGET/etc/fioren-power-profile" ]; then
    echo "balanced" > "$TARGET/etc/fioren-power-profile"
fi
if [ ! -e "$TARGET/etc/fioren-wallpaper" ]; then
    echo "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg" > "$TARGET/etc/fioren-wallpaper"
fi
if [ ! -e "$TARGET/etc/fioren-charge-limit" ]; then
    echo "80" > "$TARGET/etc/fioren-charge-limit"
fi
for sf in /etc/fioren-power-profile /etc/fioren-wallpaper /etc/fioren-charge-limit /etc/fioren-audio /etc/fioren-brightness /etc/fioren-bluetooth; do
    [ -e "$TARGET$sf" ] || : > "$TARGET$sf"
    chroot "$TARGET" chgrp video "$sf" 2>/dev/null || true
    chmod 664 "$TARGET$sf"
done

if [ -e "$TARGET/etc/init.d/local" ] && [ -d "$TARGET/etc/runlevels/default" ] && [ ! -e "$TARGET/etc/runlevels/default/local" ]; then
    ln -s /etc/init.d/local "$TARGET/etc/runlevels/default/local"
fi

install -m 755 "$REPO/bin/start-progressive" "$TARGET/usr/local/bin/start-progressive"
install -m 755 "$REPO/bin/fioren-shot"       "$TARGET/usr/local/bin/fioren-shot"
install -m 755 "$REPO/bin/brightness"        "$TARGET/usr/local/bin/brightness"
install -m 755 "$REPO/bin/volume"            "$TARGET/usr/local/bin/volume"
install -m 755 "$REPO/bin/wl-run"            "$TARGET/usr/local/bin/wl-run"
install -m 755 "$REPO/bin/wifi-tui"          "$TARGET/usr/local/sbin/wifi-tui"
install -m 755 "$REPO/bin/fioren-suspend"    "$TARGET/usr/local/sbin/fioren-suspend"
install -m 644 "$REPO/share/applications/wifi-tui.desktop" "$TARGET/usr/share/applications/wifi-tui.desktop"
install -m 644 "$REPO/share/applications/fioren-fm.desktop" "$TARGET/usr/share/applications/fioren-fm.desktop"

# 3. Fonts & wallpapers
echo "=== [3/8] Installing font & wallpapers ==="
install -m 644 "$REPO/fonts/NotoSerif-SemiBoldItalic.ttf" "$TARGET/usr/share/fonts/noto/NotoSerif-SemiBoldItalic.ttf"
cp -a "$REPO/wallpapers"/. "$TARGET/usr/share/wallpapers/Walls/"
chown -R root:root "$TARGET/usr/share/wallpapers"
find "$TARGET/usr/share/wallpapers" -type d -exec chmod 755 {} +
find "$TARGET/usr/share/wallpapers" -type f -exec chmod 644 {} +
chroot "$TARGET" /bin/sh -c 'command -v fc-cache >/dev/null && fc-cache -f || true'

# 4. Progressive (nszmak35/progressive @ 85ff702, patched without XWayland)
if [ "$SKIP_PG" -eq 0 ]; then
    echo "=== [4/8] Fetching, patching & building Progressive ($PROGRESSIVE_REF) ==="
    rm -rf "$PG_WORK" "$TARGET/usr/src/progressive"
    git clone "$PROGRESSIVE_REPO" "$PG_WORK"
    git -C "$PG_WORK" checkout --detach "$PROGRESSIVE_REF"
    rm -rf "$PG_WORK/.git"
    python3 "$REPO/progressive/patch-progressive.py" "$PG_WORK"
    cp -a "$PG_WORK" "$TARGET/usr/src/progressive"
    chown -R root:root "$TARGET/usr/src/progressive"
    chroot "$TARGET" /bin/bash -c '
    set -euo pipefail
    cd /tmp/progressive-build
    make clean && make PREFIX=/usr SYSCONFDIR=/etc XWAYLAND= XLIBS=
    make PREFIX=/usr SYSCONFDIR=/etc XWAYLAND= XLIBS= install
    ldd /usr/bin/progressive | grep "not found" || echo "PG_LDD_OK"
    '
else
    echo "=== [4/8] Skipping Progressive build (--skip-progressive) ==="
fi

if [ -f "$REPO/progressive/config.py" ]; then
    install -m 644 "$REPO/progressive/config.py" "$TARGET/etc/progressive/config.py"
elif [ -f "$TARGET/etc/progressive/config.py" ]; then
    python3 "$REPO/progressive/patch-config.py" "$TARGET/etc/progressive/config.py"
fi

# 5. underterm (tarilka0gg/underterm @ 5e32030, Wayland-only)
if [ "$SKIP_UT" -eq 0 ]; then
    echo "=== [5/8] Fetching & building underterm ($UNDERTERM_REF, Wayland) ==="
    rm -rf "$UT_WORK" "$TARGET/usr/src/underterm"
    git clone "$UNDERTERM_REPO" "$UT_WORK"
    git -C "$UT_WORK" checkout --detach "$UNDERTERM_REF"
    rm -rf "$UT_WORK/.git"
    cp -a "$UT_WORK" "$TARGET/usr/src/underterm"
    chown -R root:root "$TARGET/usr/src/underterm"
    chroot "$TARGET" /bin/bash -c '
    set -euo pipefail
    cd /tmp/underterm-build
    make clean && make PREFIX=/usr wayland
    make PREFIX=/usr install
    ldd /usr/bin/underterm | grep "not found" || echo "UT_LDD_OK"
    '
else
    echo "=== [5/8] Skipping underterm build (--skip-underterm) ==="
fi

# 6. fioren-bar (bar + C2 launcher + OSD/notifications + palette + Walls + Clip)
echo "=== [6/8] Building & installing fioren-bar ==="
rm -rf "$BAR_WORK"
mkdir -p "$BAR_WORK"
cp -a "$REPO/fioren-bar"/{fioren-bar.c,config.h,launcher.h,notify.h,control.h,power.h,palette.h,wallpaper.h,clipboard.h,stb_image.h,Makefile,proto.h,wlr-layer-shell-unstable-v1.xml,ext-data-control-v1.xml} "$BAR_WORK/"
cp -a "$REPO/fioren-bar"/{fioren-bar.c,config.h,launcher.h,notify.h,control.h,power.h,palette.h,wallpaper.h,clipboard.h,stb_image.h,Makefile,proto.h,wlr-layer-shell-unstable-v1.xml,ext-data-control-v1.xml} "$TARGET/usr/src/fioren-bar/"
chroot "$TARGET" /bin/bash -c '
set -euo pipefail
cd /tmp/fioren-bar-build
make clean && make
install -m 755 fioren-bar /usr/bin/fioren-bar
strip --strip-unneeded /usr/bin/fioren-bar 2>/dev/null || true
ldd /usr/bin/fioren-bar | grep "not found" || echo "BAR_LDD_OK"
'

# 6b. fioren-fm (native Wayland file manager + zip/tar + image compress + D&D)
echo "=== [6b/8] Building & installing fioren-fm ==="
rm -rf "$FM_WORK"
mkdir -p "$FM_WORK"
cp -a "$REPO/fioren-fm"/{fioren-fm.c,config.h,fs_ops.h,zip_ops.h,img_ops.h,render.h,stb_image.h,Makefile} "$FM_WORK/"
cp -a "$REPO/fioren-fm"/{fioren-fm.c,config.h,fs_ops.h,zip_ops.h,img_ops.h,render.h,stb_image.h,Makefile} "$TARGET/usr/src/fioren-fm/"
chroot "$TARGET" /bin/bash -c '
set -euo pipefail
cd /tmp/fioren-fm-build
make clean && make
install -m 755 fioren-fm /usr/bin/fioren-fm
strip --strip-unneeded /usr/bin/fioren-fm 2>/dev/null || true
ldd /usr/bin/fioren-fm | grep "not found" || echo "FM_LDD_OK"
'

# 6c. fioren-rec (native C Wayland screen recorder: wlr-screencopy + x264 + PipeWire)
echo "=== [6c/8] Building & installing fioren-rec ==="
rm -rf "$REC_WORK"
mkdir -p "$REC_WORK"
cp -a "$REPO/fioren-rec"/{fioren-rec.c,Makefile,wlr-screencopy-unstable-v1.xml} "$REC_WORK/"
cp -a "$REPO/fioren-rec"/{fioren-rec.c,Makefile,wlr-screencopy-unstable-v1.xml} "$TARGET/usr/src/fioren-rec/"
chroot "$TARGET" /bin/bash -c '
set -euo pipefail
cd /tmp/fioren-rec-build
make clean && make
install -m 755 fioren-rec /usr/bin/fioren-rec
strip --strip-unneeded /usr/bin/fioren-rec 2>/dev/null || true
ldd /usr/bin/fioren-rec | grep "not found" || echo "REC_LDD_OK"
'

# 7. Optional: OpenDoas v6.8.2 (no PAM)
if [ "$WITH_DOAS" -eq 1 ]; then
    echo "=== [7/8] Building & installing OpenDoas v6.8.2 ==="
    rm -rf "$DOAS_WORK"
    mkdir -p "$DOAS_WORK"
    curl -fL "https://github.com/Duncaen/OpenDoas/releases/download/v6.8.2/opendoas-6.8.2.tar.xz" -o "$DOAS_WORK/opendoas.tar.xz"
    tar -xJf "$DOAS_WORK/opendoas.tar.xz" -C "$DOAS_WORK"
    chroot "$TARGET" /bin/bash -c '
    set -euo pipefail
    cd /tmp/opendoas-build/opendoas-6.8.2
    ./configure --prefix=/usr --sysconfdir=/etc --with-shadow --with-timestamp
    make -j"$(nproc)"
    make install
    chown root:root /usr/bin/doas
    chmod 4755 /usr/bin/doas
    '
    install -o root -g root -m 0400 "$REPO/etc/doas.conf" "$TARGET/etc/doas.conf"
    chroot "$TARGET" /bin/sh -c 'doas -C /etc/doas.conf && echo "DOAS_OK"'
else
    echo "=== [7/8] Skipping OpenDoas (pass --with-doas to install) ==="
fi

# 8. Optional: Nix 2.36.1 single-user
if [ "$WITH_NIX" -eq 1 ]; then
    echo "=== [8/8] Installing Nix 2.36.1 (single-user for $TARGET_USER) ==="
    if ! chroot "$TARGET" id "$TARGET_USER" >/dev/null 2>&1; then
        echo "ERROR: user '$TARGET_USER' does not exist in $DEV (pass --user <name>)." >&2
        exit 1
    fi
    T_UID="$(chroot "$TARGET" id -u "$TARGET_USER")"
    T_GID="$(chroot "$TARGET" id -g "$TARGET_USER")"
    if [ -e "$TARGET/etc/resolv.conf" ] || [ -L "$TARGET/etc/resolv.conf" ]; then
        RES_BAK="$(mktemp)"
        cp -a "$TARGET/etc/resolv.conf" "$RES_BAK"
    fi
    rm -f "$TARGET/etc/resolv.conf"
    cp -L /etc/resolv.conf "$TARGET/etc/resolv.conf"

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

    TARGET_USER="$TARGET_USER" chroot "$TARGET" su - "$TARGET_USER" -c '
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
    echo "=== [8/8] Skipping Nix (pass --with-nix to install) ==="
fi

chroot "$TARGET" /bin/sh -c 'command -v ldconfig >/dev/null && ldconfig || true'
echo "=== DONE: installed to $DEV ==="
