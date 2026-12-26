#!/usr/bin/env bash
# Installer reproducible LFS Fioren Rice (zero dotfiles di /home/fioren)
# Pakai:
#   sudo ./install.sh /dev/sda3
#   sudo ./install.sh /dev/nvme0n1pX --with-doas --with-nix --all-walls
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    echo "Jalankan dengan sudo: sudo $0 <dev-root-lfs> [--with-doas] [--with-nix] [--all-walls]" >&2
    exit 1
fi

DEV="${1:-}"
if [ -z "$DEV" ] || [ ! -b "$DEV" ]; then
    echo "Pakai: sudo $0 /dev/sdXN [--with-doas] [--with-nix] [--all-walls]" >&2
    exit 1
fi
shift

WITH_DOAS=0
WITH_NIX=0
ALL_WALLS=0
for arg in "$@"; do
    case "$arg" in
        --with-doas) WITH_DOAS=1 ;;
        --with-nix)  WITH_NIX=1 ;;
        --all-walls) ALL_WALLS=1 ;;
        *) echo "Flag tidak dikenal: $arg" >&2; exit 1 ;;
    esac
done

REPO="$(cd "$(dirname "$0")" && pwd)"
TARGET="/mnt/lfs-install"
BAR_WORK="$TARGET/tmp/fioren-bar-build"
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
    rm -rf "$BAR_WORK" "$DOAS_WORK" "$NIX_WORK"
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

mkdir -p "$TARGET"
mount "$DEV" "$TARGET"
DID_MOUNT=1

mount --bind /proc "$TARGET/proc"
mount --bind /sys "$TARGET/sys"
mount --bind /dev "$TARGET/dev"
mount --bind /dev/pts "$TARGET/dev/pts"

# 1. File system-wide /etc & /usr/local (tanpa dotfiles di /home/fioren)
echo "=== [1/6] Memasang config global /etc & helper /usr/local ==="
install -d -m 755 "$TARGET/etc/nix" "$TARGET/etc/profile.d" "$TARGET/etc/local.d" \
    "$TARGET/etc/udev/rules.d" "$TARGET/etc/fioren-bar" "$TARGET/usr/local/bin" "$TARGET/usr/local/sbin" \
    "$TARGET/usr/share/fonts/noto" "$TARGET/usr/share/wallpapers/Walls" "$TARGET/usr/src/fioren-bar"

install -m 644 "$REPO/etc/fioren-bar/config.conf"     "$TARGET/etc/fioren-bar/config.conf"

install -m 644 "$REPO/etc/profile.d/wayland-apps.sh" "$TARGET/etc/profile.d/wayland-apps.sh"
install -m 644 "$REPO/etc/profile.d/nix.sh"          "$TARGET/etc/profile.d/nix.sh"
install -m 644 "$REPO/etc/nix/nix.conf"              "$TARGET/etc/nix/nix.conf"
install -m 755 "$REPO/etc/local.d/vivobook-sysfs.start" "$TARGET/etc/local.d/vivobook-sysfs.start"
install -m 644 "$REPO/etc/udev/rules.d/50-amd-epp.rules"   "$TARGET/etc/udev/rules.d/50-amd-epp.rules"
install -m 644 "$REPO/etc/udev/rules.d/90-backlight.rules" "$TARGET/etc/udev/rules.d/90-backlight.rules"

install -m 755 "$REPO/bin/start-progressive" "$TARGET/usr/local/bin/start-progressive"
install -m 755 "$REPO/bin/wl-run"            "$TARGET/usr/local/bin/wl-run"
install -m 755 "$REPO/bin/wifi-tui"          "$TARGET/usr/local/sbin/wifi-tui"

# 2. Font & wallpaper
echo "=== [2/6] Memasang font & wallpaper ==="
install -m 644 "$REPO/fonts/NotoSerif-SemiBoldItalic.ttf" "$TARGET/usr/share/fonts/noto/NotoSerif-SemiBoldItalic.ttf"
install -m 644 "$REPO/wallpapers/wallhaven-jedpzw.jpg"    "$TARGET/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg"
if [ "$ALL_WALLS" -eq 1 ] && [ -d "/home/fioren/Downloads/Walls" ]; then
    cp -a /home/fioren/Downloads/Walls/. "$TARGET/usr/share/wallpapers/Walls/"
    chown -R root:root "$TARGET/usr/share/wallpapers"
    find "$TARGET/usr/share/wallpapers" -type d -exec chmod 755 {} +
    find "$TARGET/usr/share/wallpapers" -type f -exec chmod 644 {} +
fi
chroot "$TARGET" /bin/sh -c 'command -v fc-cache >/dev/null && fc-cache -f || true'

# 3. Config Progressive (pakai snapshot exact progressive/config.py bila ada)
echo "=== [3/6] Menerapkan config Progressive ==="
if [ -f "$REPO/progressive/config.py" ]; then
    install -d -m 755 "$TARGET/etc/progressive"
    install -m 644 "$REPO/progressive/config.py" "$TARGET/etc/progressive/config.py"
    echo "Dipasang dari snapshot exact: progressive/config.py"
elif [ -f "$TARGET/etc/progressive/config.py" ]; then
    python3 "$REPO/progressive/patch-config.py" "$TARGET/etc/progressive/config.py"
else
    echo "WARN: /etc/progressive/config.py belum ada — install Progressive dulu lalu jalankan ulang."
fi

# 4. Build & install fioren-bar (+ C2 morph launcher + media/cava)
echo "=== [4/6] Compile & pasang fioren-bar ==="
rm -rf "$BAR_WORK"
mkdir -p "$BAR_WORK"
cp -a "$REPO/fioren-bar"/{fioren-bar.c,config.h,launcher.h,notify.h,palette.h,stb_image.h,Makefile,proto.h,wlr-layer-shell-unstable-v1.xml} "$BAR_WORK/"
cp -a "$REPO/fioren-bar"/{fioren-bar.c,config.h,launcher.h,notify.h,palette.h,stb_image.h,Makefile,proto.h,wlr-layer-shell-unstable-v1.xml} "$TARGET/usr/src/fioren-bar/"
chroot "$TARGET" /bin/bash -c '
set -euo pipefail
cd /tmp/fioren-bar-build
make clean && make
install -m 755 fioren-bar /usr/bin/fioren-bar
strip --strip-unneeded /usr/bin/fioren-bar 2>/dev/null || true
ldd /usr/bin/fioren-bar | grep "not found" || echo "BAR_LDD_OK"
'

# 5. Opsional: OpenDoas v6.8.2 (tanpa PAM)
if [ "$WITH_DOAS" -eq 1 ]; then
    echo "=== [5/6] Compile & pasang OpenDoas v6.8.2 ==="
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
    echo "=== [5/6] Skip OpenDoas (tambah --with-doas untuk install) ==="
fi

# 6. Opsional: Nix 2.36.1 single-user
if [ "$WITH_NIX" -eq 1 ]; then
    echo "=== [6/6] Memasang Nix 2.36.1 (single-user) ==="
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
    chown -R 1000:1000 "$TARGET/nix"

    chroot "$TARGET" su - fioren -c '
    set -eu
    export SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
    export NIX_SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
    INST="$(echo /tmp/nix-install/unpack/*/install)"
    EXTRA=""
    if grep -q -- "--no-channel-add" "$INST"; then EXTRA="--no-channel-add"; fi
    sh "$INST" --no-daemon --no-modify-profile $EXTRA
    '
    # Timpa ulang config Nix hasil tuning agar tidak tertimpa installer
    install -m 644 "$REPO/etc/nix/nix.conf" "$TARGET/etc/nix/nix.conf"
else
    echo "=== [6/6] Skip Nix (tambah --with-nix untuk install) ==="
fi

echo "=== SELESAI terpasang ke $DEV ==="
